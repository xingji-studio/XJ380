#include "graphics_delayed_device.h"
#include <array>
#include <cassert>
#include <cstdio>
#include <graphics/managed_compositor.h>
#include <vector>

namespace {
bool     locked, executor;
uint64_t clock_ns = 1;
unsigned sleeps;
unsigned productive_steps, waiting_steps;
} // namespace
G2DStatus g2d_service_step(bool *progress);
bool      g2d_platform_can_run()
{
    return !locked;
}
bool g2d_platform_is_worker()
{
    return executor;
}
void g2d_state_lock()
{
    assert(!locked);
    locked = true;
}
void g2d_state_unlock()
{
    assert(locked);
    locked = false;
}
uint64_t g2d_platform_now()
{
    return clock_ns;
}
void g2d_platform_sleep(uint64_t ns)
{
    ++sleeps;
    clock_ns += ns;
}
void g2d_platform_notify_worker()
{
    assert(!locked);
}

G2DStatus g2d_platform_start_worker()
{
    return G2D_OK;
}

static void service()
{
    executor      = true;
    bool progress = false;
    g2d_service_step(&progress);
    if (progress)
        ++productive_steps;
    else
        ++waiting_steps;
    executor = false;
}

static void resumable_layers_and_command_cap(uint64_t capabilities, bool fail_readback)
{
    GraphicsDelayedDevice device;
    device.install(capabilities);
    device.fail_download = fail_readback;
    gpu::ManagedCompositor                  compositor;
    constexpr unsigned                      width = 47, height = 31;
    std::array<uint8_t, width * height * 4> actual{}, expected{};
    actual.fill(0x73);
    expected               = actual;
    const auto     initial = actual;
    G2DSurfaceView canvas{}, reference{};
    assert(g2d_view_init_packed(&canvas, actual.data(), width, height, G2D_RGBA8888, G2D_ACCESS_READ_WRITE) == G2D_OK);
    assert(g2d_view_init_packed(&reference, expected.data(), width, height, G2D_RGBA8888, G2D_ACCESS_READ_WRITE) ==
           G2D_OK);
    std::array<std::vector<uint8_t>, 40> storage;
    std::array<G2DSurfaceView, 40>       sources{};
    for (unsigned i = 0; i < sources.size(); ++i)
    {
        storage[i].resize(17 * 13 * 4);
        for (unsigned b = 0; b < storage[i].size(); ++b)
            storage[i][b] = uint8_t(b * 17 + i * 31);
        assert(g2d_view_init_packed(&sources[i], storage[i].data(), 17, 13, G2D_RGBA8888, G2D_ACCESS_READ) == G2D_OK);
    }
    const G2DRect full{0, 0, width, height}, layer{-1, -2, 19, 16};
    assert(compositor.begin_async(width, height) == G2D_OK);
    assert(compositor.begin_async(width, height) == G2D_BUSY);
    assert(compositor.fill(full, {1, 7, 11, 0}) == G2D_OK);
    assert(g2d_fill_rect(&reference, &full, {1, 7, 11, 0}) == G2D_OK);
    unsigned pending_count = 0, input_turns = 0;
    auto     record = [&](auto operation) {
        for (unsigned retry = 0; retry < 20000; ++retry)
        {
            const auto before = sleeps;
            G2DStatus  status = operation();
            assert(sleeps == before);
            if (status != G2D_PENDING)
            {
                assert(status == G2D_OK);
                return;
            }
            ++pending_count;
            ++input_turns;             // The caller is free to dispatch ordered input here.
            assert(actual == initial); // No capability/pool prefix is published.
            G2DQueueStats stats{};
            assert(g2d_queue_stats(&stats) == G2D_OK && stats.queued_batches <= 1);
            device.complete = pending_count % 3 == 0;
            service();
        }
        assert(false && "continuation failed to make progress");
    };
    for (unsigned i = 0; i < sources.size(); ++i)
    {
        int      x = int(i * 7 % width) - 3, y = int(i * 5 % height) - 2;
        unsigned mode = i % 4;
        record([&] { return compositor.composite(x, y, sources[i], layer, mode); });
        assert(g2d_composite(&reference, x, y, &sources[i], &layer, mode) == G2D_OK);
    }
    for (unsigned i = 0; i < 180; ++i)
    {
        const G2DRect area{int(i % 17), int(i % 13), 1, 1};
        record([&] { return compositor.composite(i % width, i % height, sources[0], area, G2D_BLEND_LEGACY_PEEK); });
        assert(g2d_composite(&reference, i % width, i % height, &sources[0], &area, G2D_BLEND_LEGACY_PEEK) == G2D_OK);
    }
    // Borrowed input can change after recording without changing accepted work.
    for (auto &pixels : storage)
        std::fill(pixels.begin(), pixels.end(), 0);
    record([&] { return compositor.finish(canvas, full); });
    assert(actual == expected && pending_count && input_turns == pending_count && !sleeps);
    assert(productive_steps && waiting_steps);
    auto stats = compositor.stats();
    assert(stats.frames == 1 && stats.batches > 1);
    if (fail_readback)
        assert(device.quiesces && stats.cpu_commands);
    else
        assert(stats.gpu_commands);
    assert(compositor.close() == G2D_OK);
    device.remove();
}

static void split_window_retry(uint32_t format, uint32_t mode, bool hole, bool fail_readback)
{
    GraphicsDelayedDevice device;
    device.install(G2D_CAP_FILL | G2D_CAP_BLIT | G2D_CAP_COMPOSITE);
    device.fail_download = fail_readback;
    gpu::ManagedCompositor compositor;
    constexpr uint32_t     width = 128, height = 112, sw = 96, sh = 80;
    std::vector<uint8_t>   actual(width * height * 4, 0x73), expected = actual, pixels(sw * sh * 4);
    for (uint32_t y = 0; y < sh; ++y)
        for (uint32_t x = 0; x < sw; ++x)
        {
            auto *p = pixels.data() + (y * sw + x) * 4;
            p[0]    = uint8_t(x * 19);
            p[1]    = uint8_t(y * 31);
            p[2]    = 137;
            p[3]    = !x || x + 1 == sw || !y || y + 1 == sh ? 0 : y < 12 ? 113 : 255;
        }
    if (hole) pixels[(sh / 2 * sw + sw / 2) * 4 + 3] = 0;
    G2DSurfaceView canvas{}, reference{}, source{};
    assert(g2d_view_init_packed(&canvas, actual.data(), width, height, G2D_RGBA8888, G2D_ACCESS_READ_WRITE) == G2D_OK);
    assert(g2d_view_init_packed(&reference, expected.data(), width, height, G2D_RGBA8888, G2D_ACCESS_READ_WRITE) ==
           G2D_OK);
    assert(g2d_view_init_packed(&source, pixels.data(), sw, sh, format, G2D_ACCESS_READ) == G2D_OK);
    const auto    untouched = actual;
    const G2DRect full{0, 0, width, height}, clip{-3, -2, sw + 4, sh + 3};
    assert(compositor.begin_async(width, height, true) == G2D_OK);
    // A five-region expansion will not fit. No border prefix may be recorded
    // before PENDING; retrying it would visibly blend alpha twice.
    for (unsigned i = 0; i < G2D_MAX_COMMANDS - 1; ++i)
    {
        const G2DColor color{uint8_t(i), 57, 139, 123};
        assert(compositor.fill(full, color) == G2D_OK);
        assert(g2d_fill_rect(&reference, &full, color) == G2D_OK);
    }
    unsigned pending = 0;
    auto     record  = [&](auto operation) {
        for (unsigned i = 0; i < 30000; ++i)
        {
            const auto before = sleeps;
            const auto result = operation();
            assert(sleeps == before);
            if (result != G2D_PENDING)
            {
                assert(result == G2D_OK);
                return;
            }
            ++pending;
            device.complete = pending % 3 == 0;
            assert(actual == untouched); // No partial scene publication.
            service();
        }
        assert(false && "split frame did not retire");
    };
    record([&] { return compositor.composite(-5, 11, source, clip, mode); });
    assert(g2d_composite(&reference, -5, 11, &source, &clip, mode) == G2D_OK);
    std::fill(pixels.begin(), pixels.end(), 0); // No borrowed CPU snapshot survives recording.
    record([&] { return compositor.finish(canvas, full); });
    const auto stats = compositor.stats();
    assert(actual == expected && pending);
    if (mode == G2D_BLEND_LEGACY_SHEET && !hole)
    {
        assert(stats.split_rectangles == 1 && stats.split_copy_pixels >= 4096);
        assert(stats.split_blend_pixels < stats.split_copy_pixels);
        printf("split format=%u failure=%u groups=%llu/%llu cpu=%llu quiesces=%u\n", format, unsigned(fail_readback),
               (unsigned long long)stats.copy_groups, (unsigned long long)stats.blend_groups,
               (unsigned long long)stats.cpu_commands, device.quiesces); fflush(stdout);
        if (!fail_readback) assert(stats.copy_groups >= 2 && stats.blend_groups == 1);
        else assert(device.quiesces && stats.cpu_commands);
    }
    else
        assert(stats.split_rectangles == 0);
    assert(compositor.close() == G2D_OK);
    device.remove();
}

int main()
{
    split_window_retry(G2D_RGBA8888, G2D_BLEND_LEGACY_SHEET, false, false);
    split_window_retry(G2D_BGRA8888, G2D_BLEND_LEGACY_SHEET, false, false);
    split_window_retry(G2D_RGBA8888, G2D_BLEND_LEGACY_SHEET, true, false);
    split_window_retry(G2D_RGBA8888, G2D_BLEND_SOURCE_OVER, false, false);
    split_window_retry(G2D_RGBA8888, G2D_BLEND_LEGACY_SHEET, false, true);
    resumable_layers_and_command_cap(G2D_CAP_FILL | G2D_CAP_BLIT | G2D_CAP_COMPOSITE, false);
    resumable_layers_and_command_cap(G2D_CAP_FILL | G2D_CAP_BLIT, false);
    resumable_layers_and_command_cap(G2D_CAP_FILL | G2D_CAP_BLIT | G2D_CAP_COMPOSITE, true);
    std::puts("Resumable composition: pending fences, source/command caps, capability boundaries, exact pixels and "
              "fault replay PASS");
}
