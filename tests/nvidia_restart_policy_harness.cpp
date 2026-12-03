#include <cassert>
#include <cstdint>
#include <cstdio>

#include <graphics/accel2d.h>

#include "output.inc"

namespace {
uint32_t launches, registrations, displays, refreshes, recoveries;
bool worker_live, channels_retired, can_open, scheduled;
G2DStatus result, registration, display;

namespace gpu::nvidia {
struct NvidiaCopyBackend
{
    bool can_restart() const { assert(!worker_live); return can_open && channels_retired; }
    bool retired() const { assert(!worker_live); return channels_retired; }
    bool native_display() const { assert(!worker_live); return true; }
    G2DStatus install() { assert(!worker_live); ++registrations; return registration; }
    G2DStatus install_display() { assert(!worker_live); ++displays; return display; }
} backend;

bool start_display_restart()
{
    assert(backend.can_restart());
    ++launches;
    worker_live = scheduled;
    return scheduled;
}

G2DStatus display_restart_status() { return worker_live ? G2D_PENDING : result; }
} // namespace gpu::nvidia

struct
{
    bool nvidia_restart_pending, renderer_stopped, cpu_visible, cpu_rebuild_pending, registered;
    bool composed_announced;
    uint32_t restart_attempts;
    uint64_t retry_after, framebuffer_generation, overlay_generation;
    Output output;
    void *renderer;
    struct { uint32_t horizontal_resolution, vertical_resolution; } mirror;
} state;

bool nvidia_paint_enabled, live_paint_enabled;
const void *sht_img;

void write_serial_fmt(const char *, ...) {}
void graphics_diagnostics_printf(const char *, ...) {}
void refresh_part_sheet(const void *, uint32_t x, uint32_t y, uint32_t width, uint32_t height)
{
    assert(state.output == Output::Accelerated && nvidia_paint_enabled && live_paint_enabled);
    assert(!x && !y && width == 1024 && height == 768);
    ++refreshes;
}
void begin_recovery()
{
    ++recoveries;
    state.output = Output::Recovering;
}

#include "nvidia_restart.inc"

constexpr uint64_t kInitialDelay = 2000000000;
void reset()
{
    launches = registrations = displays = refreshes = recoveries = 0;
    worker_live = nvidia_paint_enabled = live_paint_enabled = false;
    can_open = channels_retired = scheduled = true;
    result = registration = display = G2D_OK;
    state = {false, true, true, false, false, true, 0, 0, 42, 12, Output::FirmwareCpu,
             &gpu::nvidia::backend, {1024, 768}};
    sht_img = &state;
}

void start_after_first_visible_cpu_frame()
{
    constexpr uint64_t now = 700;
    state.renderer_stopped = false;
    service_nvidia_restart(now);
    state.renderer_stopped = true;
    state.cpu_visible = false;
    service_nvidia_restart(now);
    state.cpu_visible = state.cpu_rebuild_pending = true;
    service_nvidia_restart(now);
    assert(!launches && !state.retry_after);
    state.cpu_rebuild_pending = false;
    service_nvidia_restart(now);
    service_nvidia_restart(now + kInitialDelay - 1);
    assert(!launches && state.retry_after == now + kInitialDelay);
    service_nvidia_restart(now + kInitialDelay);
    assert(launches == 1 && worker_live && state.nvidia_restart_pending && !state.renderer_stopped);
}
} // namespace

int main()
{
    reset();
    start_after_first_visible_cpu_frame();
    service_nvidia_restart(2 * kInitialDelay);
    assert(!registrations && !displays && state.output == Output::FirmwareCpu);
    worker_live = channels_retired = false;
    registration = G2D_BUSY;
    service_nvidia_restart(2 * kInitialDelay + 1);
    assert(registrations == 1 && !displays && !state.registered);
    registration = G2D_OK;
    display = G2D_BUSY;
    service_nvidia_restart(2 * kInitialDelay + 2);
    assert(registrations == 2 && displays == 1 && state.registered);
    assert(state.output == Output::FirmwareCpu && !nvidia_paint_enabled && !live_paint_enabled && !refreshes);
    display = G2D_OK;
    service_nvidia_restart(2 * kInitialDelay + 3);
    assert(registrations == 2 && displays == 2 && refreshes == 1 && !recoveries);
    assert(state.output == Output::Accelerated && !state.composed_announced && !state.nvidia_restart_pending);
    assert(state.framebuffer_generation == UINT64_MAX && state.overlay_generation == UINT64_MAX);

    reset();
    start_after_first_visible_cpu_frame();
    worker_live = channels_retired = false;
    result = G2D_TIMED_OUT;
    service_nvidia_restart(2 * kInitialDelay);
    assert(!registrations && !state.renderer_stopped && !state.nvidia_restart_pending);
    service_nvidia_restart(100 * kInitialDelay);
    assert(launches == 1 && state.output == Output::FirmwareCpu && !refreshes);

    reset();
    start_after_first_visible_cpu_frame();
    worker_live = false;
    display = G2D_DEVICE_LOST;
    service_nvidia_restart(2 * kInitialDelay);
    assert(registrations == 1 && displays == 1 && recoveries == 1);
    assert(state.output == Output::Recovering && !state.nvidia_restart_pending && !refreshes);
    puts("PASS NVIDIA restart policy waits for old retirement and a visible CPU frame, then registers each owner once");
}
