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

int main()
{
    resumable_layers_and_command_cap(G2D_CAP_FILL | G2D_CAP_BLIT | G2D_CAP_COMPOSITE, false);
    resumable_layers_and_command_cap(G2D_CAP_FILL | G2D_CAP_BLIT, false);
    resumable_layers_and_command_cap(G2D_CAP_FILL | G2D_CAP_BLIT | G2D_CAP_COMPOSITE, true);
    std::puts("Resumable composition: pending fences, source/command caps, capability boundaries, exact pixels and "
              "fault replay PASS");
}
