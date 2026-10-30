#include <cassert>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <cstdio>
#include <vector>

struct SHEET_BUFFER { uint8_t r, g, b, a; };
struct SHEET
{
    SHEET *front;
    void *buffer;
    uint32_t width, height, type;
    int bx, by;
    SHEET *next;
};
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
};
struct SheetDamageStats
{
    uint64_t queued_rects, merged_rects, flushed_rects, flushed_pixels, last_flush_ns, max_flush_ns;
    uint8_t max_queue_depth;
};
struct spin_t { bool held; };
#define SPIN_INIT {false}
static unsigned spin_depth, allocations, injected_mutations;
static bool fail_allocation;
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
    assert(!lock->held && spin_depth == 0);
    lock->held = true;
    ++spin_depth;
}

static void spin_unlock(spin_t *lock)
{
    assert(lock->held && spin_depth == 1);
    lock->held = false;
    --spin_depth;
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
    assert(spin_depth == 0);
    std::free(buffer);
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
static void graphics_animation_tick(uint64_t) { assert(spin_depth == 0); }
static void graphics_highlight_tick(uint64_t) { assert(spin_depth == 0); }
static void graphics_highlight_compose(SHEET_BUFFER *, int, int, int, int) { assert(spin_depth == 0); }
static void fbdev_present_kernel_region(uint32_t x1, uint32_t y1, uint32_t x2, uint32_t y2)
{
    assert(spin_depth == 0);
    presented.push_back({int(x1), int(y1), int(x2), int(y2)});
}
static void serial_redraw_screen_overlay_part(int, int, int, int) { assert(false); }
static void refresh_part_sheet(SHEET_INFO *, int, int, int, int);
#define malloc test_malloc
#define free test_free
#include <sheet_damage_production.inc>
#undef malloc
#undef free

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
    SHEET_INFO manager = {&sheet, composition.data(), width, height, {}, &config};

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
    std::free(g_compose_entries);
    std::free(g_compose_pixels);
    std::puts("distant_damage=512_pixels storage_reuse=passed stale_capture=passed allocation_retry=passed");
}
