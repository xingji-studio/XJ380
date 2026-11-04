#include <atomic>
#include <thread>
#include <vector>
#include <xtext.h>
#include "../graphics/window/paint.cpp"
#undef malloc
#undef calloc
#undef free

thread_local unsigned spin_depth;
static Process process{0}, other_process{0};
static Task main_task{&process, 0};
static thread_local Task *current_task = &main_task;
static std::mutex sheet_mutex, lifetime_mutex;
static std::atomic<unsigned> allocations{0}, outstanding{0}, allocation_barrier{0};
static bool fail_allocation;
static std::atomic<bool> synchronize_allocations{false};
static unsigned refreshes, mutations;
static XWM_INFO manager{};
XWM_INFO *xwmii = &manager;
static SHEET_INFO screen;
SHEET_INFO *sht_img = &screen;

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
    return window_paint_control(commit ? XPAINT_COMMIT : XPAINT_CANCEL, window_id, token, 0);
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
    test_free(source.buffer);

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
    test_free(source.buffer);
    assert(outstanding == 0);
}
