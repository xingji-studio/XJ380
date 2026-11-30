// The adapter has separate GPU storage; queue, Surface and worker are production code.
#include "../kmod/graphics/gpu/cursor_handoff.h"
#include "../kmod/graphics/gpu/display_patch.h"
#include <fbdev.h>
#include <graphics/accel2d_device_frame.h>
#include <graphics/gpu_runtime.h>
#include <graphics/perf.h>
#include <serial_overlay.h>
#include <string>
#define main existing_queue_main
#include "accel2d_queue_harness.cpp"
#undef main

enum class Output
{
    None,
    Accelerated,
    Recovering,
    VirtioCpu,
    VirtioRestarting,
    VmwareCpu,
    VmwareRestarting,
    FirmwareCpu,
    FirmwareRender,
    Lost
};

static unsigned cpu_uploads, cpu_presents;
static bool     cpu_recovery_enabled;

struct CpuOutput
{
    G2DStatus upload(void *, const G2DSurfaceView &, const gpu::DisplayPatch *panel)
    {
        assert(cpu_recovery_enabled);
        assert(panel && panel->source.pixels);
        ++cpu_uploads;
        return G2D_OK;
    }
    G2DStatus present(void *)
    {
        assert(cpu_recovery_enabled);
        ++cpu_presents;
        return G2D_OK;
    }
    G2DStatus present_cpu(const G2DSurfaceView &, const G2DRect *, const gpu::DisplayPatch *)
    {
        assert(false);
        return G2D_INVALID;
    }
};

struct TestDisplayState
{
    const FrameBufferConfig *firmware{};
    FrameBufferConfig        mirror{};
    struct
    {
        uint16_t vendor{0x1af4}, device{0x1050};
    } pci;
    CpuOutput virtio_cpu, vmware_cpu;
    struct { uint64_t partial_scanout_pixels() const { return 0; } } virgl;
    struct
    {
        bool take_trace(gpu::IntelBatchTime &)
        {
            return false;
        }
        uint64_t dropped_traces()
        {
            return 0;
        }
    } skylake;
    void                   *cpu_scanout{};
    G2DSurface             *surface{}, *composed_surface{}, *overlay_surface{}, *overlay_output{};
    G2DFence               *pending{}, *overlay_pending{};
    G2DRect                 composed_damage{};
    GraphicsPerfStamp       pending_performance{};
    struct
    {
        uint64_t started_ns{}, submitted_ns{}, completed_ns{}, generation{};
        bool active{}, presented{};
    } direct_frame;
    GraphicsGpuPresentStats present_stats{};
    Output                  output{Output::Accelerated};
    uint64_t                framebuffer_generation{}, overlay_generation{}, last_attempt{}, frames{};
    uint64_t composed_damage_generation{}, overlay_framebuffer_generation{}, overlay_present_generation{};
    uint32_t restart_attempts{};
    bool     selected{true}, announced{}, restored_frame_pending{}, cpu_visible{}, accelerated_copy_valid{};
    bool     composed_announced{};
    bool     composed_damage_pending{}, composed_resync_requested{}, overlay_output_pending{};
    bool     composed_present_waiting{};
    bool     overlay_output_valid{};
    bool     overlay_partial_announced{};
    struct
    {
        G2DFence *merge{};
        uint64_t  framebuffer_generation{}, overlay_generation{};
        bool      ready{};
    } direct_overlay;
    bool     cpu_rebuild_pending{};
    uint64_t cpu_rebuild_generation{};
};

static TestDisplayState        state;
static gpu::FrameTimingTracker frame_timing;
static gpu::CursorHandoff      cursor_handoff;
static uint64_t                framebuffer_version{1}, overlay_version{1};
static bool                    display_worker{true}, overlay_visible{true};
static bool                    permission_displayed;
static SerialOverlayRect       overlay_rect{40, 32, 60, 46};
static constexpr uint32_t      overlay_stride = 24 * 4; // Exercise padding independent of the framebuffer pitch.
static uint8_t                 overlay_pixels[overlay_stride * 14];
static unsigned                recoveries;
static std::vector<std::string> timing_lines;
static bool                    damage_pending;
static bool                    damage_exact{true}, damage_complete{};
static bool                    advance_generation_on_read{};
static FbdevDamageRect         published_damage{};
struct SHEET_INFO;
static SHEET_INFO *sht_img{};
static unsigned    resync_requests;
static void        refresh_part_sheet(SHEET_INFO *, int, int, int, int)
{
    ++resync_requests;
}

uint64_t gpu_now_ns()
{
    return clock_ns.load();
}
bool graphics_gpu_is_worker()
{
    return display_worker;
}
void graphics_gpu_initialize(const FrameBufferConfig &)
{
    assert(false);
}
uint64_t fbdev_present_generation()
{
    const uint64_t observed = framebuffer_version;
    if (advance_generation_on_read)
    {
        // A producer finishes another write before the update lock is taken.
        ++framebuffer_version;
        advance_generation_on_read = false;
    }
    return observed;
}
uint64_t serial_overlay_present_generation()
{
    return overlay_version;
}
bool graphics_permissions_active() { return permission_displayed; }
extern "C" bool serial_overlay_present_frame(SerialOverlayFrame *frame)
{
    if (!overlay_visible) return false;
    *frame = {overlay_rect, overlay_pixels, overlay_stride};
    return true;
}
bool fbdev_take_present_damage(FbdevDamageRect *damage)
{
    if (!damage_pending) return false;
    *damage        = published_damage;
    damage_pending = false;
    return true;
}
bool fbdev_take_present_update(FbdevPresentUpdate *update)
{
    if (!damage_pending) return false;
    *update        = {published_damage, framebuffer_version, damage_exact, damage_complete};
    damage_pending = false;
    return true;
}
bool graphics_diagnostics_start()
{
    return true;
}
template <class... Args>
void graphics_diagnostics_printf(const char *format, Args... args)
{
    char line[1024];
    std::snprintf(line, sizeof(line), format, args...);
    if (std::strncmp(line, "FRAME_TIME ", 11) == 0) timing_lines.emplace_back(line);
}
template <class... Args>
void write_serial_fmt(const char *, Args...)
{
}
static void begin_recovery()
{
    ++recoveries;
    state.output = cpu_recovery_enabled ? Output::VirtioCpu : Output::Recovering;
    state.cpu_visible = false; // start_cpu_output() invalidates the old owner's visibility.
}
[[maybe_unused]] static void restart_acceleration(uint64_t)
{
    // This fixture has no restart budget. It observes the recovered CPU owner.
    assert(cpu_recovery_enabled);
}

#include "gpu_composed_production.inc"

namespace {
constexpr uint32_t width = 64, height = 48;
const G2DColor     background{37, 79, 173, 255};
const G2DColor     overlay_color{201, 22, 99, 0};
uint32_t           native_format = G2D_RGBA8888;
uint64_t           native_present_delay_ns;
bool               native_present_busy;

G2DStatus native_present(void *context, void *object, const G2DSurfaceDesc *desc)
{
    assert(desc && desc->format == native_format);
    if (native_present_busy) return G2D_BUSY; // Rejection accepts no device work.
    clock_ns += native_present_delay_ns;
    return FakeDevice::present(context, object, desc);
}

G2DStatus native_present_damage(void *context, void *object, const G2DSurfaceDesc *desc, const G2DRect *damage)
{
    assert(desc && desc->format == native_format);
    if (native_present_busy) return G2D_BUSY;
    clock_ns += native_present_delay_ns;
    return FakeDevice::present_damage(context, object, desc, damage);
}

void check_pixel(const FakeDevice &device, uint32_t x, uint32_t y, G2DColor color)
{
    assert(!device.scanout.empty() && device.scanout.size() % height == 0);
    const size_t stride = device.scanout.size() / height;
    const auto  *p      = device.scanout.data() + y * stride + x * 4;
    const uint8_t red = native_format == G2D_BGRA8888 ? p[2] : p[0];
    const uint8_t blue = native_format == G2D_BGRA8888 ? p[0] : p[2];
    if (red != color.r || p[1] != color.g || blue != color.b)
        std::fprintf(stderr, "pixel %u,%u is %u,%u,%u, expected %u,%u,%u\n", x, y, p[0], p[1], p[2], color.r, color.g,
                     color.b);
    assert(red == color.r && p[1] == color.g && blue == color.b);
}

void paint_panel(G2DColor color)
{
    const bool bgra = native_format == G2D_BGRA8888;
    for (int y = 0; y < overlay_rect.y2 - overlay_rect.y1; ++y)
        for (int x = 0; x < overlay_rect.x2 - overlay_rect.x1; ++x)
        {
            auto *pixel = overlay_pixels + y * overlay_stride + x * 4;
            pixel[0] = bgra ? color.b : color.r;
            pixel[1] = color.g;
            pixel[2] = bgra ? color.r : color.b;
            pixel[3] = color.a;
        }
    ++overlay_version;
}

void service_display()
{
    for (unsigned i = 0; i < 32; ++i)
    {
        clock_ns += 20000000;
        g2d_service();
        graphics_gpu_service();
    }
    assert(!state.pending && !state.overlay_pending);
}

void direct_frame_completion(bool bgra, bool check_cursor)
{
    state = {};
    frame_timing = {};
    cursor_handoff = {};
    timing_lines.clear();
    framebuffer_version = overlay_version = 1;
    overlay_visible = false;
    display_worker = true;
    damage_pending = advance_generation_on_read = false;
    native_format = bgra ? G2D_BGRA8888 : G2D_RGBA8888;
    native_present_delay_ns = 7000000;
    FakeDevice device;
    device.install_native();
    const G2DDisplayOps ops{G2D_DISPLAY_ABI_VERSION, sizeof(G2DDisplayOps), native_present, native_present_damage};
    assert(g2d_register_display(&device, &ops) == G2D_OK);
    device.fail_download = true;
    std::vector<uint8_t> stale_mirror(width * height * 4, 0);
    state.mirror = {stale_mirror.data(), width, width, height, bgra ? PixelFormat::kBGRR : PixelFormat::kRGBR};
    state.firmware = &state.mirror;
    state.surface = surface(native_format, width, height);
    G2DSurface *scene = surface(native_format, width, height);
    const auto command = fill(scene, background);
    G2DFence *fence = nullptr;
    assert(g2d_submit_device_frame(&command, 1, nullptr, 0, &fence) == G2D_OK);
    pump(fence);
    g2d_fence_release(fence);

    auto start = [&] {
        gpu::FrameTime frame{};
        frame.request.add(clock_ns.load() - 1000, true);
        frame.started_ns = clock_ns.load();
        frame.width = width;
        frame.height = height;
        frame.full = true;
        graphics_gpu_frame_started(frame.started_ns);
        return frame;
    };
    auto ready = [&](gpu::FrameTime frame) {
        clock_ns += 1000000; // Sheet bookkeeping follows the synchronous presentation.
        frame.ready_ns = clock_ns.load();
        graphics_gpu_frame_ready(frame);
    };
    auto separate = [&] {
        cursor_handoff = {};
        cursor_handoff.allow(true);
        cursor_handoff.separate(true);
    };

    clock_ns += 1000000000;
    separate();
    auto frame = start();
    const uint64_t submitted = clock_ns.load();
    assert(graphics_gpu_present_composed(scene) == G2D_OK);
    const uint64_t completed = clock_ns.load();
    const unsigned presents = device.presents;
    assert(!cursor_handoff.visible());
    ready(frame);
    assert(device.presents == presents); // No overlay or extra submission may repair the handoff.
    check_pixel(device, 4, 4, background);
    if (check_cursor)
    {
        assert(cursor_handoff.visible());
        // The CPU framebuffer generation need not change for a GPU-only frame.
        // Never reuse the previous successful presentation for this new frame.
        separate();
        frame = start();
        ready(frame);
        assert(!cursor_handoff.visible());

        separate();
        frame = start();
        assert(graphics_gpu_present_composed(scene) == G2D_OK);
        cursor_handoff.separate(false);
        cursor_handoff.separate(true); // Completion belongs to the older separation epoch.
        ready(frame);
        assert(!cursor_handoff.visible());

        separate();
        frame = start();
        native_present_busy = true;
        assert(graphics_gpu_present_composed(scene) == G2D_BUSY);
        native_present_busy = false;
        ready(frame);
        assert(!cursor_handoff.visible());

        separate();
        frame = start();
        assert(graphics_gpu_present_composed(scene) == G2D_OK);
        frame.failed = true; // A failed frame-wide publication is not cursor-clear proof.
        ready(frame);
        assert(!cursor_handoff.visible());

        separate();
        frame = start();
        assert(graphics_gpu_present_composed(scene) == G2D_OK);
        ++frame.started_ns; // Even a mismatched callback cannot consume this acknowledgement.
        ready(frame);
        assert(!cursor_handoff.visible());
    }
    else
    {
        gpu::FrameTime sample{};
        assert(frame_timing.pop(sample));
        assert(sample.full && sample.gpu_completion && !sample.failed && sample.status == G2D_OK);
        assert(sample.started_ns == frame.started_ns && sample.ready_ns == submitted);
        assert(sample.submitted_ns == submitted && sample.completed_ns == completed);
        assert(sample.request.requests == 1 && sample.coalesced == 0);
        gpu::FrameTime extra{};
        assert(!frame_timing.pop(extra));
        assert(!frame_timing.idle(completed + 500000000 - 1, 500000000));
        assert(frame_timing.idle(completed + 500000000, 500000000));
        frame_timing.record(sample);
        clock_ns = completed + 500000000 - 1;
        graphics_gpu_service();
        assert(timing_lines.empty() && device.presents == presents);
        clock_ns = completed + 600000000;
        graphics_gpu_service();
        assert(timing_lines.size() == 1 && device.presents == presents);
        assert(timing_lines[0].find("endpoint=gpu-present-complete") != std::string::npos);
    }
    assert(framebuffer_version == 1 && device.downloads == 0);
    g2d_surface_release(scene);
    g2d_surface_release(state.composed_surface);
    g2d_surface_release(state.surface);
    state = {};
    device.remove();
    assert(live_allocations == 0);
    native_present_delay_ns = 0;
    std::printf("direct-frame case=%s format=%u extra_presents=0 downloads=0 PASS\n",
                check_cursor ? "cursor" : "timing", native_format);
}

void overlay_after_gpu_only_frame(bool bgra)
{
    state               = {};
    state.pci.vendor    = 0x15ad;
    framebuffer_version = overlay_version = 1;
    overlay_visible = false;
    display_worker  = true;
    damage_pending                   = false;
    recoveries = resync_requests = 0;
    cpu_uploads = cpu_presents = 0;
    cpu_recovery_enabled = false;
    advance_generation_on_read = false;
    native_format = bgra ? G2D_BGRA8888 : G2D_RGBA8888;
    FakeDevice device;
    device.install_native();
    const G2DDisplayOps ops{G2D_DISPLAY_ABI_VERSION, sizeof(G2DDisplayOps), native_present, native_present_damage};
    assert(g2d_register_display(&device, &ops) == G2D_OK);
    device.fail_download = true;
    std::vector<uint8_t> stale_mirror(width * height * 4, 0);
    state.mirror        = {stale_mirror.data(), width, width, height, bgra ? PixelFormat::kBGRR : PixelFormat::kRGBR};
    state.firmware      = &state.mirror;
    state.surface       = surface(native_format, width, height);
    G2DSurface *scene   = surface(native_format, width, height);
    assert(graphics_gpu_composed_format() == native_format);
    const auto  command = fill(scene, background);
    G2DFence   *fence   = nullptr;
    assert(g2d_submit_device_frame(&command, 1, nullptr, 0, &fence) == G2D_OK);
    pump(fence);
    g2d_fence_release(fence);
    G2DSurfaceMap map{};
    assert(g2d_cpu_begin(scene, G2D_ACCESS_READ, &map) == G2D_BUSY);
    assert(graphics_gpu_present_composed(scene) == G2D_OK);
    g2d_surface_release(scene); // Exactly the ownership handoff used by sheet.cpp.
    check_pixel(device, 4, 4, background);
    auto present_scene = [](G2DSurface *target) {
        const G2DStatus status = graphics_gpu_present_composed(target);
        if (status == G2D_PENDING)
        {
            service_display();
            assert(graphics_gpu_present_composed(target) == G2D_OK);
        }
        else assert(status == G2D_OK);
    };

    auto paint = [&](SerialOverlayRect rect, G2DColor color) {
        for (int y = rect.y1; y < rect.y2; ++y)
            for (int x = rect.x1; x < rect.x2; ++x)
            {
                auto *pixel = stale_mirror.data() + (y * width + x) * 4;
                pixel[0]    = bgra ? color.b : color.r;
                pixel[1]    = color.g;
                pixel[2]    = bgra ? color.r : color.b;
                pixel[3]    = color.a;
            }
    };
    auto publish = [&](SerialOverlayRect rect) {
        published_damage = {uint32_t(rect.x1), uint32_t(rect.y1), uint32_t(rect.x2), uint32_t(rect.y2)};
        damage_pending   = true;
        damage_exact     = true;
        damage_complete  = rect.x1 == 0 && rect.y1 == 0 && rect.x2 == int(width) && rect.y2 == int(height);
        ++framebuffer_version;
    };
    // Only the overlay changes. Every other CPU pixel is deliberately stale.
    paint_panel(overlay_color);
    // A completed scene awaiting admission has priority after accepted work
    // drains. The overlay must not continually refill the display queue.
    native_present_busy = true;
    assert(graphics_gpu_present_composed(state.composed_surface) == G2D_BUSY);
    native_present_busy = false;
    overlay_visible = true;
    const auto waiting_presents = device.presents;
    service_display();
    assert(device.presents == waiting_presents);
    present_scene(state.composed_surface);
    service_display();
    check_pixel(device, 4, 4, background);
    check_pixel(device, 45, 35, overlay_color);
    assert(device.downloads == 0 && !state.overlay_output->cpu_valid);
    assert(state.composed_surface && state.composed_surface->references > 0);
    assert(graphics_gpu_composed_scene_state() == GraphicsGpuComposedSceneState::Ready);

    // Hiding reveals the retained GPU scene without copying stale backing
    // pages into either the CPU mirror or that GPU scene.
    overlay_visible           = false;
    const auto before_restore = framebuffer_version;
    assert(graphics_gpu_restore_composed_scene());
    service_display();
    assert(framebuffer_version == before_restore);
    check_pixel(device, 4, 4, background);
    check_pixel(device, 45, 35, background);

    // A bounded CPU publication must update the retained GPU scene without
    // copying stale mirror pixels outside its exact damage rectangle.
    const G2DColor patch_color{223, 31, 87, 255};
    paint(overlay_rect, patch_color);
    publish(overlay_rect);
    const unsigned batches_before_partial = device.native_submits;
    const unsigned presents_before_partial = device.presents;
    service_display();
    check_pixel(device, 4, 4, background);
    check_pixel(device, 45, 35, patch_color);
    check_pixel(device, 61, 35, background);
    assert(state.composed_surface && !state.composed_surface->cpu_valid);
    assert(device.native_submits == batches_before_partial + 1);
    assert(device.presents == presents_before_partial + 1);
    assert(!state.composed_damage_pending);

    // A rejected allocation leaves the new overlay generation unconsumed.
    overlay_visible = true;
    paint_panel(overlay_color);
    const auto generation  = state.overlay_generation;
    fail_after             = 0;
    clock_ns              += 20000000;
    graphics_gpu_service();
    fail_after = -1;
    assert(state.overlay_generation == generation && !state.pending && !state.overlay_pending);
    service_display();
    check_pixel(device, 4, 4, background);
    check_pixel(device, 45, 35, overlay_color);

    // Input arriving while the first overlay is queued is a later version;
    // the accepted upload lease remains pinned until its dependency retires.
    paint_panel({51, 52, 53, 0});
    clock_ns += 20000000;
    graphics_gpu_service();
    assert(state.pending && !graphics_gpu_can_present_composed());
    assert(graphics_gpu_composed_scene_state() == GraphicsGpuComposedSceneState::Busy);
    assert(g2d_cpu_begin(state.overlay_surface, G2D_ACCESS_WRITE, &map) == G2D_BUSY);
    paint_panel({61, 62, 63, 0});
    service_display();
    assert(graphics_gpu_composed_scene_state() == GraphicsGpuComposedSceneState::Ready);
    check_pixel(device, 45, 35, {61, 62, 63, 0});
    check_pixel(device, 4, 4, background);

    // The merge may be accepted even when allocating its presentation fails.
    // Keep that exact merge and its upload lease until admission can retry.
    paint_panel({71, 72, 73, 0});
    const auto previous_overlay  = state.overlay_generation;
    fail_after                   = 4; // Device-frame metadata succeeds; presentation allocation fails.
    clock_ns                    += 20000000;
    graphics_gpu_service();
    fail_after = -1;
    assert(state.overlay_pending && !state.pending && state.overlay_generation == previous_overlay);
    assert(g2d_cpu_begin(state.overlay_surface, G2D_ACCESS_WRITE, &map) == G2D_BUSY);
    service_display();
    check_pixel(device, 4, 4, background);
    check_pixel(device, 45, 35, {71, 72, 73, 0});

    // Two disjoint corner writes can have a full-screen bounding union without
    // publishing a complete CPU image. Its stale interior must not replace GPU pixels.
    sht_img = reinterpret_cast<SHEET_INFO *>(uintptr_t(1));
    paint({0, 0, 2, 2}, {111, 0, 0, 255});
    paint({int(width) - 2, int(height) - 2, int(width), int(height)}, {0, 111, 0, 255});
    publish({0, 0, int(width), int(height)});
    damage_exact = damage_complete = false;
    const auto presents            = device.presents;
    service_display();
    assert(resync_requests == 1 && device.presents == presents && state.composed_surface);
    check_pixel(device, 4, 4, background);
    // Missing damage history must not repeatedly queue the same rebuild.
    ++framebuffer_version;
    service_display();
    assert(resync_requests == 1 && device.presents == presents && state.composed_surface);
    sht_img = nullptr;

    // A verified complete CPU frame can return to the existing fast path.
    paint({0, 0, int(width), int(height)}, {91, 92, 93, 255});
    publish({0, 0, int(width), int(height)});
    service_display();
    assert(!state.composed_surface && !state.composed_resync_requested);
    assert(graphics_gpu_composed_scene_state() == GraphicsGpuComposedSceneState::Unavailable);
    check_pixel(device, 4, 4, {91, 92, 93, 255});
    check_pixel(device, 45, 35, {71, 72, 73, 0});
    overlay_visible = false;
    service_display();
    check_pixel(device, 45, 35, {91, 92, 93, 255});

    // Replacing that CPU frame with another GPU-owned scene retains the new
    // canvas even after its producer drops the transferred reference.
    scene                  = surface(native_format, width, height);
    const auto replacement = fill(scene, background);
    assert(g2d_submit_device_frame(&replacement, 1, nullptr, 0, &fence) == G2D_OK);
    pump(fence);
    g2d_fence_release(fence);
    overlay_visible = true;
    paint_panel(overlay_color);
    present_scene(scene);
    g2d_surface_release(scene);
    // The replacement scene does not contain the already painted debug
    // overlay. It must be reapplied even without another log generation.
    service_display();
    check_pixel(device, 4, 4, background);
    check_pixel(device, 45, 35, overlay_color);
    assert(device.downloads == 0);

    // Loss must drain the accepted display fence before dropping authority.
    // The RAM mirror is deliberately older than the GPU scene. A CPU owner
    // must wait for a complete new publication, not expose that old backing.
    cpu_recovery_enabled = true;
    sht_img = reinterpret_cast<SHEET_INFO *>(uintptr_t(1));
    const unsigned previous_resyncs = resync_requests;
    device.present_result = G2D_DEVICE_LOST;
    ++overlay_version;
    for (unsigned i = 0; i < 32 && !recoveries; ++i)
    {
        clock_ns += 20000000;
        g2d_service();
        graphics_gpu_service();
    }
    assert(recoveries && !state.composed_surface && !state.pending && !state.overlay_pending);
    service_display();
    assert(cpu_uploads == 0 && cpu_presents == 0);
    assert(resync_requests == previous_resyncs + 1 && state.cpu_rebuild_pending);
    assert(!state.cpu_visible);

    // A fresh small write or a bounding union spanning the full screen is
    // still not proof that every CPU pixel has been rebuilt.
    publish({1, 1, 2, 2});
    service_display();
    assert(cpu_uploads == 0 && state.cpu_rebuild_pending);
    publish({0, 0, int(width), int(height)});
    damage_complete = damage_exact = false;
    service_display();
    assert(cpu_uploads == 0 && state.cpu_rebuild_pending);

    // Only the acknowledged complete CPU scene may become visible. Subsequent
    // unchanged worker turns must not upload or present the same frame again.
    paint({0, 0, int(width), int(height)}, background);
    publish({0, 0, int(width), int(height)});
    advance_generation_on_read = true;
    service_display();
    assert(cpu_uploads == 1 && cpu_presents == 1 && state.cpu_visible && !state.cpu_rebuild_pending);
    sht_img = nullptr;
    cpu_recovery_enabled = false;

    g2d_surface_release(state.composed_surface);
    g2d_surface_release(state.overlay_surface);
    g2d_surface_release(state.overlay_output);
    g2d_surface_release(state.surface);
    state = {};
    device.remove();
    assert(live_allocations == 0);
    std::printf("composed overlay format=%u native_presents=matched downloads=0 stale_cpu_presents=0\n", native_format);
}

void resident_overlay(uint16_t vendor, uint32_t format)
{
    state = {};
    state.pci.vendor = vendor;
    overlay_visible = true;
    native_format = format;
    const bool bgra = format == G2D_BGRA8888;
    FakeDevice device;
    device.install_native();
    device.fail_download = true;
    const G2DDisplayOps ops{G2D_DISPLAY_ABI_VERSION, sizeof(G2DDisplayOps), native_present, native_present_damage};
    assert(g2d_register_display(&device, &ops) == G2D_OK);
    const G2DRect full{0, 0, width, height}, scene_damage{3, 4, 4, 3};
    const G2DColor accent{7, 29, 203, 255};
    std::vector<uint8_t> mirror(width * height * 4, 0);
    state.mirror  = {mirror.data(), width, width, height, bgra ? PixelFormat::kBGRR : PixelFormat::kRGBR};
    state.surface = surface(native_format, width, height);
    G2DSurface *scene = surface(native_format, width, height);
    auto render = [&](const G2DRect &area, G2DColor color) {
        auto command = fill(scene, color);
        command.rect = area;
        G2DFence *fence{};
        assert(g2d_submit_device_frame(&command, 1, nullptr, 0, &fence) == G2D_OK);
        pump(fence);
        g2d_fence_release(fence);
    };
    auto paint = [&](const SerialOverlayRect &area, G2DColor color) {
        for (int y = area.y1; y < area.y2; ++y)
            for (int x = area.x1; x < area.x2; ++x)
            {
                auto *pixel = mirror.data() + (y * width + x) * 4;
                pixel[0] = bgra ? color.b : color.r;
                pixel[1] = color.g;
                pixel[2] = bgra ? color.r : color.b;
                pixel[3] = color.a;
            }
    };
    auto check_damage = [&](const G2DRect &area) {
        const auto point = device.last_present_damage;
        assert(point.x == area.x && point.y == area.y && point.width == area.width && point.height == area.height);
    };
    const uint32_t overlay_width = uint32_t(overlay_rect.x2 - overlay_rect.x1);
    const uint32_t overlay_height = uint32_t(overlay_rect.y2 - overlay_rect.y1);
    const G2DRect panel{overlay_rect.x1, overlay_rect.y1, overlay_width, overlay_height};
    paint_panel(overlay_color);
    render(full, background);
    assert(graphics_gpu_present_composed(scene, &full) == G2D_PENDING);
    service_display();
    assert(device.presents == 0); // No intermediate undecorated frame.
    assert(graphics_gpu_present_composed(scene, &full) == G2D_OK);
    assert(device.presents == 1 && state.overlay_output_valid && state.composed_surface == scene);
    service_display();
    assert(device.presents == 1); // The panel must not cause another scanout.
    check_damage(full);
    check_pixel(device, 45, 35, overlay_color);

    const auto uploads = device.uploads;
    render(scene_damage, accent);
    assert(graphics_gpu_present_composed(scene, &scene_damage) == G2D_PENDING);
    service_display();
    check_pixel(device, 4, 4, background);
    assert(device.presents == 1 && graphics_gpu_present_composed(scene, &scene_damage) == G2D_OK);
    check_damage(scene_damage);
    check_pixel(device, 4, 4, accent);
    check_pixel(device, 45, 35, overlay_color);
    assert(device.presents == 2 && device.uploads == uploads);

    // Overlay-only updates use the same output, without reading the scene
    // back to the deliberately stale CPU mirror.
    const G2DColor overlay_next{210, 25, 60, 0};
    paint_panel(overlay_next);
    if (vendor == 0x15ad)
    {
        const auto displayed = state.overlay_generation;
        clock_ns += 20000000;
        graphics_gpu_service(true);
        assert(device.presents == 2 && !state.pending && !state.overlay_pending);
        assert(state.overlay_generation == displayed && device.uploads == uploads);
        check_pixel(device, 45, 35, overlay_color);
    }
    service_display();
    assert(device.presents == 3);
    check_damage(panel);
    check_pixel(device, 4, 4, accent);
    check_pixel(device, 45, 35, overlay_next);

    // An overlapping scene update preserves the opaque panel. If a trusted
    // dialog opens during a merge, acknowledge the clean scene instead.
    const G2DRect crossing{panel.x - 1, panel.y + 2, 8, 4};
    render(crossing, accent);
    assert(graphics_gpu_present_composed(scene, &crossing) == G2D_PENDING);
    service_display();
    assert(graphics_gpu_present_composed(scene, &crossing) == G2D_OK);
    check_damage(crossing);
    check_pixel(device, 39, 35, accent);
    check_pixel(device, 45, 35, overlay_next);
    assert(device.uploads == uploads + 1); // Only the new panel content uploaded.
    render(crossing, background);
    assert(graphics_gpu_present_composed(scene, &crossing) == G2D_PENDING);
    permission_displayed = true;
    service_display();
    assert(graphics_gpu_present_composed(scene, &crossing) == G2D_OK);
    assert(!state.overlay_output_valid);
    check_pixel(device, 45, 35, background);
    permission_displayed = false;
    service_display(); // Visibility can change without a new serial record.
    check_pixel(device, 45, 35, overlay_next);

    // A CPU patch published during the merge still has to be applied.
    render(scene_damage, background);
    assert(graphics_gpu_present_composed(scene, &scene_damage) == G2D_PENDING);
    paint({8, 6, 12, 10}, accent);
    published_damage = {8, 6, 12, 10};
    damage_pending = true;
    ++framebuffer_version;
    service_display();
    assert(graphics_gpu_present_composed(scene, &scene_damage) == G2D_OK && damage_pending);
    service_display();
    check_damage({8, 6, 4, 4});
    check_pixel(device, 4, 4, background);
    check_pixel(device, 9, 8, accent);
    check_pixel(device, 45, 35, overlay_next);

    // The worker renders the serial panel between a CPU publication and
    // native display service. The scene must retain the CPU pixels under it.
    const SerialOverlayRect covered_patch{44, 34, 48, 37};
    paint(covered_patch, accent);
    published_damage = {44, 34, 48, 37};
    damage_pending = true;
    ++framebuffer_version;
    paint_panel(overlay_next);
    service_display();
    check_pixel(device, 45, 35, overlay_next);
    check_pixel(device, 9, 8, accent);

    overlay_visible = false;
    const auto published = framebuffer_version;
    service_display();
    assert(framebuffer_version == published); // No read from either live fbdev page.
    check_pixel(device, 45, 35, accent);
    check_pixel(device, 43, 35, background);
    check_pixel(device, 48, 35, background);
    check_pixel(device, 9, 8, accent);

    // The clean CPU patch must survive if a trusted dialog suppresses an
    // accepted decoration before its scanout can be queued.
    overlay_visible = true;
    service_display();
    check_pixel(device, 45, 35, overlay_next);
    const G2DColor retry_patch{65, 123, 171, 255};
    paint(covered_patch, retry_patch);
    published_damage = {44, 34, 48, 37};
    damage_pending = true;
    ++framebuffer_version;
    paint_panel(overlay_color);
    fail_after = 4;
    clock_ns += 20000000;
    graphics_gpu_service();
    fail_after = -1;
    assert(state.overlay_pending && !state.pending);
    permission_displayed = true;
    const auto before = device.presents;
    service_display();
    assert(device.presents == before + 1 && !state.overlay_output_valid);
    check_pixel(device, 45, 35, retry_patch);
    check_pixel(device, 43, 35, background);
    permission_displayed = false;
    service_display();
    check_pixel(device, 45, 35, overlay_color);

    // Denying an optional merge must not discard an otherwise ready GPU
    // scene. Once storage is available, the panel can return on its own.
    render(scene_damage, accent);
    const auto presents_before_failure = device.presents;
    fail_after = 0;
    const auto fallback = graphics_gpu_present_composed(scene, &scene_damage);
    fail_after = -1;
    assert(fallback == G2D_OK && device.presents == presents_before_failure + 1);
    assert(!state.overlay_output_valid && state.composed_surface == scene);
    check_pixel(device, 4, 4, accent);
    check_pixel(device, 45, 35, retry_patch);
    service_display();
    assert(device.presents == presents_before_failure + 2);
    check_pixel(device, 45, 35, overlay_color);
    assert(device.downloads == 0);
    graphics_gpu_invalidate_composed_scene();
    g2d_surface_release(scene);
    g2d_surface_release(state.overlay_surface);
    g2d_surface_release(state.overlay_output);
    g2d_surface_release(state.surface);
    device.remove();
    assert(live_allocations == 0);
    std::printf("PASS resident overlay vendor=%04x format=%u: one scanout, exact damage, retries, no readback\n",
                unsigned(vendor), format);
}
} // namespace

int main(int argc, char **argv)
{
    if (argc > 1 && std::strcmp(argv[1], "virgl-overlay") == 0)
    {
        resident_overlay(0x1af4, G2D_RGBA8888);
        return 0;
    }
    if (argc > 1 && std::strcmp(argv[1], "vmware-overlay") == 0)
    {
        resident_overlay(0x15ad, G2D_BGRA8888);
        return 0;
    }
    if (argc > 1 && std::strcmp(argv[1], "intel-overlay") == 0)
    {
        resident_overlay(0x8086, G2D_BGRA8888);
        return 0;
    }
    if (argc > 1 && (std::strcmp(argv[1], "cursor") == 0 || std::strcmp(argv[1], "timing") == 0))
    {
        const bool cursor = std::strcmp(argv[1], "cursor") == 0;
        direct_frame_completion(false, cursor);
        direct_frame_completion(true, cursor);
        return 0;
    }
    overlay_after_gpu_only_frame(false);
    overlay_after_gpu_only_frame(true);
    std::puts("PASS GPU-only composed scene survives overlay-only display updates without readback");
}
