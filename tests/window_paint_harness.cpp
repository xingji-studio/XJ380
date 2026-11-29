#include <atomic>
#include <thread>
#include <vector>
#include <xtext.h>
#include <graphics/accel2d_image.h>
#include <graphics/gpu_platform.h>
#define main queue_regression_main
#define g2d_platform_sleep queue_test_platform_sleep
#include "accel2d_queue_harness.cpp"
#undef g2d_platform_sleep
#undef main
static bool pump_paint_worker;

// Hold the executor with an accepted external job while the paint task queues
// its frame. Release after the producer first waits for the frame fence.
struct PaintAdmissionCompetitor
{
    std::atomic<bool> entered{false}, released{false}, finished{false}, retired{false};
    G2DFence *fence{};
    std::thread thread;

    static G2DStatus hold(void *context)
    {
        auto &self = *static_cast<PaintAdmissionCompetitor *>(context);
        self.entered.store(true);
        while (!self.released.load()) std::this_thread::yield();
        return G2D_OK;
    }

    static void retire(void *context)
    {
        auto &self = *static_cast<PaintAdmissionCompetitor *>(context);
        assert(self.finished.load());
        self.retired.store(true);
    }

    PaintAdmissionCompetitor()
    {
        assert(g2d_submit_external(hold, this, retire, &fence) == G2D_OK);
        thread = std::thread([this] {
            assert(g2d_service_step(nullptr) == G2D_PENDING);
            finished.store(true);
        });
        while (!entered.load()) std::this_thread::yield();
    }

    void unblock()
    {
        released.store(true);
        while (!finished.load()) std::this_thread::yield();
    }

    ~PaintAdmissionCompetitor()
    {
        unblock();
        thread.join();
        assert(g2d_fence_poll(fence) == G2D_OK);
        g2d_fence_release(fence);
        assert(retired.load());
    }
};

static PaintAdmissionCompetitor *release_competitor_on_sleep;

void g2d_platform_sleep(uint64_t duration)
{
    if (release_competitor_on_sleep)
    {
        auto *competitor = release_competitor_on_sleep;
        release_competitor_on_sleep = nullptr;
        competitor->unblock();
    }
    queue_test_platform_sleep(duration);
    if (pump_paint_worker)
    {
        const bool previous = worker_context;
        worker_context = true;
        g2d_service();
        worker_context = previous;
    }
}

uint64_t gpu_now_ns() { return g2d_platform_now(); }
void gpu_sleep_ns(uint64_t duration) { g2d_platform_sleep(duration); }

#include <syscall/xapi_user.h>

// Observe actual production snapshot copies. Counting source-byte overlap also
// catches a single whole-window memcpy that hides inside a retained BeginPaint.
static const uint8_t *snapshot_source;
static size_t snapshot_stride, snapshot_left, snapshot_top, snapshot_width, snapshot_height;
static size_t snapshot_client_bytes, snapshot_total_bytes;

static void *paint_snapshot_copy(void *out, const void *in, size_t bytes)
{
    if (snapshot_source)
    {
        const uintptr_t first = reinterpret_cast<uintptr_t>(in);
        const uintptr_t last = first + bytes;
        const uintptr_t start = reinterpret_cast<uintptr_t>(snapshot_source);
        for (size_t y = 0; y < snapshot_height; ++y)
        {
            const uintptr_t left = start + (snapshot_top + y) * snapshot_stride + snapshot_left * 4;
            const uintptr_t right = left + snapshot_width * 4;
            const uintptr_t begin = first > left ? first : left;
            const uintptr_t end = last < right ? last : right;
            if (begin < end) snapshot_client_bytes += end - begin;
        }
        snapshot_total_bytes += bytes;
    }
    return std::memcpy(out, in, bytes);
}

#define memcpy paint_snapshot_copy
#include "../graphics/window/paint.cpp"
#undef memcpy
#undef malloc
#undef calloc
#undef free

thread_local unsigned spin_depth;
static Process process{0}, other_process{0};
static Task main_task{&process, 0};
static thread_local Task *current_task = &main_task;
static std::mutex sheet_mutex;
static std::recursive_mutex lifetime_mutex;
static std::atomic<unsigned> allocations{0}, outstanding{0}, allocation_barrier{0};
static bool fail_allocation;
static std::atomic<bool> synchronize_allocations{false};
static unsigned refreshes, mutations;
uintptr_t rejected_user_begin, rejected_user_end;
static XWM_INFO manager{};
XWM_INFO *xwmii = &manager;
static SHEET_INFO screen;
SHEET_INFO *sht_img = &screen;

int write_serial_fmt(const char *, ...) { assert(!spin_depth); return 0; }

tcb_t get_current_task() { return current_task; }
void *test_allocate(size_t bytes)
{
    assert(!spin_depth);
    if (fail_allocation) return nullptr;
    void *result = std::malloc(bytes);
    if (result) { ++allocations; ++outstanding; }
    return result;
}
void *test_callocate(size_t count, size_t bytes)
{
    void *result = test_allocate(count * bytes);
    if (result) std::memset(result, 0, count * bytes);
    if (synchronize_allocations)
    {
        ++allocation_barrier;
        while (allocation_barrier.load() < 2) std::this_thread::yield();
    }
    return result;
}
void test_free(void *ptr)
{
    assert(!spin_depth);
    if (ptr) --outstanding;
    std::free(ptr);
}
void window_lifetime_lock() { assert(!spin_depth); lifetime_mutex.lock(); }
void window_lifetime_unlock() { lifetime_mutex.unlock(); }
void lock_sheet_manager() { assert(!spin_depth); sheet_mutex.lock(); ++spin_depth; }
void unlock_sheet_manager() { assert(spin_depth == 1); --spin_depth; sheet_mutex.unlock(); }
void sheet_manager_note_mutation() { assert(spin_depth); ++mutations; }
void refresh_part_sheet(SHEET_INFO *sht, int x1, int y1, int x2, int y2)
{
    assert(!spin_depth && sht == sht_img && x1 < x2 && y1 < y2);
    ++refreshes;
}

#define calloc test_callocate
#define free test_free
#include <retained_image_production.inc>
#undef free
#undef calloc
#define malloc test_allocate
#define free test_free
#include <window_gpu_paint.inc>
#undef free
#undef malloc

// Exercise the production text compositor and legacy adapter on a private sheet.
static int getBX(SHEET_INFO *, SHEET *sheet) { return sheet->bx; }
static int getBY(SHEET_INFO *, SHEET *sheet) { return sheet->by; }
static bool ttf_text_draw(SHEET *, const XTextRequest *, const char *, XTextMetrics *);
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define MAX(a, b) ((a) > (b) ? (a) : (b))
#define malloc test_allocate
#define free test_free
#include <paint_text.inc>
#undef malloc
#undef free

static bool ttf_text_draw(SHEET *target, const XTextRequest *request, const char *text, XTextMetrics *metrics)
{
    assert(!spin_depth && std::strcmp(text, "A") == 0 && request->style.size == 10);
    assert(request->style.anchor == XTEXT_ANCHOR_LINE_TOP && request->flags == XTEXT_INK_LEFT);
    unsigned char bitmap[4] = {255, 255, 255, 255};
    SHEET_BUFFER color = {(uint8_t)(request->color >> 16), (uint8_t)(request->color >> 8),
                          (uint8_t)request->color, (uint8_t)(request->color >> 24)};
    put_bitmap(&screen, target, bitmap, request->x, request->y, 2, 2, 2, color);
    *metrics = {};
    metrics->advance_x = 2;
    metrics->ink_right = metrics->ink_bottom = 2;
    return true;
}

static constexpr uint64_t window_id = 0xffff800001234000ULL;
static constexpr unsigned width = 64, height = 48, sw = width + 24, sh = height + 47;
static SHEET source{};
static WINDOWLS window{};
static int64_t begin(uint64_t id = window_id, unsigned w = width, unsigned h = height)
{
    return window_paint_control(XPAINT_BEGIN, id, w, h);
}
static int64_t finish(uint64_t token, bool commit = true)
{
    // These existing cases inspect CPU pixels and exercise checkpoint/replay
    // failures. Make that CPU boundary explicit before EndPaint. Separate
    // resident cases below commit directly and never request private pixels.
    if (commit) window_paint_resolve(token);
    return window_paint_control(commit ? XPAINT_COMMIT : XPAINT_CANCEL, window_id, token, 0);
}

static void free_window_pixels()
{
    lock_sheet_manager();
    GfxRetainedImage *image = window_gpu_detach_locked(&source);
    unlock_sheet_manager();
    gfx_retained_image_release(image);
    test_free(source.buffer);
}
static void fill(uint64_t token, unsigned char value)
{
    WindowPaintCall call(XAPI_DRAW_RECT_FILL, token);
    assert(call.valid);
    WINDOW_HANDLE *handle = window_paint_resolve(token);
    assert(handle && handle->is_paint_surface);
    std::memset(handle->WindowNodePtr->w_sheet->buffer, value, sw * sh * sizeof(SHEET_BUFFER));
    // Deliberately include the frame: commit must clip to the client area.
    window_paint_refresh(handle, 0, 0, sw, sh);
}
static void assert_pixels(unsigned char client, unsigned char border)
{
    lock_sheet_manager();
    auto *pixels = (SHEET_BUFFER *)source.buffer;
    for (unsigned y = 0; y < sh; ++y)
        for (unsigned x = 0; x < sw; ++x)
            assert(pixels[y * sw + x].r ==
                   ((x >= 12 && x < 12 + width && y >= 27 && y < 27 + height) ? client : border));
    unlock_sheet_manager();
}
static void reset_window()
{
    source = {};
    source.width = sw; source.height = sh; source.buffer_generation = 1;
    source.buffer = test_allocate(sw * sh * sizeof(SHEET_BUFFER));
    screen.start = &source;
    std::memset(source.buffer, 3, sw * sh * sizeof(SHEET_BUFFER));
    window = {};
    window.width = width; window.height = height; window.type = XWIN_NORMAL;
    window.w_sheet = &source; window.w_task = &main_task; window.ime_user_handle = window_id;
    manager.start = &window;
}

static WINDOW_HANDLE *xapi_get_window_handle(uint64_t token) { return window_paint_resolve(token); }
static SHEET *xapi_get_window_sheet(WINDOW_HANDLE *handle) { return handle->WindowNodePtr->w_sheet; }
static void draw_rect(SHEET_INFO *, SHEET *sheet, int x1, int y1, int x2, int y2, const SHEET_BUFFER &color)
{
    assert(!spin_depth);
    G2DSurfaceView target{};
    assert(g2d_view_init_packed(&target, sheet->buffer, sheet->width, sheet->height, G2D_RGBA8888,
                                G2D_ACCESS_WRITE) == G2D_OK);
    const G2DRect area{x1, y1, uint32_t(x2 - x1 + 1), uint32_t(y2 - y1 + 1)};
    assert(g2d_fill_rect(&target, &area, {color.r, color.g, color.b, color.a}) == G2D_OK);
}
static bool can_access_sheet_buffer(SHEET *sheet)
{
    assert(!spin_depth);
    return sheet && sheet->buffer;
}
#include <paint_legacy_line.inc>
#include <paint_fill.inc>

static void *get_sheet_buffer(SHEET_INFO *, SHEET *sheet) { return sheet->buffer; }
static bool xapi_checked_mul_size(size_t a, size_t b, size_t *result)
{
    if (b && a > SIZE_MAX / b) return false;
    *result = a * b;
    return true;
}
#define malloc test_allocate
#define free test_free
#include <paint_image.inc>
#undef malloc
#undef free

static int getXsize(SHEET_INFO *, SHEET *sheet) { return sheet->width; }
static int getYsize(SHEET_INFO *, SHEET *sheet) { return sheet->height; }
static void flush_task_dock() { assert(false); }
static void redraw_text_input_box_components(SHEET *) { assert(false); }
#include <paint_refresh.inc>

static void gpu_fills(uint64_t token, unsigned count, uint32_t color)
{
    for (unsigned i = 0; i < count; ++i)
    {
        WindowPaintCall call(XAPI_DRAW_RECT_FILL, token);
        assert(call.valid);
        // Reversed and overflowing coordinates still use the production
        // clipping and inclusive XAPI endpoints before reaching the recorder.
        assert(do_xapi_DrawRect_fill(token, width + 5, height + 7, 0, 0, color));
    }
}

static WindowGpuLayer retained_layer()
{
    WindowGpuLayer layer{};
    lock_sheet_manager();
    assert(window_gpu_snapshot_locked(&source, &layer));
    unlock_sheet_manager();
    return layer;
}

static int64_t finish_device(uint64_t token)
{
    return window_paint_control(XPAINT_COMMIT, window_id, token, 0);
}

static void test_retained_snapshot_boundaries()
{
    worker_context = false;
    pump_paint_worker = true;
    for (bool framed : {true, false})
    {
        reset_window();
        if (!framed)
        {
            window.width = sw;
            window.height = sh;
            window.type = XWIN_DOCK;
        }
        const unsigned left = framed ? 12 : 0, top = framed ? 27 : 0;
        const unsigned client_width = window.width, client_height = window.height;
        const size_t client_bytes = size_t(client_width) * client_height * 4;
        const size_t frame_bytes = size_t(sw) * sh * 4 - client_bytes;
        FakeDevice device;
        device.install_native();
        const G2DDisplayOps display{G2D_DISPLAY_ABI_VERSION, sizeof(G2DDisplayOps), FakeDevice::present, nullptr};
        assert(g2d_register_display(&device, &display) == G2D_OK);
        for (unsigned frame = 0; frame < 3; ++frame)
        {
            snapshot_source = static_cast<const uint8_t *>(source.buffer);
            snapshot_stride = sw * 4;
            snapshot_left = left; snapshot_top = top;
            snapshot_width = client_width; snapshot_height = client_height;
            snapshot_client_bytes = snapshot_total_bytes = 0;
            const int64_t token = begin(window_id, client_width, client_height);
            snapshot_source = nullptr;
            assert(token > 0);
            assert(snapshot_client_bytes == (frame ? 0 : client_bytes));
            assert(snapshot_total_bytes == (frame ? frame_bytes : size_t(sw) * sh * 4));
            for (unsigned repeat = 0; repeat < 8; ++repeat)
                assert(do_xapi_DrawRect_fill(token, 0, 0, client_width - 1, client_height - 1, 0x27456381 + frame));
            device.fail_download = true;
            assert(!finish_device(token));
            device.fail_download = false;
        }

        // A CPU consumer must replace every stale private client byte from the
        // authoritative seed before exposing the target, while preserving its
        // separately snapshotted frame. New queued drawing still comes last.
        const int64_t token = begin(window_id, client_width, client_height);
        WINDOW_HANDLE *drawing = window_paint_resolve_deferred(token);
        assert(drawing);
        auto *private_pixels = static_cast<SHEET_BUFFER *>(drawing->WindowNodePtr->w_sheet->buffer);
        for (unsigned y = 0; y < client_height; ++y)
            std::memset(private_pixels + (top + y) * sw + left, 0xee, client_width * 4);
        assert(do_xapi_DrawRect_fill(token, 1, 1, 2, 2, 0xaabbccdd));
        assert(window_paint_resolve(token));
        for (unsigned y = 0; y < sh; ++y)
            for (unsigned x = 0; x < sw; ++x)
            {
                const bool client = x >= left && x < left + client_width && y >= top && y < top + client_height;
                const bool changed = client && x >= left + 1 && x <= left + 2 && y >= top + 1 && y <= top + 2;
                const auto &pixel = private_pixels[y * sw + x];
                const SHEET_BUFFER expected = changed ? SHEET_BUFFER{0xaa, 0xbb, 0xcc, 0xdd}
                                                     : client ? SHEET_BUFFER{0x27, 0x45, 0x63, 0x83}
                                                              : SHEET_BUFFER{3, 3, 3, 3};
                assert(std::memcmp(&pixel, &expected, sizeof(expected)) == 0);
            }
        assert(device.downloads == 1);
        assert(!finish(token, false));
        window_paint_process_exit(&process);
        free_window_pixels();
        device.remove();
        assert(!outstanding && !live_allocations && !capture_bytes && !capture_count);
    }
    pump_paint_worker = false;
    worker_context = true;
    puts("PASS retained BeginPaint: zero CPU client snapshot bytes, exact frame copies and CPU barriers");
}

static void test_resident_transactions()
{
    // Readback is a task-side external request. Model the executor running
    // when this task sleeps; never impersonate that worker at the API entry.
    worker_context = false;
    pump_paint_worker = true;
    reset_window();
    FakeDevice device;
    device.install_native();
    const G2DDisplayOps display{G2D_DISPLAY_ABI_VERSION, sizeof(G2DDisplayOps), FakeDevice::present, nullptr};
    assert(g2d_register_display(&device, &display) == G2D_OK);
    device.fail_download = true;
    WindowGpuLayer frames[4]{};
    G2DQueueStats before{}, after{};
    assert(g2d_queue_stats(&before) == G2D_OK);
    for (unsigned frame = 0; frame < 4; ++frame)
    {
        const int64_t token = begin();
        const unsigned uploads = device.uploads;
        gpu_fills(token, 8, 0x11223340 + frame);
        const unsigned submits = device.native_submits;
        // Execute both real XAPI refresh entries. They publish metadata only;
        // flushing here would turn EndPaint into a CPU checkpoint silently.
        assert(do_xapi_RefreshWindow(token));
        assert(do_xapi_RefreshPartWindow(token, 12, 27, 12 + width, 27 + height));
        assert(device.native_submits == submits && device.uploads == uploads && !device.downloads);
        if (frame == 0 || frame == 2)
        {
            PaintAdmissionCompetitor competitor;
            release_competitor_on_sleep = &competitor;
            assert(finish_device(token) == 0);
            assert(!release_competitor_on_sleep);
        }
        else assert(finish_device(token) == 0);
        frames[frame] = retained_layer();
        assert(frames[frame].preserve_alpha && frames[frame].source.x == 12 && frames[frame].source.y == 27);
        assert(!device.downloads && device.uploads == uploads + (frame ? 0 : 1));
        // A published frame remains immutable even while later transactions
        // are prepared and committed. Present both old and current surfaces.
        for (unsigned old = 0; old <= frame; ++old)
        {
            assert(g2d_present_surface(gfx_retained_image_surface(frames[old].image)) == G2D_OK);
            const auto *pixels = reinterpret_cast<const SHEET_BUFFER *>(device.scanout.data());
            assert(pixels[27 * sw + 12].r == 0x11 && pixels[27 * sw + 12].a == 0x40 + old);
            assert(pixels[0].r == 3 && pixels[0].a == 3);
        }
        assert_pixels(3, 3); // The live CPU seed deliberately stays stale.
    }
    assert(g2d_queue_stats(&after) == G2D_OK && after.cpu_commands == before.cpu_commands);
    assert(after.device_commands - before.device_commands == 8 * 4 + 3);
    for (auto &frame : frames) window_gpu_release_layer(&frame);

    // A full FIFO cannot make EndPaint wait forever. No commands have been
    // accepted at this deadline, so the same recording remains retryable.
    {
        const int64_t token = begin();
        gpu_fills(token, 8, 0xaabbccdd);
        PaintState *state = acquire_surface(token);
        assert(state);
        G2DSurface *completed = nullptr;
        const unsigned uploads = device.uploads;
        unsigned completed_noops = 0;
        {
            PaintAdmissionCompetitor competitor;
            for (unsigned i = 1; i < G2D_MAX_QUEUED_BATCHES; ++i)
            {
                G2DFence *queued = nullptr;
                assert(g2d_submit_external([](void *) { return G2D_OK; }, &completed_noops,
                                           [](void *p) { ++*static_cast<unsigned *>(p); }, &queued) == G2D_OK);
                g2d_fence_release(queued);
            }
            const uint64_t started = gpu_now_ns();
            assert(paint_batch_complete_device(state->fill_batch, paint_view(state), &completed) == G2D_BUSY);
            assert(!completed && gpu_now_ns() - started == G2D_DEVICE_TIMEOUT_NS);
            assert(!device.downloads && device.uploads == uploads);
        }
        worker_context = true;
        for (unsigned i = 1; i < G2D_MAX_QUEUED_BATCHES; ++i) assert(g2d_service() == G2D_PENDING);
        worker_context = false;
        assert(completed_noops == G2D_MAX_QUEUED_BATCHES - 1);
        assert(paint_batch_complete_device(state->fill_batch, paint_view(state), &completed) == G2D_OK);
        assert(completed && !device.downloads && device.uploads == uploads);
        assert(g2d_present_surface(completed) == G2D_OK);
        const auto *pixels = reinterpret_cast<const SHEET_BUFFER *>(device.scanout.data());
        assert(pixels[27 * sw + 12].r == 0xaa && pixels[27 * sw + 12].a == 0xdd);
        g2d_surface_release(completed);
        release_state(state);
        assert(!finish(token, false));
    }

    // Cancellation needs no seed readback or device work.
    int64_t token = begin();
    gpu_fills(token, 8, 0xaabbccdd);
    const unsigned submits = device.native_submits;
    assert(!finish(token, false) && device.native_submits == submits && !device.downloads);

    // Allocation failure after completion cannot expose stale CPU pixels or
    // replace the old image. The completed, unpublished frame is retired.
    WindowGpuLayer old = retained_layer();
    token = begin();
    gpu_fills(token, 8, 0xaabbccdd);
    fail_allocation = true;
    assert(finish_device(token) == -ENOMEM);
    fail_allocation = false;
    WindowGpuLayer current = retained_layer();
    assert(current.image == old.image && !device.downloads);
    window_gpu_release_layer(&current);
    window_gpu_release_layer(&old);

    // Explicit CPU recovery preserves the published RGBA pixels, including
    // alpha. Faulted-device recovery is tested with a separate driver below.
    device.fail_download = false;
    assert(!window_gpu_materialize(&window));
    auto *pixels = static_cast<SHEET_BUFFER *>(source.buffer);
    assert(pixels[27 * sw + 12].r == 0x11 && pixels[27 * sw + 12].a == 0x43);

    token = begin();
    gpu_fills(token, 8, 0x77889951);
    assert(!finish_device(token));
    // Partial explicit damage must preserve the previous image outside the
    // selected rectangle, even if this private transaction drew everywhere.
    old                          = retained_layer();
    const unsigned patch_uploads = device.uploads, patch_downloads = device.downloads;
    device.fail_download = true;
    token = begin();
    gpu_fills(token, 8, 0xccddee91);
    WINDOW_HANDLE *drawing = window_paint_resolve_deferred(token);
    window_paint_refresh(drawing, 13, 28, 15, 30);
    assert(!finish_device(token));
    current = retained_layer();
    assert(current.image != old.image && device.uploads == patch_uploads && device.downloads == patch_downloads);
    assert(g2d_present_surface(gfx_retained_image_surface(current.image)) == G2D_OK);
    const auto *patched = reinterpret_cast<const SHEET_BUFFER *>(device.scanout.data());
    for (unsigned y = 0; y < height; ++y)
        for (unsigned x = 0; x < width; ++x)
        {
            const auto &pixel  = patched[(27 + y) * sw + 12 + x];
            const bool  inside = x >= 1 && x < 3 && y >= 1 && y < 3;
            assert(pixel.r == (inside ? 0xcc : 0x77) && pixel.a == (inside ? 0x91 : 0x51));
        }
    assert(g2d_present_surface(gfx_retained_image_surface(old.image)) == G2D_OK);
    patched = reinterpret_cast<const SHEET_BUFFER *>(device.scanout.data());
    assert(patched[28 * sw + 13].r == 0x77 && patched[28 * sw + 13].a == 0x51);
    window_gpu_release_layer(&current);
    window_gpu_release_layer(&old);

    // An ordinary RefreshWindow selects a tiny modified region. A seed already
    // lives on the device, so the first-frame upload threshold cannot justify
    // downloading it or discarding the resident layer.
    token = begin();
    assert(do_xapi_DrawRect_fill(token, 4, 4, 5, 5, 0x12345678));
    assert(do_xapi_RefreshWindow(token));
    assert(!finish_device(token));
    current = retained_layer();
    assert(device.uploads == patch_uploads && device.downloads == patch_downloads);
    assert(g2d_present_surface(gfx_retained_image_surface(current.image)) == G2D_OK);
    patched = reinterpret_cast<const SHEET_BUFFER *>(device.scanout.data());
    assert(patched[31 * sw + 16].r == 0x12 && patched[31 * sw + 16].a == 0x78);
    assert(patched[31 * sw + 15].r == 0x77 && patched[33 * sw + 16].a == 0x51);
    window_gpu_release_layer(&current);

    // Compare full immutable device images, not only the declared patch. The
    // private fill changes every client pixel; the bitmap crosses both top and
    // left publication edges. Its copied source has a nonzero origin and row
    // padding. All copy modes and four alpha rules must retain exact results.
    for (unsigned format = 0; format < 2; ++format)
        for (unsigned operation = 0; operation < 7; ++operation)
        {
            old = retained_layer();
            assert(g2d_present_surface(gfx_retained_image_surface(old.image)) == G2D_OK);
            const auto     previous = device.scanout;
            auto           expected = previous, private_pixels = previous;
            G2DSurfaceView reference{}, bitmap{};
            assert(g2d_view_init_packed(&reference, private_pixels.data(), sw, sh, G2D_RGBA8888,
                                        G2D_ACCESS_READ_WRITE) == G2D_OK);
            std::vector<uint8_t> data(80 * 12, 0xc5);
            for (unsigned y = 0; y < 12; ++y)
                for (unsigned x = 0; x < 16; ++x)
                {
                    auto *p           = data.data() + y * 80 + x * 4;
                    p[format ? 2 : 0] = uint8_t(17 + x * 7);
                    p[1]              = uint8_t(29 + y * 13);
                    p[format ? 0 : 2] = uint8_t(113 + x + y);
                    p[3]              = uint8_t((x + y) % 4 ? 255 - x * 13 : 0);
                }
            const G2DSurfaceDesc desc{16, 12, 80, format ? G2D_BGRA8888 : G2D_RGBA8888, G2D_ALPHA_STRAIGHT};
            assert(g2d_surface_wrap(&bitmap, &desc, data.data(), data.size(), G2D_ACCESS_READ) == G2D_OK);
            const uint32_t type = operation < 3 ? G2D_OP_BLIT : G2D_OP_COMPOSITE;
            const uint32_t mode = operation < 3 ? operation : operation - 3;
            const G2DRect  client{12, 27, width, height}, area{2, 1, 10, 8}, damage{16, 31, 7, 5};
            const G2DColor color{0x41, 0x62, 0x83, 0x94};
            assert(g2d_fill_rect(&reference, &client, color) == G2D_OK);
            G2DOperation cpu{type, mode, &reference, &bitmap, area, 14, 29, {}, 0};
            assert(g2d_execute(&cpu) == G2D_OK);
            for (unsigned row = 0; row < damage.height; ++row)
            {
                const size_t offset = ((damage.y + row) * sw + damage.x) * 4;
                memcpy(expected.data() + offset, private_pixels.data() + offset, damage.width * 4);
            }
            token = begin();
            gpu_fills(token, 1, 0x41628394);
            drawing = window_paint_resolve_deferred(token);
            assert(window_paint_image(drawing->WindowNodePtr->w_sheet, 14, 29, bitmap, area, type, mode));
            memset(data.data(), 0, data.size()); // Deferred work owns its source.
            assert(window_paint_refresh(drawing, 16, 31, 23, 36));
            const unsigned uploads = device.uploads, downloads = device.downloads;
            assert(!finish_device(token));
            current = retained_layer();
            assert(device.uploads == uploads + 1 && device.downloads == downloads);
            assert(g2d_present_surface(gfx_retained_image_surface(current.image)) == G2D_OK);
            assert(device.scanout == expected);
            assert(g2d_present_surface(gfx_retained_image_surface(old.image)) == G2D_OK);
            assert(device.scanout == previous);
            window_gpu_release_layer(&current);
            window_gpu_release_layer(&old);
        }

    // A nonempty explicit publication can exclude every private write. Only
    // the old immutable seed is copied; the excluded fill must not leak out.
    old = retained_layer();
    assert(g2d_present_surface(gfx_retained_image_surface(old.image)) == G2D_OK);
    const auto unchanged = device.scanout;
    token                = begin();
    assert(do_xapi_DrawRect_fill(token, 30, 20, 31, 21, 0xaabbccdd));
    drawing = window_paint_resolve_deferred(token);
    assert(window_paint_refresh(drawing, 13, 28, 15, 30));
    assert(!finish_device(token));
    current = retained_layer();
    assert(g2d_present_surface(gfx_retained_image_surface(current.image)) == G2D_OK);
    assert(device.scanout == unchanged && device.downloads == patch_downloads);
    window_gpu_release_layer(&current);
    window_gpu_release_layer(&old);
    device.fail_download = false;

    // Device loss after a seed became GPU-authoritative must never replay
    // from the stale sheet checkpoint. The old image stays owned until close.
    token = begin();
    gpu_fills(token, 8, 0x33557799);
    assert(!finish_device(token));
    old = retained_layer();
    token = begin();
    gpu_fills(token, 8, 0xabcdef01);
    device.fail_poll = device.mutate_early = true;
    assert(finish_device(token) == -EIO && !device.active && device.quiesces);
    current = retained_layer();
    assert(current.image == old.image);
    window_gpu_release_layer(&current);
    window_gpu_release_layer(&old);
    window_paint_process_exit(&process);
    free_window_pixels();
    device.remove();
    assert(!outstanding && !live_allocations && !capture_bytes && !capture_count);

    reset_window();
    FakeDevice readback_device;
    readback_device.install_native();
    token = begin();
    gpu_fills(token, 8, 0x11223343);
    assert(!finish_device(token));
    old = retained_layer();
    token = begin();
    readback_device.fail_download = true;
    assert(!window_paint_resolve(token));
    assert(finish_device(token) == -EIO);
    current = retained_layer();
    assert(current.image == old.image && readback_device.downloads);
    assert(window_gpu_materialize(&window) == -EIO);
    assert_pixels(3, 3);
    // The failed transfer never committed staging bytes. A later successful
    // explicit read can still recover this unchanged device-owned image.
    readback_device.fail_download = false;
    assert(!window_gpu_materialize(&window));
    assert(static_cast<SHEET_BUFFER *>(source.buffer)[27 * sw + 12].a == 0x43);
    window_gpu_release_layer(&current);
    window_gpu_release_layer(&old);
    window_paint_process_exit(&process);
    free_window_pixels();
    readback_device.remove();
    assert(!outstanding && !live_allocations && !capture_bytes && !capture_count);
    pump_paint_worker = false;
    worker_context = true;
    puts("PASS resident native paint: immutable frames, zero warm uploads/downloads, busy admission retry/deadline, "
         "alpha, partial damage, OOM, cancel and lost-seed rejection");
}

static void test_resident_strokes()
{
    worker_context = false;
    pump_paint_worker = true;
    reset_window();
    FakeDevice device;
    device.install_native();
    const G2DDisplayOps display{G2D_DISPLAY_ABI_VERSION, sizeof(G2DDisplayOps), FakeDevice::present, nullptr};
    assert(g2d_register_display(&device, &display) == G2D_OK);
    device.fail_download = true;
    uint64_t token = begin();
    gpu_fills(token, 8, 0x112233ff);
    assert(!finish_device(token));
    const unsigned uploads = device.uploads, submits = device.native_submits;
    G2DQueueStats before{}, after{};
    assert(g2d_queue_stats(&before) == G2D_OK);
    token = begin();
    {
        WindowPaintCall call(XAPI_DRAW_RECT, token);
        assert(call.valid);
        assert(do_xapi_DrawRect_fill(token, 2, 2, 51, 37, 0x729347ff));
        assert(do_xapi_DrawRect(token, width + 7, 20, 4, 2, 0x9246397f)); // Reversed and clipped.
        assert(do_xapi_DrawLine(token, 51, 10, 6, 10, 0x85a71200));
        assert(do_xapi_DrawLine(token, 30, 36, 30, 3, 0x116e91b1));
        assert(do_xapi_DrawRect(token, 18, 23, 18, 23, 0xd13e95ff)); // One pixel.
        assert(do_xapi_DrawRect(token, 17, 26, 24, 27, 0xe08f5f40)); // No interior rows.
        assert(!do_xapi_DrawRect(token, width, 1, width + 3, 3, 0xbead4fff));
    }
    assert(device.native_submits == submits && !device.downloads);

    // EndPaint clips the recorded strips against the patch, without changing
    // the unpublished pixels directly outside the requested damage.
    assert(do_xapi_RefreshPartWindow(token, 12 + 5, 27 + 1, 12 + 55, 27 + 40));
    assert(!finish_device(token));
    assert(device.native_submits == submits + 1 && device.uploads == uploads && !device.downloads);
    assert(g2d_queue_stats(&after) == G2D_OK && after.cpu_commands == before.cpu_commands);
    assert(after.device_commands - before.device_commands == 9); // Seed, eight visible fills.

    WindowGpuLayer frame = retained_layer();
    assert(g2d_present_surface(gfx_retained_image_surface(frame.image)) == G2D_OK);
    std::vector<SHEET_BUFFER> expected(sw * sh, {3, 3, 3, 3});
    SHEET oracle = source;
    oracle.buffer = expected.data();
    const SHEET_BUFFER base{0x11, 0x22, 0x33, 0xff};
    draw_rect(sht_img, &oracle, 12, 27, 12 + width - 1, 27 + height - 1, base);
    draw_rect(sht_img, &oracle, 12 + 2, 27 + 2, 12 + 51, 27 + 37, {0x72, 0x93, 0x47, 0xff});
    const SHEET_BUFFER border{0x92, 0x46, 0x39, 0x7f};
    draw_line(sht_img, &oracle, 12 + 4, 27 + 2, 12 + width - 1, 27 + 2, border);
    draw_line(sht_img, &oracle, 12 + 4, 27 + 20, 12 + width - 1, 27 + 20, border);
    draw_line(sht_img, &oracle, 12 + 4, 27 + 2, 12 + 4, 27 + 20, border);
    draw_line(sht_img, &oracle, 12 + width - 1, 27 + 2, 12 + width - 1, 27 + 20, border);
    draw_line(sht_img, &oracle, 12 + 51, 27 + 10, 12 + 6, 27 + 10, {0x85, 0xa7, 0x12, 0});
    draw_line(sht_img, &oracle, 12 + 30, 27 + 36, 12 + 30, 27 + 3, {0x11, 0x6e, 0x91, 0xb1});
    draw_line(sht_img, &oracle, 12 + 18, 27 + 23, 12 + 18, 27 + 23, {0xd1, 0x3e, 0x95, 0xff});
    draw_line(sht_img, &oracle, 12 + 17, 27 + 26, 12 + 24, 27 + 26, {0xe0, 0x8f, 0x5f, 0x40});
    draw_line(sht_img, &oracle, 12 + 17, 27 + 27, 12 + 24, 27 + 27, {0xe0, 0x8f, 0x5f, 0x40});
    for (unsigned y = 0; y < height; ++y)
        for (unsigned x = 0; x < width; ++x)
            if (x < 5 || x >= 55 || y < 1 || y >= 40) expected[(y + 27) * sw + x + 12] = base;
    assert(!std::memcmp(expected.data(), device.scanout.data(), expected.size() * 4));

    // A group that does not fit needs a barrier before any edge can be
    // recorded. A failed seed readback must leave the published frame intact.
    token = begin();
    gpu_fills(token, G2D_MAX_COMMANDS - 3, 0x334455ff);
    assert(!do_xapi_DrawRect(token, 3, 4, 14, 15, 0xff2f3fff));
    assert(finish_device(token) == -EIO && device.downloads);
    WindowGpuLayer current = retained_layer();
    assert(current.image == frame.image);
    window_gpu_release_layer(&current);
    window_gpu_release_layer(&frame);
    device.fail_download = false;

    window_paint_process_exit(&process);
    free_window_pixels();
    device.remove();
    pump_paint_worker = false;
    worker_context = true;
    puts("PASS resident rectangle edges and axial lines with exact clipping, RGBA, order and barrier failure");
}

static void test_retained_resize()
{
    worker_context = false;
    pump_paint_worker = true;
    reset_window();
    FakeDevice device;
    device.install_native();
    const int64_t token = begin();
    gpu_fills(token, 8, 0x33445592);
    assert(!finish_device(token));
    WindowGpuLayer original = retained_layer();

    // The resize transaction installs a new CPU sheet and clips the retained
    // image to the surviving client. Enlarging again must not revive old pixels.
    const auto resize = [](unsigned w, unsigned h) {
        const unsigned pitch = w + 24, rows = h + 47;
        auto *replacement = static_cast<SHEET_BUFFER *>(test_allocate(size_t(pitch) * rows * 4));
        std::memset(replacement, 0x7b, size_t(pitch) * rows * 4);
        window_lifetime_lock();
        lock_sheet_manager();
        void *old = source.buffer;
        source.buffer = replacement;
        source.width = pitch; source.height = rows;
        window.width = w; window.height = h;
        const uint64_t previous = source.buffer_generation++;
        window_gpu_resize_locked(&source, previous, w, h, 12, 27);
        sheet_manager_note_mutation();
        unlock_sheet_manager();
        window_lifetime_unlock();
        test_free(old);
    };
    resize(width / 2, height / 2);
    resize(width + 8, height + 8);
    WindowGpuLayer clipped = retained_layer();
    assert(clipped.image == original.image && clipped.source.width == width / 2 && clipped.source.height == height / 2);
    assert(!device.downloads && original.source.width == width && original.source.height == height);

    assert(!window_gpu_materialize_sheet(&source) && device.downloads == 1);
    auto *pixels = static_cast<SHEET_BUFFER *>(source.buffer);
    for (unsigned y = 0; y < source.height; ++y)
        for (unsigned x = 0; x < source.width; ++x)
        {
            const bool overlap = x >= 12 && x < 12 + width / 2 && y >= 27 && y < 27 + height / 2;
            const SHEET_BUFFER expected = overlap ? SHEET_BUFFER{0x33, 0x44, 0x55, 0x92}
                                                  : SHEET_BUFFER{0x7b, 0x7b, 0x7b, 0x7b};
            assert(std::memcmp(&pixels[size_t(y) * source.width + x], &expected, sizeof(expected)) == 0);
        }
    window_gpu_release_layer(&clipped);
    window_gpu_release_layer(&original);
    window_paint_process_exit(&process);
    free_window_pixels();
    device.remove();
    assert(!outstanding && !live_allocations && !capture_bytes && !capture_count);
    pump_paint_worker = false;
    worker_context = true;
    puts("PASS resident resize: preserved clipped alpha without readback until explicit CPU access");
}

static void test_gpu_transactions()
{
    for (unsigned scenario = 0; scenario < 6; ++scenario)
    {
        reset_window();
        FakeDevice device;
        device.install_native();
        if (scenario == 1) device.reject = true;
        if (scenario == 2) device.fail_download = true;
        if (scenario == 3) device.fail_create = true;
        if (scenario == 4) device.fail_poll = device.mutate_early = true;
        if (scenario == 5) device.hang = device.mutate_early = true;
        G2DQueueStats before{};
        assert(g2d_queue_stats(&before) == G2D_OK);
        int64_t token = begin();
        gpu_fills(token, 8, 0x1f3f7fff);
        assert_pixels(3, 3); // Deferred commands never touch the live sheet.
        assert(finish(token) == 0);
        assert_pixels(31, 3);
        const auto *pixels = static_cast<SHEET_BUFFER *>(source.buffer);
        const auto &pixel = pixels[27 * sw + 12];
        assert(pixel.r == 31 && pixel.g == 63 && pixel.b == 127 && pixel.a == 255);
        G2DQueueStats after{};
        assert(g2d_queue_stats(&after) == G2D_OK && !after.queued_batches);
        if (!scenario)
        {
            assert(device.native_submits == 1 && after.device_commands - before.device_commands == 8);
            assert(after.cpu_commands == before.cpu_commands);
        }
        else
            assert(after.cpu_commands - before.cpu_commands == 8);
        // Surface destruction and driver teardown must occur after quiesce,
        // including a partially executed command and a real queue timeout.
        window_paint_process_exit(&process);
        free_window_pixels();
        assert(outstanding == 0);
        device.remove();
        assert(live_allocations == 0);
    }

    reset_window();
    FakeDevice device;
    device.install_native();
    int64_t token = begin();
    gpu_fills(token, 8, 0x11223380);
    // A CPU consumer materializes prior GPU drawing before it reads/writes
    // pixels. New rectangles must see those CPU changes as their checkpoint.
    WINDOW_HANDLE *drawing = window_paint_resolve(token);
    auto *target = static_cast<SHEET_BUFFER *>(drawing->WindowNodePtr->w_sheet->buffer);
    assert(target[27 * sw + 12].r == 0x11 && target[27 * sw + 12].a == 0x80);
    target[28 * sw + 13] = {177, 188, 199, 77};
    for (unsigned i = 0; i < 8; ++i)
    {
        WindowPaintCall call(XAPI_DRAW_RECT_FILL, token);
        assert(do_xapi_DrawRect_fill(token, 4, 0, width - 1, height - 1, 0x44556600));
    }
    assert(finish(token) == 0 && device.native_submits == 2 && device.live == 1);
    auto *published = static_cast<SHEET_BUFFER *>(source.buffer);
    assert(published[28 * sw + 13].r == 177 && published[28 * sw + 13].a == 77);
    assert(published[27 * sw + 16].r == 0x44 && published[27 * sw + 16].a == 0);
    // Reuse the private managed surface, but cancelling never submits even a
    // full window of queued work and cannot leak fills into the next frame.
    token = begin();
    gpu_fills(token, 8, 0xdeadbeef);
    assert(finish(token, false) == 0 && device.native_submits == 2);
    token = begin();
    gpu_fills(token, G2D_MAX_COMMANDS + 1, 0xabcdef12);
    assert(device.native_submits == 3); // The recorder leaves one slot for a GPU seed copy.
    assert(finish(token) == 0 && device.native_submits == 3); // The two-command tail stays CPU.
    assert_pixels(0xab, 3);
    window_paint_process_exit(&process);
    free_window_pixels();
    device.remove();
    assert(outstanding == 0 && live_allocations == 0);

    // Allocation can fail in surface preparation, queue publication or device
    // staging. Every failure must preserve the same full frame, with no leaked
    // command sources or visible half-clears. Inject across all allocations.
    for (int failure = 0; failure < 24; ++failure)
    {
        reset_window();
        FakeDevice oom_device;
        oom_device.install_native();
        token = begin();
        gpu_fills(token, 8, 0x61718191);
        fail_after = failure;
        assert(finish(token) == 0);
        fail_after = -1;
        assert_pixels(0x61, 3);
        window_paint_process_exit(&process);
        free_window_pixels();
        oom_device.remove();
        assert(outstanding == 0 && live_allocations == 0);
    }

    reset_window();
    FakeDevice retired_device;
    retired_device.install_native();
    retired_device.hang = true;
    token = begin();
    gpu_fills(token, 8, 0xa1b2c3d4);
    std::atomic<bool> finished{false};
    std::thread painter([&] {
        current_task = &main_task;
        worker_context = false;
        assert(finish_device(token) == -EAGAIN);
        finished.store(true, std::memory_order_release);
    });
    while (!retired_device.active && !finished.load(std::memory_order_acquire))
    {
        g2d_service();
        std::this_thread::yield();
    }
    assert(retired_device.active);
    // Retire the registry reference while the caller still owns the private
    // command recorder and its queued surface. Finish must reject publication.
    window_paint_process_exit(&process);
    assert_pixels(3, 3);
    retired_device.hang = false;
    while (!finished.load(std::memory_order_acquire))
    {
        g2d_service();
        std::this_thread::yield();
    }
    painter.join();
    assert_pixels(3, 3);
    free_window_pixels();
    retired_device.remove();
    assert(outstanding == 0 && live_allocations == 0);
    puts("PASS production XAPI GPU paint batches, ordering, cancellation, bounds and device recovery");
}

static void test_gpu_images()
{
    for (unsigned scenario = 0; scenario < 6; ++scenario)
    {
        reset_window();
        FakeDevice device;
        device.install_native();
        if (scenario == 1) device.reject = true;
        if (scenario == 2) device.fail_download = true;
        if (scenario == 3) device.fail_create = true;
        if (scenario == 4) device.fail_poll = device.mutate_early = true;
        if (scenario == 5) device.hang = device.mutate_early = true;
        const int64_t token = begin();
        gpu_fills(token, 8, 0x27486a8b);
        std::vector<SHEET_BUFFER> expected(sw * sh, {3, 3, 3, 3});
        for (unsigned y = 27; y < 27 + height; ++y)
            for (unsigned x = 12; x < 12 + width; ++x) expected[y * sw + x] = {39, 72, 106, 139};
        G2DSurfaceView reference{};
        assert(g2d_view_init_packed(&reference, expected.data(), sw, sh, G2D_RGBA8888,
                                    G2D_ACCESS_READ_WRITE) == G2D_OK);
        SHEET_BUFFER rgba[16 * 8];
        SHEET_BUFFER_WOA rgb[8 * 8];
        const uint8_t alphas[]{0, 1, 10, 11, 64, 128, 254, 255};
        for (unsigned i = 0; i < 16 * 8; ++i) rgba[i] = {uint8_t(i), uint8_t(i * 7), 177, alphas[i % 8]};
        for (unsigned i = 0; i < 8 * 8; ++i) rgb[i] = {17, uint8_t(i * 3), 199};
        {
            WindowPaintCall call(XAPI_WRITEBUFFERA, token);
            do_xapi_WriteBufferA(token, 3, 4, 16, 8, uint64_t(rgba));
        }
        {
            WindowPaintCall call(XAPI_WRITEBUFFER, token);
            do_xapi_WriteBuffer(token, 5, 6, 8, 8, uint64_t(rgb));
        }
        for (unsigned y = 0; y < 8; ++y)
            for (unsigned x = 0; x < 16; ++x) expected[(y + 31) * sw + x + 15] = rgba[y * 16 + x];
        for (unsigned y = 0; y < 8; ++y)
            for (unsigned x = 0; x < 8; ++x)
            {
                const auto pixel = rgb[y * 8 + x];
                expected[(y + 33) * sw + x + 17] = {pixel.r, pixel.g, pixel.b, 255};
            }
        // Decoder-like storage has row padding and BGRA order. Each blend
        // mode must match the synchronous CPU reference, including endpoints.
        std::vector<uint8_t> image((16 * 4 + 12) * 8, 0xb7);
        for (unsigned y = 0; y < 8; ++y)
            for (unsigned x = 0; x < 16; ++x)
            {
                auto *pixel = image.data() + y * (16 * 4 + 12) + x * 4;
                pixel[0] = 199; pixel[1] = uint8_t(y * 21); pixel[2] = uint8_t(x * 13); pixel[3] = alphas[x % 8];
            }
        G2DSurfaceDesc desc{16, 8, 16 * 4 + 12, G2D_BGRA8888, G2D_ALPHA_STRAIGHT};
        G2DSurfaceView pixels{};
        assert(g2d_surface_wrap(&pixels, &desc, image.data(), image.size(), G2D_ACCESS_READ) == G2D_OK);
        {
            WindowPaintCall call(XAPI_DRAW_PNG, token);
            SHEET *target = window_paint_resolve_deferred(token)->WindowNodePtr->w_sheet;
            for (uint32_t mode = 0; mode <= G2D_BLEND_LEGACY_PEEK; ++mode)
            {
                G2DRect rect{-2, -1, 18, 10};
                const int x = 12 + int(mode) * 12, y = 31 + int(mode) * 6;
                if (!window_paint_image(target, x, y, pixels, rect, G2D_OP_COMPOSITE, mode))
                {
                    G2DSurfaceView output{};
                    assert(g2d_view_init_packed(&output, target->buffer, sw, sh, G2D_RGBA8888,
                                                G2D_ACCESS_READ_WRITE) == G2D_OK);
                    assert(g2d_composite(&output, x, y, &pixels, &rect, mode) == G2D_OK);
                }
                assert(g2d_composite(&reference, x, y, &pixels, &rect, mode) == G2D_OK);
            }
        }
        // Accepted commands own immutable snapshots after each syscall.
        std::memset(rgba, 0xfe, sizeof(rgba));
        std::memset(rgb, 0xfd, sizeof(rgb));
        image.clear(); image.shrink_to_fit();
        assert_pixels(3, 3);
        G2DQueueStats before{}, after{};
        assert(g2d_queue_stats(&before) == G2D_OK);
        assert(finish(token) == 0);
        assert(g2d_queue_stats(&after) == G2D_OK);
        if (!scenario)
        {
            assert(device.native_submits == 1 && after.device_commands - before.device_commands == 14);
            assert(after.cpu_commands == before.cpu_commands);
        }
        assert(!std::memcmp(source.buffer, expected.data(), expected.size() * sizeof(SHEET_BUFFER)));
        window_paint_process_exit(&process);
        free_window_pixels();
        device.remove();
        assert(outstanding == 0 && live_allocations == 0);
    }

    // Failure while snapshotting or submitting an image must flush older
    // fills before the synchronous fallback, never overwrite the image later.
    for (int failure = 0; failure < 28; ++failure)
    {
        reset_window();
        FakeDevice device;
        device.install_native();
        const int64_t token = begin();
        gpu_fills(token, 8, 0x193957ff);
        SHEET_BUFFER input[8 * 8];
        for (auto &pixel : input) pixel = {201, 101, 51, 71};
        fail_after = failure;
        {
            WindowPaintCall call(XAPI_WRITEBUFFERA, token);
            do_xapi_WriteBufferA(token, 4, 5, 8, 8, uint64_t(input));
        }
        assert(finish(token) == 0);
        fail_after = -1;
        const auto *pixels = static_cast<SHEET_BUFFER *>(source.buffer);
        assert(pixels[27 * sw + 12].r == 25);
        assert(!std::memcmp(&pixels[32 * sw + 16], &input[0], sizeof(SHEET_BUFFER)));
        window_paint_process_exit(&process);
        free_window_pixels();
        device.remove();
        assert(outstanding == 0 && live_allocations == 0);
    }

    reset_window();
    FakeDevice device;
    device.install_native();
    int64_t token = begin();
    gpu_fills(token, 8, 0x21436587);
    {
        WindowPaintCall call(XAPI_WRITEBUFFERA, token);
        // An overflowing source address must not wrap into a different page.
        do_xapi_WriteBufferA(token, 0, 0, 16, 8, UINT64_MAX - 2);
    }
    assert(finish(token) == 0);
    assert(static_cast<SHEET_BUFFER *>(source.buffer)[27 * sw + 12].r == 33);
    token = begin();
    gpu_fills(token, 8, 0x31415926);
    {
        WindowPaintCall call(XAPI_WRITEBUFFERA, token);
        SHEET_BUFFER input[8 * 8];
        for (auto &pixel : input) pixel = {99, 99, 99, 99};
        rejected_user_begin = uintptr_t(input + 8);
        rejected_user_end = uintptr_t(input + 16);
        do_xapi_WriteBufferA(token, 0, 0, 8, 8, uint64_t(input));
        rejected_user_begin = rejected_user_end = 0;
    }
    assert(finish(token) == 0);
    assert(static_cast<SHEET_BUFFER *>(source.buffer)[27 * sw + 12].r == 49);
    // A self-copy sees older deferred fills, rather than stale CPU pixels.
    token = begin();
    gpu_fills(token, 8, 0x51617181);
    {
        WindowPaintCall call(XAPI_WRITEBUFFERA, token);
        SHEET *sheet = window_paint_resolve_deferred(token)->WindowNodePtr->w_sheet;
        G2DSurfaceView view{};
        assert(g2d_view_init_packed(&view, sheet->buffer, sw, sh, G2D_RGBA8888, G2D_ACCESS_READ_WRITE) == G2D_OK);
        assert(window_paint_image(sheet, 16, 32, view, {12, 27, 8, 8}, G2D_OP_BLIT, G2D_COPY_RGBA));
    }
    assert(finish(token) == 0);
    assert(static_cast<SHEET_BUFFER *>(source.buffer)[32 * sw + 16].r == 81);
    token = begin();
    {
        WindowPaintCall call(XAPI_WRITEBUFFERA, token);
        SHEET_BUFFER last{133, 155, 177, 199};
        do_xapi_WriteBufferA(token, width - 1, height - 1, UINT32_MAX, UINT32_MAX, uint64_t(&last));
    }
    assert(finish(token) == 0);
    assert(static_cast<SHEET_BUFFER *>(source.buffer)[(27 + height - 1) * sw + 12 + width - 1].r == 133);
    token = begin();
    {
        WindowPaintCall call(XAPI_WRITEBUFFERA, token);
        SHEET_BUFFER input[8 * 8]{};
        do_xapi_WriteBufferA(token, 0, 0, 8, 8, uint64_t(input));
    }
    assert(finish(token, false) == 0);
    assert(static_cast<SHEET_BUFFER *>(source.buffer)[27 * sw + 12].r == 81);
    window_paint_process_exit(&process);
    free_window_pixels();
    device.remove();
    assert(outstanding == 0 && live_allocations == 0);
    puts("PASS GPU paint RGB/RGBA snapshots, padded BGRA blending, order, OOM and cancellation");
}

int main()
{
    reset_window();
    assert(begin(0) == -EINVAL && begin(window_id, 0) == -EINVAL);
    assert(begin(1234) == -EBADF && begin(window_id, width + 1) == -EAGAIN);
    fail_allocation = true;
    assert(begin() == -ENOMEM);
    fail_allocation = false;
    int64_t token = begin();
    assert(token > 0 && window_paint_is_handle(token));
    assert(begin() == -EBUSY);
    fill(token, 7);
    assert_pixels(3, 3); // No intermediate clear/draw is visible to composition.
    {
        WindowPaintCall forbidden(XAPI_CLOSE_WINDOW, token);
        assert(!forbidden.valid);
    }
    std::thread stranger([&] {
        Task task{&process, 0}; current_task = &task;
        WindowPaintCall call(XAPI_DRAW_RECT_FILL, token);
        assert(!call.valid && !window_paint_resolve(token));
        assert(finish(token) == -EBADF);
        task.parent_group = &other_process;
        assert(!window_paint_resolve(token));
    });
    stranger.join();
    assert(finish(token) == 0 && refreshes == 1 && mutations == 1);
    assert_pixels(7, 3);
    assert(finish(token) == -EBADF);
    // The target is absent from screen.start. Text still renders there, with
    // the live sheet unchanged until commit, and refresh remains deferred.
    token = begin();
    {
        WindowPaintCall call(XAPI_DRAW_TEXT, token);
        assert(call.valid);
        SHEET *target = window_paint_resolve(token)->WindowNodePtr->w_sheet;
        assert(screen.start != target);
        char text[] = "A";
        uint32_t text_width = 0;
        unsigned before = refreshes;
        ttf_draw_legacy(&screen, target, text, {201, 90, 30, 255}, 12, 27, 10, false, false, &text_width);
        assert(text_width == 2 && refreshes == before);
        assert(((SHEET_BUFFER *)target->buffer)[27 * sw + 12].r == 201);
        assert_pixels(7, 3);
        assert(window_paint_refresh(window_paint_resolve(token), 12, 27, 14, 29));
    }
    assert(finish(token) == 0);
    assert(((SHEET_BUFFER *)source.buffer)[27 * sw + 12].r == 201);
    token = begin(); fill(token, 7); assert(finish(token) == 0);
    const unsigned warm_allocations = allocations.load();
    for (unsigned i = 0; i < 10; ++i)
    {
        int64_t next = begin(); assert(next > 0 && next != token);
        assert(!window_paint_resolve(token));
        fill(next, 9);
        assert(finish(next, false) == 0);
    }
    assert(allocations == warm_allocations); // Reuse backing storage across frames.
    assert_pixels(7, 3);
    token = begin(); fill(token, 11);
    void *old_buffer = source.buffer;
    void *replacement = test_allocate(sw * sh * sizeof(SHEET_BUFFER));
    std::memcpy(replacement, old_buffer, sw * sh * sizeof(SHEET_BUFFER));
    lock_sheet_manager();
    source.buffer = replacement;
    ++source.buffer_generation;
    unlock_sheet_manager();
    test_free(old_buffer);
    assert(finish(token) == -EAGAIN); // Includes resize away and back to the same dimensions.
    assert_pixels(7, 3);

    // Composition may run concurrently but sees only completed client frames.
    std::atomic<bool> stop{false};
    std::thread compositor([&] {
        while (!stop)
        {
            lock_sheet_manager();
            auto *p = (SHEET_BUFFER *)source.buffer;
            unsigned char first = p[27 * sw + 12].r;
            for (unsigned y = 27; y < 27 + height; ++y)
                for (unsigned x = 12; x < 12 + width; ++x) assert(p[y * sw + x].r == first);
            unlock_sheet_manager();
        }
    });
    for (unsigned i = 0; i < 80; ++i)
    {
        token = begin(); assert(token > 0);
        fill(token, (unsigned char)(20 + i));
        assert(finish(token) == 0);
    }
    stop = true; compositor.join();

    // Closing/exiting detaches the registry; an in-flight graphics call still
    // pins its unpublished buffer until its final read has returned.
    token = begin();
    {
        WindowPaintCall call(XAPI_DRAW_RECT_FILL, token);
        WINDOW_HANDLE *handle = window_paint_resolve(token);
        unsigned before = outstanding.load();
        std::thread closer([] {
            window_lifetime_lock();
            window_paint_forget_window(&window);
            manager.start = nullptr;
            window_lifetime_unlock();
        });
        closer.join();
        assert(outstanding == before);
        std::memset(handle->WindowNodePtr->w_sheet->buffer, 17, sw * sh * sizeof(SHEET_BUFFER));
        assert(!window_paint_resolve(token) && finish(token) == -EBADF);
    }
    assert(outstanding == 1);
    free_window_pixels();

    // Two threads starting a first frame simultaneously must publish a single
    // context for their window; the losing begin reports contention.
    reset_window();
    synchronize_allocations = true;
    int64_t tokens[2] = {};
    std::atomic<unsigned> finished{0};
    auto racer = [&](unsigned i) {
        Task task{&process, 0}; current_task = &task;
        tokens[i] = begin();
        ++finished;
        while (finished.load() != 2) std::this_thread::yield();
        if (tokens[i] > 0) assert(finish(tokens[i], false) == 0);
    };
    std::thread a(racer, 0), b(racer, 1);
    a.join(); b.join(); synchronize_allocations = false;
    assert((tokens[0] > 0 && tokens[1] == -EBUSY) || (tokens[1] > 0 && tokens[0] == -EBUSY));
    window_paint_process_exit(&process);
    free_window_pixels();
    assert(outstanding == 0);

    test_gpu_transactions();
    test_gpu_images();
    test_resident_transactions();
    test_resident_strokes();
    test_retained_resize();
    test_retained_snapshot_boundaries();
}
