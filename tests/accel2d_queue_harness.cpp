// Execute the real queue, surfaces and CPU backend with deterministic scheduling and a private-storage device.
#include <atomic>
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <graphics/accel2d_driver.h>
#include <mutex>
#include <thread>
#include <vector>

namespace {
thread_local unsigned lock_depth;
thread_local bool     task_context = true;
std::mutex            metadata;
std::atomic<uint64_t> clock_ns{1};
std::atomic<int>      fail_after{-1};
std::atomic<unsigned> live_allocations{0};
bool                  fail_worker;
unsigned              worker_starts;
} // namespace

extern "C" void *__real_malloc(size_t);
extern "C" void  __real_free(void *);

extern "C" void *__wrap_malloc(size_t bytes)
{
    assert(!lock_depth && task_context);
    int remaining = fail_after.load();
    if (remaining == 0) return nullptr;
    if (remaining > 0) --fail_after;
    void *result = __real_malloc(bytes);
    if (result) ++live_allocations;
    return result;
}

extern "C" void __wrap_free(void *pointer)
{
    assert(!lock_depth && task_context);
    if (pointer) --live_allocations;
    __real_free(pointer);
}

bool g2d_platform_can_run()
{
    return task_context && !lock_depth;
}

void g2d_state_lock()
{
    assert(!lock_depth);
    metadata.lock();
    ++lock_depth;
}

void g2d_state_unlock()
{
    assert(lock_depth == 1);
    --lock_depth;
    metadata.unlock();
}

uint64_t g2d_platform_now()
{
    assert(!lock_depth);
    return clock_ns.load();
}

void g2d_platform_sleep(uint64_t duration)
{
    assert(g2d_platform_can_run());
    clock_ns += duration;
    std::this_thread::yield();
}

G2DStatus g2d_platform_start_worker()
{
    assert(g2d_platform_can_run());
    ++worker_starts;
    return fail_worker ? G2D_NO_MEMORY : G2D_OK; // Tests pump the same service that the kernel worker runs.
}

namespace {
G2DSurface *surface(uint32_t format = G2D_RGBA8888, unsigned width = 9, unsigned height = 7)
{
    G2DSurfaceDesc desc{width, height, width * 4ULL + 12, format, G2D_ALPHA_STRAIGHT};
    G2DSurface    *result = nullptr;
    assert(g2d_surface_create(&desc, &result) == G2D_OK);
    return result;
}

G2DCommand fill(G2DSurface *dst, G2DColor color = {12, 34, 56, 200})
{
    G2DSurfaceDesc desc{};
    assert(g2d_surface_describe(dst, &desc) == G2D_OK);
    G2DCommand command{};
    command.struct_size = sizeof(command);
    command.type        = G2D_OP_FILL;
    command.dst         = dst;
    command.rect        = {0, 0, desc.width, desc.height};
    command.color       = color;
    return command;
}

G2DCommand copy(G2DSurface *dst, G2DSurface *src, bool blend = false)
{
    G2DCommand command = fill(dst);
    command.type       = blend ? G2D_OP_COMPOSITE : G2D_OP_BLIT;
    command.mode       = blend ? (uint32_t)G2D_BLEND_LEGACY_COVERAGE : (uint32_t)G2D_COPY_RGBA;
    command.src        = src;
    return command;
}

G2DFence *submit(const G2DCommand *commands, unsigned count = 1, G2DFence *dependency = nullptr)
{
    G2DFence *fence = nullptr;
    assert(g2d_submit(commands, count, dependency ? &dependency : nullptr, dependency ? 1 : 0, &fence) == G2D_OK);
    assert(fence);
    return fence;
}

G2DFenceInfo info(G2DFence *fence)
{
    G2DFenceInfo result{};
    assert(g2d_fence_info(fence, &result) == G2D_OK);
    return result;
}

void pump(G2DFence *fence, G2DStatus expected = G2D_OK)
{
    for (unsigned step = 0; step < 1000 && g2d_fence_poll(fence) == G2D_PENDING; ++step)
    {
        assert(g2d_service() != G2D_BAD_CONTEXT);
        clock_ns += 1000000;
    }
    assert(g2d_fence_poll(fence) == expected);
}

std::vector<uint8_t> pixels(G2DSurface *target)
{
    G2DSurfaceMap map{};
    assert(g2d_cpu_begin(target, G2D_ACCESS_READ, &map) == G2D_OK);
    std::vector<uint8_t> result((size_t)map.view.bytes);
    std::memcpy(result.data(), map.view.pixels, result.size());
    assert(g2d_cpu_end(&map, nullptr) == G2D_OK);
    return result;
}

void cpu_fill(G2DSurface *target, G2DColor color)
{
    G2DSurfaceMap map{};
    assert(g2d_cpu_begin(target, G2D_ACCESS_WRITE, &map) == G2D_OK);
    G2DRect rect{0, 0, map.view.desc.width, map.view.desc.height};
    assert(g2d_fill_rect(&map.view, &rect, color) == G2D_OK);
    assert(g2d_cpu_end(&map, nullptr) == G2D_OK);
}

// Device storage is physically distinct in the host model. No CPU address survives upload/download.
struct DeviceSurface
{
    G2DSurfaceView view;
};

struct FakeDevice
{
    unsigned live{}, queries{}, uploads{}, downloads{}, submits{}, polls{}, quiesces{};
    unsigned polls_until_ready{2};
    bool     active{}, fail_create{}, fail_upload{}, fail_download{}, reject{}, hang{}, fail_poll{}, fail_quiesce{};
    bool     only_rgba{}, reject_legacy{}, mutate_early{};
    bool     reentry_checked{};
    G2DDriverFence     ticket{};
    G2DDriverOperation operation{};

    static FakeDevice &get(void *context)
    {
        assert(g2d_platform_can_run());
        return *(FakeDevice *)context;
    }

    static G2DStatus query(void *context, const G2DCommand *command)
    {
        auto &self = get(context);
        ++self.queries;
        G2DSurfaceDesc desc{};
        assert(g2d_surface_describe(command->dst, &desc) == G2D_OK);
        if ((self.only_rgba && desc.format != G2D_RGBA8888) ||
            (self.reject_legacy && command->type == G2D_OP_COMPOSITE && command->mode != G2D_BLEND_SOURCE_OVER))
            return G2D_UNSUPPORTED;
        return G2D_OK;
    }

    static G2DStatus create(void *context, const G2DSurfaceDesc *desc, void **object)
    {
        auto &self = get(context);
        *object    = nullptr;
        if (self.fail_create) return G2D_NO_MEMORY;
        auto *result = (DeviceSurface *)std::malloc(sizeof(DeviceSurface));
        if (!result) return G2D_NO_MEMORY;
        void *data = std::malloc((size_t)(desc->stride_bytes * desc->height));
        if (!data)
        {
            std::free(result);
            return G2D_NO_MEMORY;
        }
        assert(g2d_surface_wrap(&result->view, desc, data, desc->stride_bytes * desc->height, G2D_ACCESS_READ_WRITE) ==
               G2D_OK);
        ++self.live;
        *object = result;
        return G2D_OK;
    }

    static void release(void *context, void *object)
    {
        auto &self = get(context);
        assert(!self.active && self.live);
        auto *resource = (DeviceSurface *)object;
        std::free(resource->view.pixels);
        std::free(resource);
        --self.live;
    }

    static G2DStatus upload(void *context, void *object, const G2DSurfaceView *host)
    {
        auto &self = get(context);
        assert(!self.active && host->access == G2D_ACCESS_READ);
        ++self.uploads;
        auto *resource = (DeviceSurface *)object;
        assert(resource->view.pixels != host->pixels);
        if (self.fail_upload) return G2D_NO_MEMORY;
        std::memcpy(resource->view.pixels, host->pixels, (size_t)host->bytes);
        return G2D_OK;
    }

    static G2DStatus download(void *context, void *object, const G2DRect *rect, G2DSurfaceView *staging)
    {
        auto &self = get(context);
        assert(!self.active && staging->desc.stride_bytes == staging->desc.width * 4);
        ++self.downloads;
        if (self.fail_download)
        {
            std::memset(staging->pixels, 0xcd, (size_t)staging->bytes / 2);
            return G2D_DEVICE_LOST;
        }
        return g2d_blit(staging, 0, 0, &((DeviceSurface *)object)->view, rect, G2D_COPY_RGBA, 0);
    }

    static G2DStatus execute(const G2DDriverOperation &command)
    {
        G2DOperation op{command.type,
                        command.mode,
                        &((DeviceSurface *)command.dst)->view,
                        command.src ? &((DeviceSurface *)command.src)->view : nullptr,
                        command.rect,
                        command.dst_x,
                        command.dst_y,
                        command.color,
                        command.alpha_threshold};
        return g2d_execute(&op);
    }

    static G2DStatus enqueue(void *context, const G2DDriverOperation *command, G2DDriverFence ticket)
    {
        auto &self = get(context);
        assert(!self.active && ticket.device_generation && ticket.sequence);
        // Driver reentry cannot recursively execute work or unregister its own callbacks.
        assert(g2d_service() == G2D_BUSY);
        assert(g2d_unregister_driver(context) == G2D_BUSY);
        self.reentry_checked = true;
        ++self.submits;
        if (self.reject) return G2D_BUSY;
        self.ticket    = ticket;
        self.operation = *command;
        self.polls     = 0;
        self.active    = true;
        if (self.mutate_early)
        {
            assert(execute(self.operation) == G2D_OK);
            auto &view = ((DeviceSurface *)command->dst)->view;
            // Simulate partially completed hardware commands, distinct from the CPU shadow.
            std::memset((uint8_t *)view.pixels + view.desc.stride_bytes, 0x91, 4);
        }
        return G2D_PENDING;
    }

    static G2DStatus poll(void *context, G2DDriverFence ticket)
    {
        auto &self = get(context);
        assert(self.active && ticket.device_generation == self.ticket.device_generation &&
               ticket.sequence == self.ticket.sequence);
        ++self.polls;
        if (self.fail_poll) return G2D_DEVICE_LOST;
        if (self.hang || self.polls < self.polls_until_ready) return G2D_PENDING;
        if (!self.mutate_early) assert(execute(self.operation) == G2D_OK);
        self.active = false;
        return G2D_OK;
    }

    static G2DStatus quiesce(void *context)
    {
        auto &self = get(context);
        ++self.quiesces;
        if (self.fail_quiesce) return G2D_DEVICE_LOST;
        self.active = false;
        return G2D_OK;
    }

    G2DDriverOps ops()
    {
        return {G2D_DRIVER_ABI_VERSION,
                sizeof(G2DDriverOps),
                query,
                create,
                release,
                upload,
                download,
                enqueue,
                poll,
                quiesce};
    }

    void install(uint64_t caps = G2D_CAP_FILL | G2D_CAP_BLIT | G2D_CAP_COMPOSITE)
    {
        G2DDriverDesc desc{G2D_DRIVER_ABI_VERSION, sizeof(G2DDriverDesc), "deterministic-test-device", caps};
        G2DDriverOps  callbacks = ops();
        assert(g2d_register_driver(&desc, &callbacks, this) == G2D_OK);
        // Both inputs live on this stack. The framework must have copied all metadata and callbacks.
        callbacks = {};
        desc      = {};
    }

    void remove()
    {
        assert(g2d_unregister_driver(this) == G2D_OK);
        assert(!live && !active);
    }
};

void test_context_abi_and_startup()
{
    unsigned allocations = live_allocations;
    task_context         = false;
    G2DFence *output     = (G2DFence *)1;
    assert(g2d_runtime_start() == G2D_BAD_CONTEXT);
    assert(g2d_submit(nullptr, 0, nullptr, 0, &output) == G2D_BAD_CONTEXT && !output);
    assert(g2d_register_driver(nullptr, nullptr, nullptr) == G2D_BAD_CONTEXT);
    assert(g2d_service() == G2D_BAD_CONTEXT);
    assert(live_allocations == allocations && !worker_starts);
    task_context = true;
    fail_worker  = true;
    assert(g2d_runtime_start() == G2D_NO_MEMORY);
    fail_worker = false;
    assert(g2d_runtime_start() == G2D_OK && worker_starts == 2);
    assert(g2d_runtime_start() == G2D_OK && worker_starts == 2);
    FakeDevice    device;
    auto          ops = device.ops();
    G2DDriverDesc desc{1, sizeof(G2DDriverDesc), "old", G2D_CAP_FILL};
    assert(g2d_register_driver(&desc, &ops, &device) == G2D_UNSUPPORTED);
    desc.abi_version = G2D_DRIVER_ABI_VERSION;
    ops.struct_size  = 1;
    assert(g2d_register_driver(&desc, &ops, &device) == G2D_INVALID);
    ops          = device.ops();
    ops.download = nullptr;
    assert(g2d_register_driver(&desc, &ops, &device) == G2D_INVALID);
    assert(!device.queries);
}

void test_cpu_ownership_dependencies_and_map()
{
    G2DSurface *source = surface(), *target = surface();
    G2DCommand  first  = fill(source, {103, 47, 80, 127});
    G2DFence   *a      = submit(&first);
    G2DCommand  second = copy(target, source);
    G2DFence   *b      = submit(&second, 1, a);
    first.color        = {};
    second.rect        = {}; // Commands are immutable queue-owned copies.
    g2d_surface_release(source);
    g2d_fence_release(a); // Dependencies and resources stay alive without their caller refs.
    G2DSurfaceMap map{};
    assert(g2d_cpu_begin(target, G2D_ACCESS_READ, &map) == G2D_BUSY);
    assert(g2d_cpu_wait_begin(target, G2D_ACCESS_WRITE, &map, 0) == G2D_BUSY);
    assert(g2d_fence_wait(b, 0) == G2D_PENDING);
    assert(g2d_cpu_wait_begin(target, G2D_ACCESS_READ, &map, 100000000) == G2D_OK);
    assert(g2d_fence_poll(b) == G2D_OK && map.content_version == 2);
    assert(((uint8_t *)map.view.pixels)[0] == 103);
    assert(((uint8_t *)map.view.pixels)[3] == 127);
    assert(g2d_cpu_end(&map, nullptr) == G2D_OK);
    assert(info(b).completed_commands == 1 && info(b).cpu_commands == 1);
    g2d_fence_release(b);
    g2d_surface_release(target);
}

void test_rejections_and_allocation_failure()
{
    G2DSurface *source = surface(), *target = surface();
    G2DCommand  commands[2] = {fill(target), copy(target, source)};
    G2DFence   *output{};
    auto        before = pixels(target);
    commands[1].mode   = 999;
    assert(g2d_submit(commands, 2, nullptr, 0, &output) == G2D_UNSUPPORTED && !output);
    assert(pixels(target) == before);
    commands[1].mode = G2D_COPY_RGBA;
    for (int failure = 0; failure < 3; ++failure)
    {
        unsigned allocations = live_allocations;
        fail_after           = failure;
        assert(g2d_submit(commands, 2, nullptr, 0, &output) == G2D_NO_MEMORY && !output);
        fail_after = -1;
        assert(live_allocations == allocations && pixels(target) == before);
    }
    G2DFence *dependency = submit(commands);
    for (int failure = 0; failure < 4; ++failure)
    {
        unsigned allocations = live_allocations;
        fail_after           = failure;
        assert(g2d_submit(commands, 2, &dependency, 1, &output) == G2D_NO_MEMORY && !output);
        fail_after = -1;
        assert(live_allocations == allocations);
    }
    g2d_fence_cancel(dependency);
    pump(dependency, G2D_CANCELLED);
    g2d_fence_release(dependency);
    assert(pixels(target) == before);
    G2DSurfaceMap lease{};
    assert(g2d_cpu_begin(source, G2D_ACCESS_READ, &lease) == G2D_OK);
    assert(g2d_submit(commands, 2, nullptr, 0, &output) == G2D_BUSY && !output);
    assert(pixels(target) == before); // Partial reservation was rolled back.
    assert(g2d_cpu_end(&lease, nullptr) == G2D_OK);
    assert(g2d_submit(commands, 0, nullptr, 0, &output) == G2D_INVALID);
    assert(g2d_submit(commands, G2D_MAX_COMMANDS + 1, nullptr, 0, &output) == G2D_INVALID);
    G2DFence *nil{};
    assert(g2d_submit(commands, 1, &nil, 1, &output) == G2D_INVALID);
    g2d_surface_release(source);
    g2d_surface_release(target);
}

void test_cancellation_backpressure_and_prefix()
{
    G2DSurface *target      = surface();
    G2DCommand  commands[2] = {fill(target, {1, 2, 3, 4}), fill(target, {99, 98, 97, 96})};
    G2DFence   *a           = submit(commands, 2);
    G2DFence   *b           = submit(commands, 1, a);
    g2d_service();
    assert(info(a).completed_commands == 1);
    assert(g2d_fence_cancel(a) == G2D_OK);
    pump(a, G2D_CANCELLED);
    pump(b, G2D_DEPENDENCY_FAILED);
    assert(pixels(target)[0] == 1 && g2d_surface_content_version(target) == 2);
    g2d_fence_release(a);
    g2d_fence_release(b);
    std::vector<G2DFence *> fences;
    for (unsigned i = 0; i < G2D_MAX_QUEUED_BATCHES; ++i)
        fences.push_back(submit(commands));
    G2DFence *output{};
    assert(g2d_submit(commands, 1, nullptr, 0, &output) == G2D_BUSY && !output);
    for (auto *fence : fences)
    {
        assert(g2d_fence_cancel(fence) == G2D_OK);
        pump(fence, G2D_CANCELLED);
        assert(info(fence).completed_commands == 0);
        g2d_fence_release(fence);
    }
    assert(pixels(target)[0] == 1);
    g2d_surface_release(target);
}

void test_mixed_dispatch_and_cache()
{
    FakeDevice device;
    device.reject_legacy = true;
    device.install();
    // A valid registered backend must never take ownership of legacy stack views.
    uint8_t        borrowed_pixels[16]{};
    G2DSurfaceView borrowed{};
    G2DRect        borrowed_rect{0, 0, 2, 2};
    assert(g2d_view_init_packed(&borrowed, borrowed_pixels, 2, 2, G2D_RGBA8888, G2D_ACCESS_READ_WRITE) == G2D_OK);
    assert(g2d_fill_rect(&borrowed, &borrowed_rect, {1, 2, 3, 4}) == G2D_OK);
    assert(!device.queries && !device.submits && borrowed_pixels[0] == 1);
    G2DSurface *source = surface(), *target = surface(G2D_BGRA8888), *reference = surface(G2D_BGRA8888);
    G2DCommand  commands[5] = {fill(source, {200, 80, 30, 128}), fill(target), copy(target, source, true),
                               copy(target, source), copy(target, target)};
    commands[3].rect        = {-2, -1, 7, 6};
    commands[3].dst_x       = -1;
    commands[3].dst_y       = 1;
    commands[4].rect        = {0, 0, 6, 4};
    commands[4].dst_x       = 1;
    commands[4].dst_y       = 1; // Same-surface overlapping copy must retain memmove semantics.
    G2DFence *fence         = submit(commands, 5);
    pump(fence);
    assert(info(fence).device_commands == 4 && info(fence).cpu_commands == 1);
    assert(device.submits == 4 && device.uploads == 3 && device.downloads == 4 && !device.live);
    assert(device.reentry_checked);
    auto output = pixels(target);
    g2d_fence_release(fence);
    device.remove();
    for (auto &command : commands)
    {
        if (command.dst == target) command.dst = reference;
        if (command.src == target) command.src = reference;
    }
    fence = submit(commands, 5);
    pump(fence);
    assert(pixels(reference) == output);
    g2d_fence_release(fence);
    g2d_surface_release(source);
    g2d_surface_release(target);
    g2d_surface_release(reference);
}

void test_unsupported_and_preaccept_failures()
{
    for (unsigned fault = 0; fault < 6; ++fault)
    {
        FakeDevice device;
        device.only_rgba   = fault == 0;
        device.fail_create = fault == 1;
        device.fail_upload = fault == 2;
        device.reject      = fault == 3;
        device.install(fault == 4 ? G2D_CAP_BLIT : G2D_CAP_FILL);
        G2DSurface *target  = surface(G2D_BGRA8888);
        G2DCommand  command = fill(target, {22, 44, 66, 88});
        G2DFence   *fence   = submit(&command);
        if (fault == 5) fail_after = 0; // Staging allocation fails after acceptance of the managed batch.
        g2d_service();
        fail_after = -1;
        pump(fence);
        assert(info(fence).cpu_commands == 1 && !info(fence).device_commands);
        assert(pixels(target)[0] == 66 && pixels(target)[3] == 88);
        assert(!device.live && !device.active);
        g2d_fence_release(fence);
        g2d_surface_release(target);
        device.remove();
    }
}

void test_partial_device_failure_and_quarantine()
{
    for (unsigned fault = 0; fault < 4; ++fault)
    {
        G2DSurface *source = surface(), *target = surface(), *reference = surface();
        cpu_fill(source, {210, 160, 50, 128});
        cpu_fill(target, {30, 70, 120, 180});
        cpu_fill(reference, {30, 70, 120, 180});
        G2DCommand command = copy(reference, source, true);
        G2DFence  *golden  = submit(&command);
        pump(golden);
        auto expected = pixels(reference);
        g2d_fence_release(golden);
        FakeDevice device;
        device.mutate_early  = fault != 2;
        device.hang          = fault == 0 || fault == 3;
        device.fail_poll     = fault == 1;
        device.fail_download = fault == 2;
        device.fail_quiesce  = fault == 3;
        device.install();
        command.dst     = target;
        G2DFence *fence = submit(&command);
        g2d_service(); // Dispatch. The private GPU copy may already be partially changed.
        assert(info(fence).state == G2D_FENCE_DEVICE_PENDING);
        assert(g2d_fence_wait(fence, 0) == G2D_PENDING);
        if (device.hang)
        {
            assert(g2d_fence_wait(fence, 1000000) == G2D_TIMED_OUT);
            clock_ns += G2D_DEVICE_TIMEOUT_NS;
        }
        for (unsigned step = 0; step < 4 && info(fence).state != G2D_FENCE_QUIESCING; ++step)
            g2d_service();
        assert(info(fence).state == G2D_FENCE_QUIESCING);
        assert(g2d_unregister_driver(&device) == G2D_BUSY);
        g2d_service();
        if (fault == 3)
        {
            assert(g2d_fence_poll(fence) == G2D_PENDING && device.live == 2 && device.active);
            G2DSurfaceMap map{};
            assert(g2d_cpu_begin(target, G2D_ACCESS_READ, &map) == G2D_BUSY);
            assert(g2d_cpu_wait_begin(target, G2D_ACCESS_READ, &map, 1000000) == G2D_TIMED_OUT);
            // Quarantine survives a waiter giving up; retry only reclaims after hardware proves quiescence.
            device.fail_quiesce  = false;
            clock_ns            += 10000000;
        }
        pump(fence);
        assert(pixels(target) == expected); // Non-idempotent blend must be replayed exactly once.
        assert(info(fence).cpu_commands == 1 && info(fence).device_commands == 0);
        assert(info(fence).device_status == (device.hang ? G2D_TIMED_OUT : G2D_DEVICE_LOST));
        assert(!device.active && !device.live);
        g2d_fence_release(fence);
        // A faulted backend stays disabled: further batches use CPU until explicit unregister/register.
        unsigned submitted = device.submits;
        fence              = submit(&command);
        pump(fence);
        assert(device.submits == submitted);
        g2d_fence_release(fence);
        device.remove();
        g2d_surface_release(source);
        g2d_surface_release(target);
        g2d_surface_release(reference);
    }
}

void test_cancel_inflight_and_driver_lifetime()
{
    FakeDevice device;
    device.install();
    G2DSurface *target      = surface();
    G2DCommand  commands[2] = {fill(target, {3, 5, 7, 9}), fill(target, {10, 20, 30, 40})};
    G2DFence   *fence       = submit(commands, 2);
    g2d_service();
    uint64_t generation = device.ticket.device_generation;
    assert(g2d_unregister_driver(&device) == G2D_BUSY);
    assert(g2d_fence_cancel(fence) == G2D_OK);
    pump(fence, G2D_CANCELLED);
    assert(info(fence).completed_commands == 1 && info(fence).device_commands == 1);
    assert(pixels(target)[0] == 3);
    g2d_fence_release(fence);
    device.remove();
    device.install();
    fence = submit(commands);
    g2d_service();
    assert(device.ticket.device_generation > generation && device.ticket.sequence == 1);
    g2d_fence_release(fence); // Drop the final caller reference while the device is still using the resources.
    g2d_surface_release(target);
    for (unsigned i = 0; i < 5; ++i)
        g2d_service();
    device.remove();
}

void test_cancel_timedout_work()
{
    FakeDevice device;
    device.hang = device.mutate_early = true;
    device.install();
    G2DSurface *target  = surface();
    auto        before  = pixels(target);
    G2DCommand  command = fill(target);
    G2DFence   *fence   = submit(&command);
    g2d_service();
    g2d_fence_cancel(fence);
    clock_ns += G2D_DEVICE_TIMEOUT_NS;
    pump(fence, G2D_CANCELLED);
    assert(info(fence).completed_commands == 0 && pixels(target) == before);
    g2d_fence_release(fence);
    g2d_surface_release(target);
    device.remove();
}

void test_device_blend_and_clipping_matrix()
{
    const uint8_t alphas[] = {0, 1, 10, 11, 127, 128, 254, 255};
    for (uint32_t format : {G2D_RGBA8888, G2D_BGRA8888})
    {
        G2DSurface   *source = surface(format, 13, 9), *target = surface(format, 11, 8);
        G2DSurface   *reference = surface(format, 11, 8);
        G2DSurfaceMap map{};
        assert(g2d_cpu_begin(source, G2D_ACCESS_WRITE, &map) == G2D_OK);
        for (unsigned y = 0; y < 9; ++y)
            for (unsigned x = 0; x < 13; ++x)
            {
                uint8_t *pixel = (uint8_t *)map.view.pixels + y * map.view.desc.stride_bytes + x * 4;
                pixel[0]       = (uint8_t)(x * 19 + y);
                pixel[1]       = (uint8_t)(x + y * 23);
                pixel[2]       = (uint8_t)(199 - x * 7);
                pixel[3]       = alphas[x % 8];
            }
        assert(g2d_cpu_end(&map, nullptr) == G2D_OK);
        std::vector<G2DCommand> commands;
        commands.push_back(fill(reference, {77, 49, 103, 180}));
        for (unsigned mode = 0; mode <= G2D_BLEND_LEGACY_PEEK; ++mode)
        {
            G2DCommand command = copy(reference, source, true);
            command.mode       = mode;
            command.rect       = {-2, -1, 13, 10};
            command.dst_x      = -1 + (int)mode;
            command.dst_y      = 1 - (int)mode;
            commands.push_back(command);
        }
        for (unsigned mode = 0; mode <= G2D_COPY_RGB_ZERO_ALPHA; ++mode)
        {
            G2DCommand command      = copy(reference, source);
            command.mode            = mode;
            command.alpha_threshold = 10;
            command.rect            = {1, 2, 6, 5};
            command.dst_x           = 3;
            command.dst_y           = 2;
            commands.push_back(command);
        }
        G2DCommand empty = fill(reference);
        empty.rect       = {-2147483647, 0, 2, 4};
        commands.push_back(empty);
        G2DFence *golden = submit(commands.data(), (unsigned)commands.size());
        pump(golden);
        auto expected = pixels(reference);
        g2d_fence_release(golden);
        for (auto &command : commands)
            command.dst = target;
        FakeDevice device;
        device.install();
        G2DFence *fence = submit(commands.data(), (unsigned)commands.size());
        pump(fence);
        assert(pixels(target) == expected);
        assert(info(fence).device_commands == 8 && info(fence).cpu_commands == 1);
        assert(g2d_surface_content_version(target) == 9);
        g2d_fence_release(fence);
        device.remove();
        g2d_surface_release(source);
        g2d_surface_release(target);
        g2d_surface_release(reference);
    }
}

void test_recovery_preserves_completed_device_prefix()
{
    G2DSurface *source = surface(), *target = surface(), *reference = surface();
    cpu_fill(source, {200, 80, 30, 128});
    cpu_fill(target, {50, 70, 90, 170});
    cpu_fill(reference, {50, 70, 90, 170});
    G2DCommand commands[3] = {copy(reference, source, true), copy(reference, source, true),
                              copy(reference, source, true)};
    G2DFence  *golden      = submit(commands, 3);
    pump(golden);
    auto expected = pixels(reference);
    g2d_fence_release(golden);
    for (auto &command : commands)
        command.dst = target;
    FakeDevice device;
    device.install();
    G2DFence *fence = submit(commands, 3);
    for (unsigned i = 0; i < 10 && !info(fence).completed_commands; ++i)
        g2d_service();
    assert(info(fence).device_commands == 1);
    device.hang = device.mutate_early = true;
    g2d_service();
    clock_ns += G2D_DEVICE_TIMEOUT_NS;
    pump(fence);
    assert(info(fence).device_commands == 1 && info(fence).cpu_commands == 2);
    assert(g2d_surface_content_version(target) == 5 && pixels(target) == expected);
    g2d_fence_release(fence);
    device.remove();
    g2d_surface_release(source);
    g2d_surface_release(target);
    g2d_surface_release(reference);
}

void test_concurrent_publication_and_mapping()
{
    std::atomic<bool>        done{false};
    std::thread              worker([&] {
        while (!done)
        {
            g2d_service();
            std::this_thread::yield();
        }
    });
    std::vector<std::thread> producers;
    for (unsigned index = 0; index < 4; ++index)
        producers.emplace_back([index] {
            G2DSurface *target = surface();
            for (unsigned round = 0; round < 100; ++round)
            {
                G2DCommand command = fill(target, {(uint8_t)(round + index), 22, 33, 255});
                G2DFence  *fence{};
                for (;;)
                {
                    G2DStatus status = g2d_submit(&command, 1, nullptr, 0, &fence);
                    if (status == G2D_OK) break;
                    assert(status == G2D_BUSY);
                    std::this_thread::yield();
                }
                while (g2d_fence_poll(fence) == G2D_PENDING)
                    std::this_thread::yield();
                assert(g2d_fence_poll(fence) == G2D_OK);
                assert(pixels(target)[0] == (uint8_t)(round + index));
                g2d_fence_release(fence);
            }
            g2d_surface_release(target);
        });
    for (auto &producer : producers)
        producer.join();
    done = true;
    worker.join();
}
} // namespace

int main()
{
    test_context_abi_and_startup();
    test_cpu_ownership_dependencies_and_map();
    test_rejections_and_allocation_failure();
    test_cancellation_backpressure_and_prefix();
    test_mixed_dispatch_and_cache();
    test_unsupported_and_preaccept_failures();
    test_partial_device_failure_and_quarantine();
    test_cancel_inflight_and_driver_lifetime();
    test_cancel_timedout_work();
    test_device_blend_and_clipping_matrix();
    test_recovery_preserves_completed_device_prefix();
    test_concurrent_publication_and_mapping();
    G2DQueueStats stats{};
    assert(g2d_queue_stats(&stats) == G2D_OK);
    assert(!stats.queued_batches && stats.submitted == stats.completed && stats.device_timeouts == 4);
    assert(stats.quiesce_failures && stats.device_commands && stats.cpu_commands && stats.fallbacks);
    assert(live_allocations == 0);
    std::puts(
        "2D queue: ownership, dependencies, mixed dispatch, timeout, quarantine, cancellation and concurrency passed");
}
