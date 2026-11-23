#include <cassert>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <cstdio>
#include <vector>
#include <functional>
#include <algorithm>
#include <array>
#include <graphics/accel2d.h>
#include <graphics/accel2d_display.h>
#include <graphics/managed_compositor.h>
#include <graphics/occlusion.h>
#include <graphics/alpha_bounds.h>
#include <graphics/frame_timing.h>
#include <graphics/pixel_publish.h>
#include "graphics_delayed_device.h"

// Inspect each native batch before the next executor step retires it.
G2DStatus g2d_service_step(bool *made_progress);

struct SHEET_BUFFER { uint8_t r, g, b, a; };
struct SHEET
{
    SHEET *front;
    void *buffer;
    uint32_t width, height, type;
    int bx, by;
    SHEET *next;
};
struct SheetCursorSnapshot { int32_t x, y; uint32_t width, height; uint32_t rgba[64 * 64]; };
enum class PixelFormat { kRGBR, kBGRR };
struct FrameBufferConfig { void *frame_buffer; uint32_t pixels_per_scan_line; PixelFormat pixel_format; };
struct FoxLandPeek { SHEET_BUFFER *fl_peek_buffer; uint8_t *peek_sign; bool enabled; };
struct SHEET_INFO
{
    SHEET *start;
    void *temp_buffer;
    uint32_t scrx, scry;
    FoxLandPeek foxland;
    FrameBufferConfig *fbc;
    uint16_t sheet_num;
};
struct SheetDamageStats
{
    uint64_t queued_rects, merged_rects, flushed_rects, flushed_pixels, last_flush_ns, max_flush_ns;
    uint8_t max_queue_depth;
};
struct spin_t { bool held; };
#define SPIN_INIT {false}
static unsigned spin_depth, allocations, injected_mutations;
static bool fail_allocation, irq_enabled = true;
static bool graphics_worker, queue_worker = true, queue_locked;
static uint64_t queue_clock = 1;
static unsigned queue_sleeps;
static bool record_surface_descriptions;
static std::vector<G2DSurfaceDesc> surface_descriptions;
static bool fail_partial_source;
static unsigned partial_source_failures;
static bool inject_partial_source_failure();

extern "C" G2DStatus __real_g2d_surface_create(const G2DSurfaceDesc *, G2DSurface **);
extern "C" G2DStatus __wrap_g2d_surface_create(const G2DSurfaceDesc *desc, G2DSurface **surface)
{
    assert(!spin_depth);
    if (inject_partial_source_failure())
    {
        assert(surface);
        *surface = nullptr;
        return G2D_NO_MEMORY;
    }
    const auto status = __real_g2d_surface_create(desc, surface);
    if (status == G2D_OK && record_surface_descriptions) surface_descriptions.push_back(*desc);
    return status;
}

static bool graphics_gpu_is_worker() { return graphics_worker; }
static std::vector<gpu::FrameTime> measured_frames;
static void graphics_gpu_frame_started(uint64_t) { assert(!spin_depth); }
static void graphics_gpu_frame_ready(const gpu::FrameTime &frame)
{
    assert(!spin_depth && frame.request.requests && frame.ready_ns >= frame.started_ns);
    measured_frames.push_back(frame);
}
static bool small_compose_policy;
static bool native_copy_groups_policy;
static bool graphics_gpu_prefer_copy_groups()
{
    return native_copy_groups_policy;
}
static void graphics_diagnostics_printf(const char *, ...)
{
    assert(!spin_depth);
}
static bool graphics_gpu_prefer_cpu_compose(uint64_t pixels)
{
    return small_compose_policy && pixels && pixels <= 16384;
}
bool g2d_platform_can_run() { return !spin_depth && !queue_locked; }
bool g2d_platform_is_worker() { return queue_worker; }
void g2d_state_lock() { assert(!queue_locked && !spin_depth); queue_locked = true; }
void g2d_state_unlock() { assert(queue_locked); queue_locked = false; }
uint64_t g2d_platform_now() { return queue_clock; }
void g2d_platform_sleep(uint64_t ns) { ++queue_sleeps; queue_clock += ns; }
void g2d_platform_notify_worker()
{
    assert(!spin_depth && !queue_locked);
}

G2DStatus g2d_platform_start_worker() { return G2D_OK; }
static size_t manager_copy_bytes, maximum_manager_copy_bytes, copied_total;
static unsigned copy_unlocks, free_calls;
static std::function<void()> after_copy_unlock, deferred_window_writer;
static unsigned lifetime_depth;
class WindowLifetimeGuard
{
public:
    WindowLifetimeGuard()
    {
        assert(!spin_depth && irq_enabled);
        ++lifetime_depth;
    }
    ~WindowLifetimeGuard()
    {
        assert(!spin_depth && irq_enabled && lifetime_depth != 0);
        if (--lifetime_depth == 0 && deferred_window_writer)
        {
            auto action = deferred_window_writer;
            deferred_window_writer = {};
            action();
        }
    }
};
static spin_t *manager_lock;
static volatile uint64_t *generation;
static bool SheetIsRefreshing, SheetIsCreating, allow_to_flush = true;
static SHEET *ime_ct_sheet_img, *mouse_ct_sheet_img, *dock_ct_sheet, *permission_ct_sheet_img;
static constexpr int FixedSheetType = 0;
static std::vector<SHEET_BUFFER> framebuffer;
struct PresentedRect { int x1, y1, x2, y2; };
static std::vector<PresentedRect> presented;

static void spin_lock(spin_t *lock)
{
    assert(!lock->held && spin_depth == 0 && irq_enabled);
    irq_enabled = false;
    manager_copy_bytes = 0;
    lock->held = true;
    ++spin_depth;
}

static void spin_unlock(spin_t *lock)
{
    assert(lock->held && spin_depth == 1);
    lock->held = false;
    --spin_depth;
    irq_enabled = true;
    if (lock == manager_lock && manager_copy_bytes != 0)
    {
        ++copy_unlocks;
        if (after_copy_unlock)
        {
            auto action = after_copy_unlock;
            after_copy_unlock = {};
            action();
        }
    }
    // Deterministically simulate geometry changing between measurement and capture.
    if (lock == manager_lock && injected_mutations)
    {
        --injected_mutations;
        ++*generation;
    }
}

static void *test_malloc(size_t bytes)
{
    assert(spin_depth == 0);
    if (fail_allocation) return nullptr;
    ++allocations;
    return std::malloc(bytes);
}

static void test_free(void *buffer)
{
    assert(spin_depth == 0 && irq_enabled);
    ++free_calls;
    std::free(buffer);
}

static void *test_memcpy(void *destination, const void *source, size_t bytes)
{
    if (manager_lock && manager_lock->held)
    {
        assert(spin_depth == 1 && !irq_enabled);
        manager_copy_bytes += bytes;
        copied_total += bytes;
        maximum_manager_copy_bytes = std::max(maximum_manager_copy_bytes, manager_copy_bytes);
        assert(manager_copy_bytes <= 64 * 1024);
    }
    return std::memcpy(destination, source, bytes);
}

static uint64_t nanoTime()
{
    static uint64_t now;
    return now += 20000000;
}

static bool fbdev_ready() { return true; }
static uint8_t *fbdev_kernel_framebuffer() { return reinterpret_cast<uint8_t *>(framebuffer.data()); }
static bool is_valid_sheet_buffer(void *buffer) { return buffer != nullptr; }
static void write_serial_string(const char *) { assert(spin_depth == 0); }
static bool try_write_serial_fmt(const char *, ...) { assert(spin_depth == 0); return true; }
static void graphics_animation_tick(uint64_t) { assert(spin_depth == 0); }
static void graphics_highlight_tick(uint64_t) { assert(spin_depth == 0); }
static void graphics_highlight_compose(SHEET_BUFFER *, int, int, int, int) { assert(spin_depth == 0 && lifetime_depth == 0); }
static void fbdev_present_kernel_region(uint32_t x1, uint32_t y1, uint32_t x2, uint32_t y2)
{
    assert(spin_depth == 0 && lifetime_depth == 0);
    presented.push_back({int(x1), int(y1), int(x2), int(y2)});
}
static void serial_redraw_screen_overlay_part(int, int, int, int) { assert(false); }
static void refresh_part_sheet(SHEET_INFO *, int, int, int, int);
#define malloc test_malloc
#define free test_free
#define memcpy test_memcpy
#include <sheet_damage_production.inc>

static bool inject_partial_source_failure()
{
    if (!fail_partial_source || !g_sheet_compose.active || !g_sheet_compose.managed ||
        (!g_sheet_compose.layer_cursor.row && !g_sheet_compose.layer_cursor.column))
        return false;
    fail_partial_source = false;
    ++partial_source_failures;
    return true;
}
#undef malloc
#undef free
#undef memcpy

static SHEET *make_sheet(uint32_t width, uint32_t height, uint8_t value)
{
    auto *sheet = static_cast<SHEET *>(std::calloc(1, sizeof(SHEET)));
    sheet->width = width;
    sheet->height = height;
    sheet->buffer = std::malloc(size_t(width) * height * sizeof(SHEET_BUFFER));
    auto *buffer = static_cast<SHEET_BUFFER *>(sheet->buffer);
    for (size_t index = 0; index < size_t(width) * height; ++index) buffer[index] = {value, value, value, 255};
    return sheet;
}

static void test_independent_cursor_snapshot()
{
    SHEET *scene = make_sheet(64, 64, 18), *cursor = make_sheet(8, 8, 255);
    scene->next = cursor; cursor->front = scene; mouse_ct_sheet_img = cursor;
    SHEET_INFO manager = {scene, nullptr, 64, 64, {}, nullptr, 1};
    size_t count, bytes, captured; uint64_t gen;
    assert(sheet_set_cursor_separate(true));
    assert(calculate_sheet_snapshot_size(&manager, 0, 0, 64, 64, &count, &bytes, &gen));
    assert(count == 1 && bytes == 64 * 64 * sizeof(SHEET_BUFFER));
    sheet_move_cursor(cursor, 31, 27); // Never invalidate an unrelated multi-chunk scene capture.
    assert(g_sheet_generation == gen);
    std::vector<compose_entry> entries(count);
    std::vector<SHEET_BUFFER> pixels(bytes / sizeof(SHEET_BUFFER));
    assert(capture_sheet_snapshot(&manager, 0, 0, 64, 64, gen, entries.data(), count,
                                  pixels.data(), bytes, &captured));
    assert(captured == 1 && entries[0].buffer[0].r == 18);
    SheetCursorSnapshot snapshot{};
    assert(sheet_cursor_snapshot(&snapshot) && snapshot.x == 31 && snapshot.y == 27 && snapshot.width == 8);
    assert(snapshot.rgba[0] == 0xffffffffU);
    assert(sheet_flush_try_begin()); // Accepted scene ownership cannot be switched mid-frame.
    assert(!sheet_set_cursor_separate(false) && sheet_cursor_is_separate());
    sheet_flush_end();
    assert(sheet_set_cursor_separate(false));
    assert(calculate_sheet_snapshot_size(&manager, 0, 0, 64, 64, &count, &bytes, &gen) && count == 2);
    sheet_move_cursor(cursor, 32, 28);
    assert(g_sheet_generation != gen);
    mouse_ct_sheet_img = nullptr;
    std::free(cursor->buffer); std::free(cursor); std::free(scene->buffer); std::free(scene);
}

static void test_chunked_snapshot_and_reclamation()
{
    constexpr uint32_t width = 1280, height = 768;
    SHEET *first = make_sheet(width, height, 10);
    SHEET *second = make_sheet(width, height, 20);
    SHEET *third = make_sheet(width, height, 30);
    first->next = second;
    second->front = first;
    second->next = third;
    third->front = second;
    SHEET_INFO manager = {first, nullptr, width, height, {}, nullptr, 2};
    size_t count, bytes, captured;
    uint64_t planned_generation;
    assert(calculate_sheet_snapshot_size(&manager, 0, 0, width, height, &count, &bytes, &planned_generation));
    assert(count == 3 && bytes > 10 * 1024 * 1024);
    std::vector<compose_entry> entries(count);
    std::vector<SHEET_BUFFER> pixels(bytes / sizeof(SHEET_BUFFER));
    size_t copy_before = copied_total;
    unsigned unlocks_before = copy_unlocks;
    assert(capture_sheet_snapshot(&manager, 0, 0, width, height, planned_generation,
                                  entries.data(), count, pixels.data(), bytes, &captured));
    assert(captured == count && copied_total - copy_before == bytes);
    assert(copy_unlocks - unlocks_before >= (bytes + 65535) / 65536);
    assert(maximum_manager_copy_bytes == 65536);
    for (size_t index = 0; index < count; ++index)
    {
        assert(entries[index].buffer == pixels.data() + index * size_t(width) * height);
        assert(entries[index].buffer[0].r == (index + 1) * 10);
        assert(entries[index].buffer[size_t(width) * height - 1].r == (index + 1) * 10);
    }

    // A real delete frees the current source immediately between two chunks.
    // The next chunk must reject the generation before traversing freed memory.
    unsigned frees_before = free_calls;
    after_copy_unlock = [&] { delete_sheet(&manager, first); };
    assert(!capture_sheet_snapshot(&manager, 0, 0, width, height, planned_generation,
                                   entries.data(), count, pixels.data(), bytes, &captured));
    assert(captured == 0 && manager.start == second && second->front == nullptr);
    assert(free_calls == frees_before + 2 && manager.sheet_num == 1);
    // Passing the detached identity again never dereferences or frees it.
    delete_sheet(&manager, first);
    assert(free_calls == frees_before + 2);

    assert(calculate_sheet_snapshot_size(&manager, 0, 0, width, height, &count, &bytes, &planned_generation));
    assert(capture_sheet_snapshot(&manager, 0, 0, width, height, planned_generation,
                                  entries.data(), count, pixels.data(), bytes, &captured));
    assert(captured == 2 && entries[0].buffer[0].r == 20 && entries[1].buffer[0].r == 30);

    // A complete pixel commit without a geometry change also invalidates an
    // in-progress capture. A successful retry contains only the new pixels.
    after_copy_unlock = [&] {
        lock_sheet_manager();
        auto *buffer = static_cast<SHEET_BUFFER *>(second->buffer);
        for (size_t index = 0; index < size_t(width) * height; ++index) buffer[index] = {44, 44, 44, 255};
        sheet_manager_note_mutation();
        unlock_sheet_manager();
    };
    assert(!capture_sheet_snapshot(&manager, 0, 0, width, height, planned_generation,
                                   entries.data(), count, pixels.data(), bytes, &captured));
    assert(captured == 0);
    assert(calculate_sheet_snapshot_size(&manager, 0, 0, width, height, &count, &bytes, &planned_generation));
    assert(capture_sheet_snapshot(&manager, 0, 0, width, height, planned_generation,
                                  entries.data(), count, pixels.data(), bytes, &captured));
    assert(entries[0].buffer[0].r == 44 && entries[0].buffer[size_t(width) * height - 1].r == 44);

    // Replacing the source buffer and freeing it is safe for the same reason.
    after_copy_unlock = [&] {
        void *replacement = std::calloc(size_t(width) * height, sizeof(SHEET_BUFFER));
        lock_sheet_manager();
        void *retired = second->buffer;
        second->buffer = replacement;
        second->width = width / 2;
        sheet_manager_note_mutation();
        unlock_sheet_manager();
        test_free(retired);
    };
    assert(!capture_sheet_snapshot(&manager, 0, 0, width, height, planned_generation,
                                   entries.data(), count, pixels.data(), bytes, &captured));
    assert(captured == 0);
    assert(calculate_sheet_snapshot_size(&manager, 0, 0, width, height, &count, &bytes, &planned_generation));
    assert(capture_sheet_snapshot(&manager, 0, 0, width, height, planned_generation,
                                  entries.data(), count, pixels.data(), bytes, &captured));
    assert(entries[0].width == width / 2 && entries[0].buffer[0].r == 0);

    // List order changes cannot silently apply an old ordinal to another sheet.
    after_copy_unlock = [&] {
        lock_sheet_manager();
        manager.start = third;
        third->front = nullptr;
        third->next = second;
        second->front = third;
        second->next = nullptr;
        sheet_manager_note_mutation();
        unlock_sheet_manager();
    };
    assert(!capture_sheet_snapshot(&manager, 0, 0, width, height, planned_generation,
                                   entries.data(), count, pixels.data(), bytes, &captured));
    assert(captured == 0);
    assert(calculate_sheet_snapshot_size(&manager, 0, 0, width, height, &count, &bytes, &planned_generation));
    assert(capture_sheet_snapshot(&manager, 0, 0, width, height, planned_generation,
                                  entries.data(), count, pixels.data(), bytes, &captured));
    assert(entries[0].buffer[0].r == 30 && entries[1].buffer[0].r == 0);
    delete_sheet(&manager, second); // tail
    delete_sheet(&manager, third);  // only remaining node
    assert(manager.start == nullptr && manager.sheet_num == uint16_t(-1));

    // One row can exceed the byte budget; it must be split horizontally too.
    SHEET *wide = make_sheet(20000, 3, 77);
    auto *wide_source = static_cast<SHEET_BUFFER *>(wide->buffer);
    for (size_t index = 0; index < 60000; ++index)
        wide_source[index] = {uint8_t(index % 251), uint8_t(index / 251), 55, 255};
    manager = {wide, nullptr, 20000, 3, {}, nullptr, 0};
    assert(calculate_sheet_snapshot_size(&manager, 5, 1, 19998, 3, &count, &bytes, &planned_generation));
    entries.resize(count);
    pixels.resize(bytes / sizeof(SHEET_BUFFER));
    assert(capture_sheet_snapshot(&manager, 5, 1, 19998, 3, planned_generation,
                                  entries.data(), count, pixels.data(), bytes, &captured));
    for (size_t row = 0; row < 2; ++row)
        for (size_t column = 0; column < 19993; ++column)
        {
            const auto &pixel = pixels[row * 19993 + column];
            size_t source_index = (row + 1) * 20000 + column + 5;
            assert(pixel.r == source_index % 251 && pixel.g == uint8_t(source_index / 251));
        }

    // A publication after the only/last chunk is caught by the final whole
    // snapshot validation, even though no next chunk will acquire the lock.
    assert(calculate_sheet_snapshot_size(&manager, 0, 0, 1, 1, &count, &bytes, &planned_generation));
    after_copy_unlock = [] {
        lock_sheet_manager();
        sheet_manager_note_mutation();
        unlock_sheet_manager();
    };
    assert(!capture_sheet_snapshot(&manager, 0, 0, 1, 1, planned_generation,
                                   entries.data(), count, pixels.data(), bytes, &captured));
    assert(captured == 0);
    delete_sheet(&manager, wide);
    assert(calculate_sheet_snapshot_size(&manager, 0, 0, 20000, 3, &count, &bytes, &planned_generation));
    assert(count == 0 && bytes == 0);
    assert(capture_sheet_snapshot(&manager, 0, 0, 20000, 3, planned_generation,
                                  nullptr, 0, nullptr, 0, &captured) && captured == 0);

    SHEET *small = make_sheet(4, 1, 9);
    manager = {small, nullptr, 4, 1, {}, nullptr, 0};
    assert(calculate_sheet_snapshot_size(&manager, 0, 0, 4, 1, &count, &bytes, &planned_generation));
    size_t copied_before_capacity_failure = copied_total;
    assert(!capture_sheet_snapshot(&manager, 0, 0, 4, 1, planned_generation,
                                   entries.data(), count, pixels.data(), bytes - sizeof(SHEET_BUFFER), &captured));
    assert(!captured && copied_total == copied_before_capacity_failure);
    delete_sheet(&manager, small);

    SHEET *left = make_sheet(1, 1, 1), *middle = make_sheet(1, 1, 2), *right = make_sheet(1, 1, 3);
    left->next = middle;
    middle->front = left;
    middle->next = right;
    right->front = middle;
    manager = {left, nullptr, 1, 1, {}, nullptr, 2};
    delete_sheet(&manager, middle);
    assert(left->next == right && right->front == left && manager.sheet_num == 1);
    delete_sheet(&manager, left);
    delete_sheet(&manager, right);
    assert(!manager.start && !spin_depth && irq_enabled && !SheetIsCreating);
}

static void test_legacy_composition_pixels()
{
    constexpr uint32_t width = 7, height = 5, stride = 10;
    for (bool peek_enabled : {false, true})
        for (auto format : {PixelFormat::kRGBR, PixelFormat::kBGRR})
        {
            SHEET *bottom = make_sheet(7, 5, 0), *middle = make_sheet(4, 4, 0), *top = make_sheet(5, 4, 0);
            bottom->bx = bottom->by = -1;
            middle->bx              = 2;
            middle->type            = 1;
            top->bx                 = 1;
            top->by                 = 2;
            bottom->next            = middle;
            middle->front           = bottom;
            middle->next            = top;
            top->front              = middle;
            dock_ct_sheet           = middle;
            for (auto *sheet : {bottom, middle, top})
                for (unsigned index = 0; index < sheet->width * sheet->height; ++index)
                    static_cast<SHEET_BUFFER *>(sheet->buffer)[index] = {
                        uint8_t(index * 13 + sheet->width), uint8_t(index * 7), uint8_t(220 - index),
                        std::array<uint8_t, 5>{0, 1, 127, 254, 255}
                         [index % 5]
                    };
            std::vector<SHEET_BUFFER> composition(width * height, {9, 8, 7, 6});
            auto                      expected = composition;
            std::vector<SHEET_BUFFER> peek(width * height);
            std::vector<uint8_t>      signs(width * height, 17), expected_signs = signs;
            for (unsigned index = 0; index < peek.size(); ++index)
                peek[index] = {
                    uint8_t(90 + index), 35, 170, std::array<uint8_t, 3>{0, 128, 255}
                          [index % 3]
                };
            framebuffer.assign(stride * height, {0xdd, 0xdd, 0xdd, 0xdd});
            auto              expected_framebuffer = framebuffer;
            FrameBufferConfig config{framebuffer.data(), stride, format};
            SHEET_INFO        manager{
                bottom, composition.data(), width, height, {peek.data(), signs.data(), peek_enabled},
                    &config, 2
            };
            for (int y = 1; y < 4; ++y)
                for (int x = 1; x < 6; ++x)
                {
                    SHEET_BUFFER result{};
                    uint8_t      sign = 0;
                    for (auto *sheet : {bottom, middle, top})
                    {
                        int sx = x - sheet->bx, sy = y - sheet->by;
                        if (sx < 0 || sy < 0 || sx >= int(sheet->width) || sy >= int(sheet->height)) continue;
                        auto source = static_cast<SHEET_BUFFER *>(sheet->buffer)[sy * sheet->width + sx];
                        if (!source.a) continue;
                        if (source.a == 255)
                        {
                            result = source;
                            sign   = 0;
                            continue;
                        }
                        result.r = (source.r * source.a + result.r * (255 - source.a)) >> 8;
                        result.g = (source.g * source.a + result.g * (255 - source.a)) >> 8;
                        result.b = (source.b * source.a + result.b * (255 - source.a)) >> 8;
                        if (sheet->type != FixedSheetType) sign = 1;
                    }
                    if (peek_enabled && sign)
                    {
                        auto source = peek[y * width + x];
                        result.r    = (source.r * source.a + result.r * (255 - source.a)) >> 8;
                        result.g    = (source.g * source.a + result.g * (255 - source.a)) >> 8;
                        result.b    = (source.b * source.a + result.b * (255 - source.a)) >> 8;
                    }
                    expected[y * width + x] = result;
                    if (peek_enabled) expected_signs[y * width + x] = 0;
                    if (format == PixelFormat::kBGRR) result = {result.b, result.g, result.r, 0};
                    expected_framebuffer[y * stride + x] = result;
                }
            assert(sheet_flush_try_begin());
            assert(refresh_part_sheet_compose(&manager, 1, 1, 6, 4));
            sheet_flush_end();
            assert(!std::memcmp(composition.data(), expected.data(), expected.size() * sizeof(SHEET_BUFFER)));
            assert(signs == expected_signs);
            assert(!std::memcmp(framebuffer.data(), expected_framebuffer.data(),
                                framebuffer.size() * sizeof(SHEET_BUFFER)));
            std::vector<SHEET_BUFFER> captured(width * height);
            assert(copy_screen_snapshot(&manager, captured.data(), captured.size()));
            assert(!std::memcmp(captured.data(), expected.data(), expected.size() * sizeof(SHEET_BUFFER)));
            dock_ct_sheet = nullptr;
            delete_sheet(&manager, top);
            delete_sheet(&manager, middle);
            delete_sheet(&manager, bottom);
        }
}

static void test_peek_rectangles_and_pending_batches()
{
    constexpr uint32_t width = 64, height = 160;
    // Stay below the queue's intentional full-screen promotion threshold.
    constexpr uint32_t right = width - 19, bottom_edge = height - 2;
    for (bool fragmented : {false, true})
    {
        std::vector<SHEET_BUFFER> background(width * height, {30, 60, 90, 255});
        std::vector<SHEET_BUFFER> glass(width * height), foreground(width * height), peek(width * height);
        std::vector<SHEET_BUFFER> composition(width * height, {9, 8, 7, 6}), expected = composition;
        std::vector<uint8_t> signs(width * height, 17), expected_signs = signs;
        for (uint32_t y = 0; y < height; ++y)
            for (uint32_t x = 0; x < width; ++x)
            {
                const size_t i = size_t(y) * width + x;
                // The rectangular case has long repeated runs, split by an
                // opaque occluder. The checkerboard forces multiple batches.
                const bool marked = fragmented ? (x + y) % 2 == 0 : x >= 8 && x < 56;
                glass[i] = {uint8_t(80 + x), uint8_t(y), 180, uint8_t(marked ? 127 : 0)};
                foreground[i] = {17, 25, 33, uint8_t(x >= 24 && x < 40 && y >= 40 && y < 110 ? 255 : 0)};
                peek[i] = {uint8_t(x), uint8_t(200 - y), 170,
                            std::array<uint8_t, 3>{0, 128, 255}[(x + y) % 3]};
            }
        framebuffer.assign(width * height, {0xdd, 0xdd, 0xdd, 0xdd});
        auto expected_framebuffer = framebuffer;
        for (uint32_t y = 2; y < bottom_edge; ++y)
            for (uint32_t x = 3; x < right; ++x)
            {
                const size_t i = size_t(y) * width + x;
                auto pixel = background[i];
                auto blend = [&](const SHEET_BUFFER &source) {
                    pixel.r = (source.r * source.a + pixel.r * (255 - source.a)) >> 8;
                    pixel.g = (source.g * source.a + pixel.g * (255 - source.a)) >> 8;
                    pixel.b = (source.b * source.a + pixel.b * (255 - source.a)) >> 8;
                };
                if (glass[i].a) blend(glass[i]);
                if (foreground[i].a)
                    pixel = foreground[i];
                else if (glass[i].a)
                    blend(peek[i]);
                expected[i] = expected_framebuffer[i] = pixel;
                expected_signs[i] = 0;
            }
        SHEET bottom = {nullptr, background.data(), width, height, FixedSheetType, 0, 0, nullptr};
        SHEET middle = {&bottom, glass.data(), width, height, 1, 0, 0, nullptr};
        SHEET top = {&middle, foreground.data(), width, height, 1, 0, 0, nullptr};
        bottom.next = &middle;
        middle.next = &top;
        FrameBufferConfig config{framebuffer.data(), width, PixelFormat::kRGBR};
        SHEET_INFO manager{&bottom, composition.data(), width, height,
                            {peek.data(), signs.data(), true}, &config, 2};
        GraphicsDelayedDevice device;
        device.install();
        graphics_worker = true;
        queue_worker = false;
        presented.clear();
        const auto sleeps_before = queue_sleeps;
        refresh_part_sheet(&manager, 3, 2, right, bottom_edge);
        unsigned peek_yields = 0;
        auto advance = [&]() {
            const bool peek_phase = g_sheet_compose.active && g_sheet_compose.phase == SheetComposePhase::Peek;
            const auto before = std::count(signs.begin(), signs.end(), uint8_t(1));
            flush_sheet_damage_queue_now(&manager);
            if (fragmented && peek_phase)
            {
                const auto after = std::count(signs.begin(), signs.end(), uint8_t(1));
                // The deterministic clock expires the CPU budget after each
                // accepted one-pixel run. Old code consumed a whole batch.
                assert(before - after <= 1);
                if (sheet_cpu_work_pending()) ++peek_yields;
            }
        };
        advance();
        // An accepted but unfinished batch retains its private frame. Repeated
        // continuation attempts must not publish or blend any pixel twice.
        for (unsigned i = 0; i < 10000 && !device.active; ++i)
        {
            queue_worker = true;
            g2d_service();
            queue_worker = false;
            advance();
        }
        assert(device.active && presented.empty() && g_sheet_frame.active);
        assert(framebuffer[width + 3].r == 0xdd && queue_sleeps == sleeps_before);
        device.complete = true;
        for (unsigned i = 0; g_sheet_frame.active && i < 10000; ++i)
        {
            queue_worker = true;
            g2d_service();
            queue_worker = false;
            advance();
        }
        assert(!g_sheet_frame.active && !g_sheet_damage_queue.pending && presented.size() == 1);
        for (size_t i = 0; i < expected.size(); ++i)
            if (std::memcmp(&composition[i], &expected[i], sizeof(SHEET_BUFFER)))
            {
                const auto a = composition[i], b = expected[i];
                std::fprintf(stderr, "Peek fragmented=%u pixel=(%zu,%zu) actual=%u,%u,%u,%u expected=%u,%u,%u,%u\n",
                             fragmented, i % width, i / width, a.r, a.g, a.b, a.a, b.r, b.g, b.b, b.a);
                assert(false);
            }
        assert(!std::memcmp(framebuffer.data(), expected_framebuffer.data(),
                            framebuffer.size() * sizeof(SHEET_BUFFER)));
        assert(signs == expected_signs && queue_sleeps == sleeps_before);
        if (fragmented)
            assert(device.batches > 1 && device.executed > G2D_MAX_COMMANDS && peek_yields > G2D_MAX_COMMANDS);
        else
            assert(device.batches == 1 && device.executed < 16);
        std::printf("Peek %s: %u commands, %u batches, exact clipped pixels and pending continuation PASS\n",
                    fragmented ? "fragmented" : "rectangular", device.executed, device.batches);
        queue_worker = true;
        graphics_worker = false;
        assert(g_managed_compositor.close() == G2D_OK);
        device.remove();
    }
}

static void test_small_peek_view_on_full_hd_screen()
{
    constexpr uint32_t width = 1920, height = 1080;
    std::vector<SHEET_BUFFER> background(width * height, {31, 71, 113, 255});
    std::vector<SHEET_BUFFER> glass(width * height, {47, 89, 173, 127});
    std::vector<SHEET_BUFFER> peek(width * height), composition(width * height, {9, 8, 7, 6});
    auto expected = composition;
    std::vector<uint8_t> signs(width * height);
    for (uint32_t y = 0; y < height; ++y)
        for (uint32_t x = 0; x < width; ++x)
            peek[y * width + x] = {uint8_t(x), uint8_t(y), uint8_t(x + y),
                                   std::array<uint8_t, 3>{0, 128, 255}[(x + y) % 3]};
    framebuffer.assign(width * height, {0xdd, 0xdd, 0xdd, 0xdd});
    SHEET lower{nullptr, background.data(), width, height, FixedSheetType, 0, 0, nullptr};
    SHEET upper{&lower, glass.data(), width, height, 1, 0, 0, nullptr};
    lower.next = &upper;
    FrameBufferConfig config{framebuffer.data(), width, PixelFormat::kRGBR};
    SHEET_INFO manager{&lower, composition.data(), width, height, {peek.data(), signs.data(), true}, &config, 2};
    GraphicsDelayedDevice device;
    device.install();
    device.complete = true;
    graphics_worker = true;
    queue_worker = false;
    surface_descriptions.clear();
    record_surface_descriptions = true;
    for (unsigned frame = 0; frame < 3; ++frame)
    {
        const int left = frame == 1 ? 10 : 1700, top = frame == 1 ? 60 : 900;
        for (int y = top; y < top + 24; ++y)
            for (int x = left; x < left + 32; ++x)
            {
                const size_t i = size_t(y) * width + x;
                auto p = background[i];
                const auto blend = [&](const SHEET_BUFFER &s) {
                    p.r = (s.r * s.a + p.r * (255 - s.a)) >> 8;
                    p.g = (s.g * s.a + p.g * (255 - s.a)) >> 8;
                    p.b = (s.b * s.a + p.b * (255 - s.a)) >> 8;
                };
                blend(glass[i]);
                blend(peek[i]); // PEEK applies the shift even at alpha 0/255.
                expected[i] = p;
            }
        refresh_part_sheet(&manager, left, top, left + 32, top + 24);
        flush_sheet_damage_queue_now(&manager);
        for (unsigned step = 0; g_sheet_frame.active && step < 10000; ++step)
        {
            queue_worker = true;
            g2d_service();
            queue_worker = false;
            flush_sheet_damage_queue_now(&manager);
        }
        assert(!g_sheet_frame.active && !g_sheet_damage_queue.pending);
        assert(!std::memcmp(composition.data(), expected.data(), expected.size() * sizeof(SHEET_BUFFER)));
    }
    record_surface_descriptions = false;
    unsigned full_sized = 0;
    uint64_t source_bytes = 0;
    for (const auto &desc : surface_descriptions)
        if (desc.width >= width && desc.height >= height)
            ++full_sized;
        else
            source_bytes += desc.stride_bytes * desc.height;
    assert(full_sized == 1); // Only the persistent destination; never a full-screen Peek source.
    assert(source_bytes <= 3ULL * 64 * 64 * 4);
    std::printf("Full HD Peek: 32x24 damage uses %llu source bytes, exact offset/stride/endpoint pixels PASS\n",
                static_cast<unsigned long long>(source_bytes));
    queue_worker = true;
    graphics_worker = false;
    assert(g_managed_compositor.close() == G2D_OK);
    device.remove();
}

static void test_opaque_cover_and_pending_spans()
{
    constexpr uint32_t width = 320, height = 240;
    for (unsigned variant = 0; variant < 4; ++variant)
    {
        const bool border = variant != 0, use_peek = variant >= 2, fail_source = variant == 3;
        std::vector<SHEET_BUFFER> background(width * height, {31, 53, 79, 255});
        std::vector<SHEET_BUFFER> middle(width * height, {101, 37, 193, 127});
        std::vector<SHEET_BUFFER> top(width * height, {73, 151, 29, 255});
        std::vector<SHEET_BUFFER> composition(width * height, {9, 8, 7, 6}), expected = composition;
        std::vector<SHEET_BUFFER> peek(width * height, {101, 77, 13, 129});
        std::vector<uint8_t> signs(width * height);
        for (size_t i = 0; i < peek.size(); ++i) peek[i].a = std::array<uint8_t, 3>{0, 128, 255}[i % 3];
        if (border)
            for (uint32_t y = 0; y < height; ++y)
                for (uint32_t x = 0; x < width; ++x)
                    if (x < 32 || y < 32 || x >= width - 32 || y >= height - 32 || (x == 96 && y == 96))
                        top[y * width + x].a = (x + y) % 3 ? 127 : 0;
        for (size_t i = 0; i < expected.size(); ++i)
        {
            auto p = background[i];
            for (auto source : {middle[i], top[i]})
            {
                if (source.a == 255) p = source;
                else if (source.a)
                {
                    p.r = (source.r * source.a + p.r * (255 - source.a)) >> 8;
                    p.g = (source.g * source.a + p.g * (255 - source.a)) >> 8;
                    p.b = (source.b * source.a + p.b * (255 - source.a)) >> 8;
                }
            }
            if (use_peek && top[i].a != 255)
            {
                const auto source = peek[i];
                p.r = (source.r * source.a + p.r * (255 - source.a)) >> 8;
                p.g = (source.g * source.a + p.g * (255 - source.a)) >> 8;
                p.b = (source.b * source.a + p.b * (255 - source.a)) >> 8;
            }
            expected[i] = p;
        }
        framebuffer.assign(width * height, {0xdd, 0xdd, 0xdd, 0xdd});
        SHEET first{nullptr, background.data(), width, height, FixedSheetType, 0, 0, nullptr};
        SHEET second{&first, middle.data(), width, height, 1, 0, 0, nullptr};
        SHEET third{&second, top.data(), width, height, 1, 0, 0, nullptr};
        first.next = &second;
        second.next = &third;
        FrameBufferConfig config{framebuffer.data(), width, PixelFormat::kRGBR};
        SHEET_INFO manager{&first, composition.data(), width, height,
                            {peek.data(), signs.data(), use_peek}, &config, 3};
        GraphicsDelayedDevice device;
        device.install();
        graphics_worker = true;
        queue_worker = false;
        presented.clear();
        uint32_t recorded_batches = 0;
        uint64_t drawn_pixels = 0;
        const auto sleeps_before = queue_sleeps;
        auto advance = [&] {
            queue_worker = true;
            bool progress{};
            g2d_service_step(&progress);
            if (device.batches != recorded_batches)
            {
                assert(device.batches == recorded_batches + 1);
                recorded_batches = device.batches;
                for (uint32_t i = 0; i < device.count; ++i)
                    if (device.commands[i].type != G2D_OP_FILL &&
                        !(device.commands[i].type == G2D_OP_COMPOSITE &&
                          device.commands[i].mode == G2D_BLEND_LEGACY_PEEK))
                        drawn_pixels += uint64_t(device.commands[i].rect.width) * device.commands[i].rect.height;
            }
            queue_worker = false;
            flush_sheet_damage_queue_now(&manager);
        };
        fail_partial_source = fail_source;
        partial_source_failures = 0;
        measured_frames.clear();
        refresh_part_sheet(&manager, 0, 0, width, height);
        flush_sheet_damage_queue_now(&manager);
        if (fail_source)
        {
            for (unsigned i = 0; sheet_cpu_work_pending() && i < 1000; ++i)
                flush_sheet_damage_queue_now(&manager);
            assert(partial_source_failures == 1 && !device.batches && !g_sheet_frame.active);
        }
        else
        {
            for (unsigned i = 0; i < 20; ++i) advance();
            assert(device.active && presented.empty() && g_sheet_frame.active);
            assert(measured_frames.empty()); // An unfinished composition cannot be timed as a displayed frame.
            assert(queue_sleeps == sleeps_before);
            device.complete = true;
            for (unsigned i = 0; g_sheet_frame.active && i < 10000; ++i) advance();
        }
        assert(!g_sheet_frame.active && !g_sheet_damage_queue.pending && presented.size() == 1);
        assert(measured_frames.size() == 1 && measured_frames[0].full && !measured_frames[0].failed);
        assert(measured_frames[0].request.full_requests == 1 && measured_frames[0].width == width &&
               measured_frames[0].height == height);
        assert(!std::memcmp(composition.data(), expected.data(), expected.size() * sizeof(SHEET_BUFFER)));
        assert(drawn_pixels < 3ULL * width * height * 3 / 4);
        if (!border) assert(drawn_pixels == uint64_t(width) * height && device.executed == 2);
        std::printf("Desktop opaque cover: border=%u peek=%u source_failure=%u native layer pixels=%llu instead of %u, "
                    "pending exact pixels PASS\n",
                    border, use_peek, fail_source, static_cast<unsigned long long>(drawn_pixels), 3 * width * height);
        queue_worker = true;
        graphics_worker = false;
        assert(g_managed_compositor.close() == G2D_OK);
        device.remove();
    }
}

static void test_cpu_and_gpu_composition_transitions()
{
    constexpr uint32_t width = 160, height = 160;
    std::vector<SHEET_BUFFER> background(width * height, {30, 60, 90, 255});
    std::vector<SHEET_BUFFER> composition(width * height, {9, 8, 7, 6});
    framebuffer.assign(width * height, {0xdd, 0xdd, 0xdd, 0xdd});
    SHEET bottom = {nullptr, background.data(), width, height, FixedSheetType, 0, 0, nullptr};
    FrameBufferConfig config{framebuffer.data(), width, PixelFormat::kRGBR};
    SHEET_INFO manager{&bottom, composition.data(), width, height, {}, &config, 0};
    GraphicsDelayedDevice device;
    device.install();
    graphics_worker = true;
    queue_worker = false;
    small_compose_policy = true;
    for (bool small : {false, true, false, true})
    {
        const auto batches_before = device.batches;
        const int right = small ? 90 : int(width), lower = small ? 90 : int(height);
        for (int y = 5; y < lower; ++y)
            for (int x = 7; x < right; ++x)
                background[y * width + x].r += 11;
        presented.clear();
        refresh_part_sheet(&manager, 7, 5, right, lower);
        flush_sheet_damage_queue_now(&manager);
        if (small)
            assert(!g_sheet_frame.active && device.batches == batches_before);
        else
        {
            assert(g_sheet_frame.active && presented.empty());
            device.complete = true;
            for (unsigned i = 0; g_sheet_frame.active && i < 1000; ++i)
            {
                queue_worker = true;
                g2d_service();
                queue_worker = false;
                flush_sheet_damage_queue_now(&manager);
            }
            assert(!g_sheet_frame.active && device.batches > batches_before);
        }
        assert(presented.size() == 1);
        for (int y = 5; y < lower; ++y)
            for (int x = 7; x < right; ++x)
            {
                const size_t i = size_t(y) * width + x;
                assert(!std::memcmp(&composition[i], &background[i], sizeof(SHEET_BUFFER)));
                assert(!std::memcmp(&framebuffer[i], &background[i], sizeof(SHEET_BUFFER)));
            }
    }
    small_compose_policy = false;
    queue_worker = true;
    graphics_worker = false;
    assert(g_managed_compositor.close() == G2D_OK);
    device.remove();
}

static void test_pending_gpu_frame_retains_capture_and_publication()
{
    constexpr uint32_t width = 96, height = 64;
    framebuffer.assign(width * height, {0xdd, 0xdd, 0xdd, 0xdd});
    std::vector<SHEET_BUFFER> source(width * height, {16, 32, 48, 255});
    std::vector<SHEET_BUFFER> composition(width * height), capture(width * height);
    FrameBufferConfig config = {framebuffer.data(), width, PixelFormat::kRGBR};
    SHEET sheet = {nullptr, source.data(), width, height, FixedSheetType, 0, 0, nullptr};
    SHEET_INFO manager = {&sheet, composition.data(), width, height, {}, &config, 0};
    GraphicsDelayedDevice device;
    device.install();
    graphics_worker = true;
    queue_worker = false; // The product input worker cannot execute device callbacks.
    presented.clear();
    const auto sleeps_before = queue_sleeps;
    refresh_part_sheet(&manager, 2, 2, 10, 10);
    refresh_part_sheet(&manager, 80, 48, 88, 56);
    flush_sheet_damage_queue_now(&manager);
    assert(g_sheet_frame.active && g_sheet_compose.active && presented.empty());
    // A CPU recording budget can expire before any GPU work is submitted.
    // The outer worker must service input, then resume without an idle sleep.
    assert(sheet_cpu_work_pending() && !device.batches);
    assert(!copy_screen_snapshot(&manager, capture.data(), capture.size()));

    // Input/application work may publish newer damage while the private old
    // snapshot is pending. A foreign forced flush must not replace its bytes.
    for (int y = 2; y < 10; ++y)
        for (int x = 2; x < 10; ++x) source[y * width + x] = {99, 88, 77, 255};
    refresh_part_sheet(&manager, 2, 2, 10, 10);
    graphics_worker = false;
    flush_sheet_damage_queue_now(&manager);
    graphics_worker = true;
    for (unsigned i = 0; i < 20; ++i)
    {
        queue_worker = true;
        g2d_service();
        queue_worker = false;
        flush_sheet_damage_queue_now(&manager);
        assert(g_sheet_frame.active && presented.empty() && framebuffer[2 * width + 2].r == 0xdd);
    }
    assert(device.active && device.batches == 1 && queue_sleeps == sleeps_before);
    device.complete = true;
    for (unsigned i = 0; g_sheet_frame.active && i < 200; ++i)
    {
        queue_worker = true;
        g2d_service();
        queue_worker = false;
        flush_sheet_damage_queue_now(&manager);
    }
    assert(!g_sheet_frame.active && !SheetIsRefreshing && presented.size() == 2);
    assert(framebuffer[2 * width + 2].r == 16 && framebuffer[48 * width + 80].r == 16);
    assert(framebuffer[30 * width + 40].r == 0xdd && g_sheet_damage_queue.pending);
    assert(copy_screen_snapshot(&manager, capture.data(), capture.size()));
    assert(capture[2 * width + 2].r == 16);
    flush_sheet_damage_queue_now(&manager);
    for (unsigned i = 0; g_sheet_frame.active && i < 200; ++i)
    {
        queue_worker = true;
        g2d_service();
        queue_worker = false;
        flush_sheet_damage_queue_now(&manager);
    }
    assert(!g_sheet_frame.active && !g_sheet_damage_queue.pending && presented.size() == 3);
    assert(framebuffer[2 * width + 2].r == 99 && queue_sleeps == sleeps_before);
    queue_worker = true;
    graphics_worker = false;
    assert(g_managed_compositor.close() == G2D_OK);
    device.remove();
}

static void test_cpu_rectangles_return_to_input_before_publication()
{
    constexpr unsigned width = 512, height = 64, rectangles = 20;
    std::vector<SHEET_BUFFER> source(width * height, {33, 66, 99, 255});
    std::vector<SHEET_BUFFER> composition(width * height, {7, 8, 9, 10});
    framebuffer.assign(width * height, {0xdd, 0xdd, 0xdd, 0xdd});
    SHEET sheet{nullptr, source.data(), width, height, FixedSheetType, 0, 0, nullptr};
    FrameBufferConfig config{framebuffer.data(), width, PixelFormat::kRGBR};
    SHEET_INFO manager{&sheet, composition.data(), width, height, {}, &config, 1};
    graphics_worker = true;
    small_compose_policy = true;
    presented.clear();
    for (unsigned i = 0; i < rectangles; ++i)
        refresh_part_sheet(&manager, 2 + i * 24, 2, 10 + i * 24, 10);
    unsigned input_turns = 0;
    do
    {
        flush_sheet_damage_queue_now(&manager);
        if (g_sheet_frame.active)
        {
            assert(sheet_cpu_work_pending() && presented.empty());
            assert(g_sheet_frame.next == int(input_turns + 1));
            assert(!spin_depth && !lifetime_depth && irq_enabled);
            ++input_turns; // Input can run at this actual continuation boundary.
        }
        assert(input_turns < rectangles);
    } while (g_sheet_frame.active);
    assert(input_turns == rectangles - 1 && presented.size() == rectangles);
    assert(!sheet_cpu_work_pending());
    for (unsigned y = 0; y < height; ++y)
        for (unsigned x = 0; x < width; ++x)
        {
            bool touched = y >= 2 && y < 10 && x >= 2 && x < 10 + (rectangles - 1) * 24 && (x - 2) % 24 < 8;
            assert(framebuffer[y * width + x].r == (touched ? 33 : 0xdd));
        }
    small_compose_policy = false;
    graphics_worker = false;
    puts("PASS 20 CPU damage rectangles: 19 input turns, one complete publication, exact pixels");
}

int main()
{
    manager_lock = &g_sheet_manager_lock;
    generation = &g_sheet_generation;
    constexpr uint32_t width = 1280, height = 768;
    framebuffer.assign(width * height, {0xdd, 0xdd, 0xdd, 0xdd});
    std::vector<SHEET_BUFFER> source(width * height, {16, 32, 48, 255});
    std::vector<SHEET_BUFFER> composition(width * height);
    FrameBufferConfig config = {framebuffer.data(), width, PixelFormat::kRGBR};
    SHEET sheet = {nullptr, source.data(), width, height, FixedSheetType, 0, 0, nullptr};
    SHEET_INFO manager = {&sheet, composition.data(), width, height, {}, &config, 0};

    // Distant cursor and window damage must stay separate through presentation.
    refresh_part_sheet(&manager, 8, 8, 24, 24);
    refresh_part_sheet(&manager, 1256, 744, 1272, 760);
    flush_sheet_damage_queue_now(&manager);
    assert(presented.size() == 2 && g_sheet_damage_stats.flushed_pixels == 512);
    assert(framebuffer[8 * width + 8].r == 16);
    assert(framebuffer[744 * width + 1256].g == 32);
    assert(framebuffer[400 * width + 500].r == 0xdd);
    unsigned warm_allocations = allocations;
    assert(warm_allocations == 2);
    refresh_part_sheet(&manager, 8, 8, 24, 24);
    flush_sheet_damage_queue_now(&manager);
    assert(allocations == warm_allocations && presented.size() == 3);

    // Intersecting thin rectangles must not expand into a large bounding box.
    SheetDamageRect vertical = {100, 100, 101, 700}, horizontal = {100, 100, 1100, 101};
    assert(!sheet_damage_should_merge(&vertical, &horizontal));
    SheetDamageRect adjacent = {24, 8, 40, 24};
    SheetDamageRect original = {8, 8, 24, 24};
    assert(sheet_damage_should_merge(&original, &adjacent));

    // A single intervening mutation is retried and publishes the fresh capture.
    source[10 * width + 10] = {77, 88, 99, 255};
    injected_mutations = 1;
    refresh_part_sheet(&manager, 8, 8, 24, 24);
    flush_sheet_damage_queue_now(&manager);
    assert(framebuffer[10 * width + 10].r == 77 && presented.size() == 4);

    // Repeated invalidation preserves both the previous frame and pending damage.
    source[10 * width + 10] = {111, 112, 113, 255};
    injected_mutations = 100;
    refresh_part_sheet(&manager, 8, 8, 24, 24);
    flush_sheet_damage_queue_now(&manager);
    assert(framebuffer[10 * width + 10].r == 77 && presented.size() == 4);
    assert(g_sheet_damage_queue.pending && !SheetIsRefreshing);
    injected_mutations = 0;
    flush_sheet_damage_queue_now(&manager);
    assert(framebuffer[10 * width + 10].r == 111 && presented.size() == 5);
    assert(!g_sheet_damage_queue.pending && allocations == warm_allocations);

    // Allocation failure must retain pending damage and recover on the next frame.
    fail_allocation = true;
    refresh_part_sheet(&manager, 100, 100, 228, 228);
    flush_sheet_damage_queue_now(&manager);
    assert(presented.size() == 5 && g_sheet_damage_queue.pending);
    assert(framebuffer[100 * width + 100].r == 0xdd);
    fail_allocation = false;
    flush_sheet_damage_queue_now(&manager);
    assert(presented.size() == 6 && !g_sheet_damage_queue.pending);
    assert(framebuffer[100 * width + 100].r == 16);
    assert(spin_depth == 0 && !SheetIsRefreshing && !SheetIsCreating);
    // A writer requests a new frame after every manager-lock chunk. The
    // production capture's preemptible lifetime gate delays those commits,
    // lets this frame finish, then permits the fresh pixels on the next frame.
    unsigned writer_attempts = 0, committed_writes = 0;
    std::function<void()> writer_attempt;
    writer_attempt = [&] {
        ++writer_attempts;
        assert(lifetime_depth != 0 && !spin_depth && irq_enabled);
        deferred_window_writer = [&] {
            assert(!lifetime_depth && !spin_depth && irq_enabled);
            lock_sheet_manager();
            for (auto &pixel : source) pixel = {222, 223, 224, 255};
            sheet_manager_note_mutation();
            unlock_sheet_manager();
            ++committed_writes;
        };
        after_copy_unlock = writer_attempt;
    };
    after_copy_unlock = writer_attempt;
    refresh_sheet(&manager);
    flush_sheet_damage_queue_now(&manager);
    after_copy_unlock = {};
    assert(writer_attempts > 2 && committed_writes == 1 && !deferred_window_writer);
    assert(presented.size() == 7 && !g_sheet_damage_queue.pending);
    assert(framebuffer[400 * width + 500].r == 16 && source[400 * width + 500].r == 222);
    assert(framebuffer[10 * width + 10].r == 111);
    refresh_sheet(&manager);
    flush_sheet_damage_queue_now(&manager);
    assert(presented.size() == 8 && framebuffer[400 * width + 500].r == 222);
    assert(framebuffer[10 * width + 10].r == 222 && !g_sheet_damage_queue.pending);
    assert(!lifetime_depth && irq_enabled);

    test_independent_cursor_snapshot();
    test_chunked_snapshot_and_reclamation();
    test_legacy_composition_pixels();
    test_cpu_rectangles_return_to_input_before_publication();
    test_peek_rectangles_and_pending_batches();
    test_small_peek_view_on_full_hd_screen();
    test_cpu_and_gpu_composition_transitions();
    test_opaque_cover_and_pending_spans();
    test_pending_gpu_frame_retains_capture_and_publication();
    std::free(g_compose_entries);
    std::free(g_compose_pixels);
    std::puts("distant_damage=512_pixels storage_reuse=passed stale_capture=passed allocation_retry=passed bounded_64KiB_capture=passed detach_reclamation=passed continuous_writer_progress=passed");
}
