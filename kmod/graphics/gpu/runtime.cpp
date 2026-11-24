#include <fbdev.h>
#include <fs/vfs/vfs.h>
#include <graphics/accel2d_display.h>
#include <graphics/diagnostic_log.h>
#include <graphics/gpu_runtime.h>
#include <graphics/perf.h>
#include <graphics/sheet.h>
#include <mm/hhdm.h>
#include <serial_overlay.h>

#include "cursor_handoff.h"
#include "intel_backend.h"
#include "intel_skylake_backend.h"
#include "virgl_backend.h"
#include "vmware_backend.h"

extern SHEET_INFO *sht_img;

namespace {
enum class Output
{
    None,
    Accelerated,
    Recovering,
    VirtioCpu,
    VmwareCpu,
    FirmwareCpu,
    FirmwareRender,
    Lost
};
struct DisplayState
{
    const FrameBufferConfig *firmware{};
    FrameBufferConfig        mirror{};
    GpuPciDevice             pci{};
    gpu::VirglBackend        virgl;
    gpu::VmwareBackend       vmware;
    gpu::HaswellBackend      haswell;
    gpu::SkylakeBackend      skylake;
    gpu::VirtioGpu           virtio_cpu;
    gpu::VmwareSvga          vmware_cpu;
    GraphicsGpuPresentStats   present_stats{};
    gpu::VirtioResource     *cpu_scanout{};
    G2DSurface              *surface{};
    G2DFence                *pending{};
    GraphicsPerfStamp        pending_performance{};
    void                    *renderer{};
    Output                   output{Output::None};
    uint64_t                 framebuffer_generation{}, overlay_generation{}, last_attempt{}, frames{};
    bool                     registered{}, selected{}, announced{}, cpu_visible{}, accelerated_copy_valid{};
    // Only the input owner accesses these flags; the display worker uses the
    // atomic handoff below, never the input state or its snapshot storage.
    bool                     cursor_separated{}, cursor_failed{}, cursor_announced{};
};
// Every callback, native handle, mirror and Surface is boot-lived. Neither an
// application exit nor an observation timeout may reclaim accepted GPU work.
DisplayState state;
gpu::CursorHandoff cursor_handoff;
gpu::FrameTimingTracker frame_timing;

void log_frame_complete(uint64_t now, G2DStatus status, bool gpu_completion)
{
    gpu::FrameTime sample{};
    if (!frame_timing.complete(now, status == G2D_OK, sample)) return;
    sample.status = sample.failed && status == G2D_OK ? int(G2D_CANCELLED) : int(status);
    sample.gpu_completion = gpu_completion;
    // Printing changes the visible debug overlay. Keep completion records in
    // memory until sampling has stopped and large-frame activity is idle.
    static uint64_t large_samples;
    if (sample.full || !(large_samples++ & 3U)) frame_timing.record(sample);
}

void report_frame_timing()
{
    static uint64_t last_report;
    const uint64_t now = gpu_now_ns();
    if (last_report && now >= last_report && now - last_report < 100000000ULL) return;
    last_report = now;
    const auto us = [](uint64_t first, uint64_t last) {
        return (unsigned long long)(gpu::FrameTimingTracker::elapsed(first, last) / 1000);
    };
    const uint64_t dropped = frame_timing.take_dropped();
    if (dropped) graphics_diagnostics_printf("FRAME_TIME_DROPPED count=%llu\n", (unsigned long long)dropped);
    gpu::FrameTime sample{};
    for (unsigned i = 0; i < 2 && frame_timing.pop(sample); ++i)
        graphics_diagnostics_printf("FRAME_TIME id=%llu kind=%s size=%ux%u requests=%llu full_requests=%llu coalesced=%llu "
                         "queue_us=%llu queue_latest_us=%llu compose_publish_us=%llu ready_to_submit_us=%llu "
                         "present_observed_us=%llu total_us=%llu full_total_us=%llu done_ns=%llu "
                         "status=%d endpoint=%s\n",
                         (unsigned long long)sample.id, sample.full ? "full" : "large", sample.width, sample.height,
                         (unsigned long long)sample.request.requests, (unsigned long long)sample.request.full_requests,
                         (unsigned long long)sample.coalesced, us(sample.request.first_ns, sample.started_ns),
                         us(sample.request.last_ns, sample.started_ns), us(sample.started_ns, sample.ready_ns),
                         us(sample.ready_ns, sample.submitted_ns), us(sample.submitted_ns, sample.completed_ns),
                         us(sample.request.first_ns, sample.completed_ns),
                         sample.full ? us(sample.request.full_requests ? sample.request.full_ns : sample.request.first_ns,
                                           sample.completed_ns) : 0,
                         (unsigned long long)sample.completed_ns, sample.status,
                         sample.gpu_completion ? "gpu-fence-observed" : "cpu-copy-complete");
    const uint64_t native_dropped = state.skylake.dropped_traces();
    if (native_dropped) graphics_diagnostics_printf("INTEL_BATCH_DROPPED count=%llu\n", (unsigned long long)native_dropped);
    gpu::IntelBatchTime native{};
    for (unsigned i = 0; i < 2 && state.skylake.take_trace(native); ++i)
        graphics_diagnostics_printf("INTEL_BATCH gen=%llu seq=%llu ops=%u words=%u accepted_ns=%llu done_ns=%llu "
                         "prepare_us=%llu first_poll_delay_us=%llu completion_observed_us=%llu polls=%u status=%d "
                         "core_seq=%llu group=%u groups=%u pixels=%llu\n",
                         (unsigned long long)native.generation, (unsigned long long)native.sequence,
                         native.operations, native.words, (unsigned long long)native.accepted_ns,
                         (unsigned long long)native.done_ns, us(native.began_ns, native.accepted_ns),
                         us(native.accepted_ns, native.first_poll_ns), us(native.accepted_ns, native.done_ns),
                         native.polls, int(native.status), (unsigned long long)native.core_sequence,
                         native.group, native.groups, (unsigned long long)native.pixels);
}

struct IntelStartup
{
    G2DStatus status;
    bool      registered, firmware_display;
};

template <class Backend>
IntelStartup initialize_intel_output(Backend &backend, const GpuPciDevice &pci, const G2DSurfaceDesc &desc,
                                      uint64_t physical, const char *phase)
{
    const auto step = [](const char *name, G2DStatus status) {
        write_serial_fmt("gpu desktop: init step=%s status=%d\n", name, int(status));
        return status;
    };
    IntelStartup result{step(phase, backend.initialize(pci)), false, false};
    if (result.status != G2D_OK) return result;
    result.status = step("display-configure", backend.configure_display(desc, physical));
    // UNSUPPORTED rejects the firmware layout without taking display ownership.
    // A healthy private renderer can still serve managed drawing and readback.
    // Faults, failed allocations and unacknowledged work cannot use this route.
    if (result.status != G2D_OK && result.status != G2D_UNSUPPORTED) return result;
    result.firmware_display = result.status == G2D_UNSUPPORTED;
    result.status          = step("driver-register", backend.install());
    result.registered      = result.status == G2D_OK;
    if (!result.registered) return result;
    if (result.firmware_display)
        write_serial_string("gpu desktop: renderer active; firmware display retained\n");
    else
        result.status = step("display-register", backend.install_display());
    return result;
}

bool configured_auto()
{
    auto *file = vfs_open("/config/graphics/backend.conf");
    if (!file)
    {
        write_serial_string("gpu desktop: backend policy=auto source=missing-config\n");
        return true;
    }
    char           value[16]{};
    const uint64_t size  = file->size;
    const size_t   count = size < sizeof(value) ? vfs_read(file, value, 0, size) : 0;
    vfs_close(file);
    if (count != size || !count || size >= sizeof(value))
    {
        write_serial_fmt("gpu desktop: backend policy=rejected size=%llu read=%llu\n", size, uint64_t(count));
        return false;
    }
    size_t end = count;
    while (end && (value[end - 1] == '\n' || value[end - 1] == '\r' || value[end - 1] == ' '))
        --end;
    const bool automatic = end == 4 && !memcmp(value, "auto", 4);
    const bool cpu       = end == 3 && !memcmp(value, "cpu", 3);
    write_serial_fmt("gpu desktop: backend policy=%s source=config\n", automatic ? "auto" : cpu ? "cpu" : "invalid");
    return automatic;
}

G2DSurfaceView mirror_view()
{
    G2DSurfaceView       view{};
    const auto          &fbc = state.mirror;
    const G2DSurfaceDesc desc{fbc.horizontal_resolution, fbc.vertical_resolution,
                              uint64_t(fbc.pixels_per_scan_line) * 4,
                              fbc.pixel_format == PixelFormat::kRGBR ? G2D_RGBA8888 : G2D_BGRA8888, G2D_ALPHA_STRAIGHT};
    g2d_surface_wrap(&view, &desc, fbc.frame_buffer, desc.stride_bytes * desc.height, G2D_ACCESS_READ);
    return view;
}

G2DStatus present_firmware(const G2DSurfaceView &input, const FbdevDamageRect *damage)
{
    G2DRect area{0, 0, input.desc.width, input.desc.height};
    if (damage)
    {
        if (damage->x1 < damage->x2 && damage->y1 < damage->y2 &&
            damage->x2 <= input.desc.width && damage->y2 <= input.desc.height)
            area = {int32_t(damage->x1), int32_t(damage->y1), damage->x2 - damage->x1, damage->y2 - damage->y1};
        else
            __atomic_add_fetch(&state.present_stats.damage_fallbacks, 1ULL, __ATOMIC_RELAXED);
    }
    G2DSurfaceView target{};
    const auto    &fbc = *state.firmware;
    G2DStatus result = g2d_surface_wrap(&target, &input.desc, fbc.frame_buffer,
                                        input.desc.stride_bytes * input.desc.height, G2D_ACCESS_WRITE);
    const uint64_t began = gpu_now_ns();
    GraphicsPerfScope performance(GFXPERF_MIRROR);
    if (result == G2D_OK)
        result = g2d_blit(&target, area.x, area.y, &input, &area, G2D_COPY_RGBA, 0);
    __asm__ volatile("sfence" ::: "memory"); // Publish WC writes before consuming the damage generation.
    const uint64_t bytes = result == G2D_OK ? uint64_t(area.width) * area.height * 4 : 0;
    performance.finish(result == G2D_OK, bytes);
    __atomic_add_fetch(&state.present_stats.copy_time_ns, gpu_now_ns() - began, __ATOMIC_RELAXED);
    if (result != G2D_OK)
        __atomic_add_fetch(&state.present_stats.copy_failures, 1ULL, __ATOMIC_RELAXED);
    else
    {
        const bool full = area.x == 0 && area.y == 0 && area.width == input.desc.width &&
                          area.height == input.desc.height;
        __atomic_add_fetch(full ? &state.present_stats.full_copies : &state.present_stats.partial_copies,
                           1ULL, __ATOMIC_RELAXED);
        __atomic_add_fetch(&state.present_stats.copied_bytes, bytes, __ATOMIC_RELAXED);
    }
    return result;
}

G2DStatus start_cpu_output()
{
    // Called only after the previous owner acknowledged quiesce/unregister.
    // Standard VirtIO resource/transfer/scanout needs no shader or 3D context.
    G2DStatus result;
    if (state.pci.vendor == 0x1af4)
    {
        result              = state.virtio_cpu.start(state.pci, false);
        G2DSurfaceDesc desc = mirror_view().desc;
        desc.stride_bytes   = uint64_t(desc.width) * 4;
        if (result == G2D_OK) result = state.virtio_cpu.create(desc, false, 0, &state.cpu_scanout);
        if (result == G2D_OK) state.output = Output::VirtioCpu;
    }
    else if (state.pci.vendor == 0x8086)
    {
        // The Intel engines render only into private GGTT surfaces. Return to
        // firmware-aperture writes after the selected engine acknowledges stop.
        result = gpu::SkylakeGpu::supports(state.pci)
                     ? (state.skylake.firmware_output_preserved() ? G2D_OK : G2D_DEVICE_LOST)
                     : (state.haswell.firmware_output_preserved() ? G2D_OK : G2D_DEVICE_LOST);
        if (result == G2D_OK) state.output = Output::FirmwareCpu;
    }
    else
    {
        result =
            state.vmware_cpu.start(state.pci, state.mirror.horizontal_resolution, state.mirror.vertical_resolution);
        if (result == G2D_OK) state.output = Output::VmwareCpu;
    }
    if (result != G2D_OK) state.output = Output::Lost;
    state.cpu_visible = false;
    write_serial_fmt("gpu desktop: CPU display recovery status=%d\n", int(result));
    return result;
}

void finish_failed_initialization(G2DStatus stopped)
{
    if (stopped == G2D_OK)
    {
        if (state.pci.vendor == 0x8086)
        {
            const bool preserved = gpu::SkylakeGpu::supports(state.pci) ? state.skylake.firmware_output_preserved()
                                                                     : state.haswell.firmware_output_preserved();
            if (preserved)
                start_cpu_output(); // Keep composition in RAM even when no renderer can be registered.
            else
            {
                // Admission may fail before an owner exists. Preserve the
                // legacy direct-output behavior in that early-boot case.
                serial_overlay_set_target(state.firmware);
                fbdev_set_present_target(state.firmware);
                state.output = Output::None;
            }
        }
        else
            start_cpu_output();
    }
    else
        state.output = Output::Lost;
}

void begin_recovery()
{
    cursor_handoff.allow(false);
    state.output = Output::Recovering;
    state.accelerated_copy_valid = false;
    if (state.registered)
    {
        const G2DStatus result = g2d_unregister_driver(state.renderer);
        if (result != G2D_OK) return; // BUSY or failed quiesce retains the old owner and every DMA reference.
        state.registered = false;
    }
    start_cpu_output();
    state.framebuffer_generation = state.overlay_generation = ~uint64_t(0);
}

G2DStatus present_accelerated(const G2DSurfaceView &input, bool overlay_changed)
{
    G2DSurfaceMap map{};
    G2DStatus     result = g2d_cpu_begin(state.surface, G2D_ACCESS_WRITE, &map);
    if (result != G2D_OK)
    {
        __atomic_add_fetch(&state.present_stats.map_failures, 1ULL, __ATOMIC_RELAXED);
        return result; // Do not consume damage before the Surface lease succeeds.
    }

    const bool copy_valid        = state.accelerated_copy_valid;
    state.accelerated_copy_valid = false;
    G2DRect area{0, 0, input.desc.width, input.desc.height};
    if (state.pci.vendor == 0x15ad || state.pci.vendor == 0x8086)
    {
        // Keep the CPU authority complete, including pixels outside this update.
        // A failed copy/publication/queue admission forces the next copy full,
        // so consuming this union cannot strand a previously modified region.
        FbdevDamageRect damage{};
        const bool      have_damage = fbdev_take_present_damage(&damage);
        if (copy_valid && !overlay_changed)
        {
            if (have_damage && damage.x1 < damage.x2 && damage.y1 < damage.y2 && damage.x2 <= input.desc.width &&
                damage.y2 <= input.desc.height)
                area = {int32_t(damage.x1), int32_t(damage.y1), damage.x2 - damage.x1, damage.y2 - damage.y1};
            else
                __atomic_add_fetch(&state.present_stats.damage_fallbacks, 1ULL, __ATOMIC_RELAXED);
        }
    }

    const uint64_t started = gpu_now_ns();
    GraphicsPerfScope copy_performance(GFXPERF_MIRROR);
    result                 = g2d_blit(&map.view, area.x, area.y, &input, &area, G2D_COPY_RGBA, 0);
    copy_performance.finish(result == G2D_OK, result == G2D_OK ? uint64_t(area.width) * area.height * 4 : 0);
    __atomic_add_fetch(&state.present_stats.copy_time_ns, gpu_now_ns() - started, __ATOMIC_RELAXED);
    if (result == G2D_OK)
    {
        const bool full =
            area.x == 0 && area.y == 0 && area.width == input.desc.width && area.height == input.desc.height;
        if (full)
            __atomic_add_fetch(&state.present_stats.full_copies, 1ULL, __ATOMIC_RELAXED);
        else
            __atomic_add_fetch(&state.present_stats.partial_copies, 1ULL, __ATOMIC_RELAXED);
        __atomic_add_fetch(&state.present_stats.copied_bytes, uint64_t(area.width) * area.height * 4, __ATOMIC_RELAXED);
    }
    const G2DRect   empty{};
    const G2DStatus ended = g2d_cpu_end(&map, result == G2D_OK ? &area : &empty);
    if (ended != G2D_OK && map.surface) g2d_cpu_end(&map, &empty);
    if (result == G2D_OK) result = ended;
    if (result != G2D_OK)
    {
        __atomic_add_fetch(&state.present_stats.copy_failures, 1ULL, __ATOMIC_RELAXED);
        return result;
    }
    // The CPU authority stays complete. Optional damage callbacks can upload
    // and present this version's union; older backends retain full updates.
    const auto pending_performance = graphics_perf_begin(GFXPERF_PRESENT_FENCE);
    const uint64_t timing_submit_ns = gpu_now_ns();
    result                         = g2d_submit_present(state.surface, nullptr, 0, &state.pending);
    if (result != G2D_OK)
    {
        // BUSY rejected admission without running a display callback. Retry a
        // complete authority copy; only actual submission errors are failures.
        if (result == G2D_BUSY)
            graphics_perf_cancel(GFXPERF_PRESENT_FENCE, pending_performance);
        else
        {
            graphics_perf_end(GFXPERF_PRESENT_FENCE, pending_performance, 0, false);
            __atomic_add_fetch(&state.present_stats.present_failures, 1ULL, __ATOMIC_RELAXED);
        }
        return result;
    }
    state.pending_performance    = pending_performance;
    frame_timing.submit(timing_submit_ns, fbdev_present_generation());
    state.accelerated_copy_valid = true;
    __atomic_add_fetch(&state.present_stats.queued_presents, 1ULL, __ATOMIC_RELAXED);
    return G2D_OK;
}
} // namespace

void graphics_gpu_frame_started(uint64_t now)
{
    if (graphics_gpu_is_worker())
    {
        frame_timing.begin(now);
        cursor_handoff.frame_started();
    }
}

void graphics_gpu_frame_ready(const gpu::FrameTime &frame)
{
    if (!graphics_gpu_is_worker()) return;
    const uint64_t generation = fbdev_present_generation();
    frame_timing.ready(frame, generation);
    cursor_handoff.frame_ready(generation, frame.full && !frame.failed);
    if (state.output == Output::None)
    {
        // No redirected display service owns this frame. sheet_present_frame
        // already copied its ready rectangles to the legacy firmware target.
        // Keep that synchronous completion distinct from native fence polling.
        frame_timing.submit(frame.ready_ns, generation);
        log_frame_complete(frame.ready_ns, G2D_OK, false);
    }
}

bool graphics_gpu_prefer_copy_groups()
{
    return graphics_gpu_is_worker() && state.output == Output::Accelerated && state.pci.vendor == 0x8086 &&
           state.pci.device == 0x1916;
}

bool graphics_gpu_prefer_cpu_compose(uint64_t pixels)
{
    // Measured small-rectangle policy, owned by the same graphics worker as
    // state. In particular, pointer damage need not wait for a render readback.
    return graphics_gpu_is_worker() && state.output == Output::Accelerated &&
           (state.pci.vendor == 0x15ad || state.pci.vendor == 0x8086) &&
           pixels && pixels <= 16384;
}

bool graphics_gpu_present_stats(GraphicsGpuPresentStats *stats)
{
    if (!stats) return false;
    stats->full_copies      = __atomic_load_n(&state.present_stats.full_copies, __ATOMIC_RELAXED);
    stats->partial_copies   = __atomic_load_n(&state.present_stats.partial_copies, __ATOMIC_RELAXED);
    stats->copied_bytes     = __atomic_load_n(&state.present_stats.copied_bytes, __ATOMIC_RELAXED);
    stats->copy_time_ns     = __atomic_load_n(&state.present_stats.copy_time_ns, __ATOMIC_RELAXED);
    stats->queued_presents  = __atomic_load_n(&state.present_stats.queued_presents, __ATOMIC_RELAXED);
    stats->copy_failures    = __atomic_load_n(&state.present_stats.copy_failures, __ATOMIC_RELAXED);
    stats->map_failures     = __atomic_load_n(&state.present_stats.map_failures, __ATOMIC_RELAXED);
    stats->present_failures = __atomic_load_n(&state.present_stats.present_failures, __ATOMIC_RELAXED);
    stats->damage_fallbacks = __atomic_load_n(&state.present_stats.damage_fallbacks, __ATOMIC_RELAXED);
    return true;
}

void graphics_gpu_initialize(const FrameBufferConfig &framebuffer)
{
    if (!graphics_gpu_is_worker() || state.selected) return;
    if (!fbdev_ready())
    {
        write_serial_string("gpu desktop: selection skipped reason=fbdev-not-ready\n");
        return;
    }
    state.firmware = &framebuffer;
    if (!gpu_boot_display_ready())
    {
        static bool reported;
        if (!reported) write_serial_string("gpu desktop: selection waiting reason=boot-display-not-ready\n");
        reported = true;
        return;
    }
    state.selected = true;
    if (!configured_auto()) return;
    const uint64_t capabilities = g2d_driver_capabilities();
    if (capabilities)
    {
        write_serial_fmt("gpu desktop: selection skipped reason=existing-driver caps=%llx\n", capabilities);
        return;
    }
    // Until multi-output routing is implemented, only take over a single known
    // primary device. Never reset an unrelated adapter selected by PCI order.
    GpuPciDevice pci{}, second{};
    const G2DStatus pci_status = gpu_pci_device(0, &pci);
    if (pci_status != G2D_OK)
    {
        write_serial_fmt("gpu desktop: selection skipped reason=no-primary-device status=%d\n", int(pci_status));
        return;
    }
    write_serial_fmt("gpu desktop: primary vendor=%x device=%x\n", pci.vendor, pci.device);
    if (gpu_pci_device(1, &second) == G2D_OK)
    {
        write_serial_fmt("gpu desktop: selection skipped reason=multiple-devices secondary=%x:%x\n",
                         second.vendor, second.device);
        return;
    }
    if (!((pci.vendor == 0x1af4 && pci.device == 0x1050) || (pci.vendor == 0x15ad && pci.device == 0x0405) ||
          gpu::HaswellGpu::supports(pci) || gpu::SkylakeGpu::supports(pci)))
    {
        write_serial_string("gpu desktop: selection skipped reason=unsupported-device\n");
        return;
    }
    const uint64_t bytes = uint64_t(framebuffer.pixels_per_scan_line) * framebuffer.vertical_resolution * 4;
    if (!framebuffer.horizontal_resolution || !framebuffer.vertical_resolution ||
        framebuffer.pixels_per_scan_line < framebuffer.horizontal_resolution || bytes > 64U * 1024 * 1024 ||
        uint64_t(framebuffer.horizontal_resolution) * framebuffer.vertical_resolution > 8U * 1024 * 1024)
    {
        write_serial_fmt("gpu desktop: selection skipped reason=framebuffer-layout size=%ux%u pitch=%u\n",
                         framebuffer.horizontal_resolution, framebuffer.vertical_resolution,
                         framebuffer.pixels_per_scan_line);
        return;
    }
    state.firmware            = &framebuffer;
    state.pci                 = pci;
    state.mirror              = framebuffer;
    state.mirror.frame_buffer = static_cast<uint8_t *>(malloc(bytes));
    if (!state.mirror.frame_buffer)
    {
        write_serial_fmt("gpu desktop: selection failed reason=mirror-allocation bytes=%llu\n", bytes);
        return;
    }
    memcpy(state.mirror.frame_buffer, framebuffer.frame_buffer, bytes);
    G2DSurfaceDesc desc = mirror_view().desc;
    desc.stride_bytes   = uint64_t(desc.width) * 4;
    G2DStatus result    = g2d_surface_create(&desc, &state.surface);
    if (result != G2D_OK)
    {
        write_serial_fmt("gpu desktop: selection failed reason=surface-create status=%d\n", int(result));
        return;
    }
    // Prepare all legacy display producers BEFORE a device reset invalidates GOP.
    // Storage is deliberately never freed: a concurrent fbdev writer may have
    // captured the previous target, matching its existing nonatomic copy semantics.
    if (!serial_overlay_set_target(&state.mirror))
    {
        write_serial_string("gpu desktop: selection failed reason=overlay-target\n");
        return;
    }
    if (!fbdev_set_present_target(&state.mirror))
    {
        write_serial_string("gpu desktop: selection failed reason=fbdev-target\n");
        return;
    }
    result = g2d_runtime_start();
    if (result != G2D_OK)
    {
        write_serial_fmt("gpu desktop: selection failed reason=runtime-start status=%d\n", int(result));
        serial_overlay_set_target(state.firmware);
        fbdev_set_present_target(state.firmware);
        return;
    }
    const auto step = [](const char *phase, G2DStatus status) {
        write_serial_fmt("gpu desktop: init step=%s status=%d\n", phase, int(status));
        return status;
    };
    bool firmware_render = false;
    if (pci.vendor == 0x1af4)
    {
        state.renderer = &state.virgl;
        result         = step("virgl-initialize", state.virgl.initialize(pci));
        if (result == G2D_OK)
            result = step("display-configure", state.virgl.configure_display(desc.width, desc.height));
        if (result == G2D_OK) result = step("driver-register", state.virgl.install());
        if (result == G2D_OK) state.registered = true;
        if (result == G2D_OK) result = step("display-register", state.virgl.install_display());
    }
    else if (gpu::SkylakeGpu::supports(pci))
    {
        state.renderer = &state.skylake;
        const uint64_t physical = uint64_t(virt_to_phys(uint64_t(framebuffer.frame_buffer)));
        const IntelStartup startup = initialize_intel_output(state.skylake, pci, mirror_view().desc, physical,
                                                              "skylake-initialize");
        result           = startup.status;
        state.registered = startup.registered;
        firmware_render  = startup.firmware_display;
    }
    else if (pci.vendor == 0x8086)
    {
        state.renderer = &state.haswell;
        // The boot FrameBufferConfig uses the permanent HHDM aperture alias.
        // Compare its physical BAR offset with the live hardware surface, not
        // PRI_SURF (whose MMIO read has a documented flip-reverting side effect).
        const uint64_t physical = uint64_t(virt_to_phys(uint64_t(framebuffer.frame_buffer)));
        const IntelStartup startup = initialize_intel_output(state.haswell, pci, mirror_view().desc, physical,
                                                              "haswell-initialize");
        result           = startup.status;
        state.registered = startup.registered;
        firmware_render  = startup.firmware_display;
    }
    else
    {
        state.renderer = &state.vmware;
        result         = step("vmware-initialize", state.vmware.initialize(pci, desc.width, desc.height));
        if (result == G2D_OK) result = step("driver-register", state.vmware.install());
        if (result == G2D_OK) state.registered = true;
        if (result == G2D_OK) result = step("display-register", state.vmware.install_display());
    }
    write_serial_fmt("gpu desktop: initialize vendor=%x device=%x status=%d\n", pci.vendor, pci.device, int(result));
    if (result == G2D_OK)
    {
        state.output           = firmware_render ? Output::FirmwareRender : Output::Accelerated;
        cursor_handoff.allow(!firmware_render && gpu::SkylakeGpu::supports(pci));
    }
    else if (state.registered)
        begin_recovery();
    else
    {
        const G2DStatus stopped = pci.vendor == 0x1af4             ? state.virgl.stop()
                                  : gpu::SkylakeGpu::supports(pci) ? state.skylake.stop()
                                  : pci.vendor == 0x8086           ? state.haswell.stop()
                                                                   : state.vmware.stop();
        finish_failed_initialization(stopped);
    }
}

static GraphicsCursorObservation cursor_observation;

GraphicsCursorObservation graphics_gpu_cursor_observation()
{
    return cursor_observation;
}

void graphics_gpu_cursor_update()
{
    if (!graphics_gpu_is_input_worker()) return;
    cursor_observation = {};
    const bool native = cursor_handoff.allowed() && state.skylake.cursor_available() && !state.cursor_failed;
    if (!native)
    {
        if (state.cursor_separated)
        {
            // The device executor can close concurrently. No sheet locks are
            // held while withdrawing cursor leases or waiting for retirement.
            if (state.skylake.stop_cursor() != G2D_OK || !sheet_set_cursor_separate(false)) return;
            state.cursor_separated = false;
            cursor_handoff.separate(false);
            if (sht_img) refresh_sheet(sht_img);
            write_serial_fmt("gpu skylake cursor: software scene restored\n");
        }
        return;
    }
    static SheetCursorSnapshot snapshot;
    if (!sheet_cursor_snapshot(&snapshot))
    {
        if (state.cursor_separated) state.cursor_failed = true;
        return;
    }
    // Validate/cache pixels while the native plane remains hidden. This cannot
    // submit RCS/BCS work, block on a primary flip, allocate, or call VFS.
    const bool visible = cursor_handoff.visible();
    const uint64_t cursor_began = gpu_now_ns();
    G2DStatus result = state.skylake.update_cursor(snapshot.rgba, snapshot.width, snapshot.height,
                                                  snapshot.x, snapshot.y, visible);
    cursor_observation = {cursor_began, gpu_now_ns(), int32_t(result), true, visible};
    if (result == G2D_BUSY) return;
    if (result != G2D_OK)
    {
        state.cursor_failed = true;
        write_serial_fmt("gpu skylake cursor: update rejected status=%d; restoring software cursor\n", int(result));
        return;
    }
    if (!state.cursor_separated && cursor_handoff.has_frame() && sht_img && sheet_set_cursor_separate(true))
    {
        state.cursor_separated = true;
        cursor_handoff.separate(true);
        refresh_sheet(sht_img);
    }
    if (cursor_handoff.visible() && !state.cursor_announced)
    {
        state.cursor_announced = true;
        write_serial_fmt("gpu skylake cursor: independent plane visible; motion bypasses scene queue\n");
    }
}

void graphics_gpu_service()
{
    if (!graphics_gpu_is_worker()) return;
    graphics_diagnostics_start();
    if (!state.selected && state.firmware) graphics_gpu_initialize(*state.firmware);
    if (!graphics_perf_enabled() && frame_timing.idle(gpu_now_ns(), 500000000ULL)) report_frame_timing();
    if (state.output != Output::Accelerated) cursor_handoff.allow(false);
    if (state.output == Output::None || state.output == Output::Lost) return;
    // A pending presentation owns this version until the queue retires it.
    if (state.pending)
    {
        const G2DStatus result = g2d_fence_poll(state.pending);
        if (result == G2D_PENDING) return;
        log_frame_complete(gpu_now_ns(), result, true);
        graphics_perf_end(GFXPERF_PRESENT_FENCE, state.pending_performance, 0, result == G2D_OK);
        state.pending_performance = {};
        g2d_fence_release(state.pending);
        state.pending = nullptr;
        if (result != G2D_OK)
        {
            __atomic_add_fetch(&state.present_stats.present_failures, 1ULL, __ATOMIC_RELAXED);
            state.accelerated_copy_valid = false;
            state.output                 = Output::Recovering;
        }
        else
        {
            ++state.frames;
            cursor_handoff.presented(state.framebuffer_generation);
            if (!state.announced)
            {
                state.announced = true;
                write_serial_fmt("gpu desktop: native frame visible width=%u height=%u\n",
                                 state.mirror.horizontal_resolution, state.mirror.vertical_resolution);
            }
        }
    }
    if ((state.output == Output::Accelerated || state.output == Output::FirmwareRender) &&
        !g2d_driver_capabilities())
        state.output = Output::Recovering;
    const uint64_t now = gpu_now_ns();
    if (now - state.last_attempt < 16666666ULL) return;
    state.last_attempt = now;
    if (state.output == Output::Recovering)
    {
        begin_recovery();
        if (state.output == Output::Recovering || state.output == Output::Lost) return;
    }
    const uint64_t framebuffer_generation = fbdev_present_generation();
    const uint64_t overlay_generation     = serial_overlay_present_generation();
    if (state.frames && framebuffer_generation == state.framebuffer_generation &&
        overlay_generation == state.overlay_generation)
        return;
    const G2DSurfaceView input = mirror_view();
    if (state.output == Output::Accelerated)
    {
        const G2DStatus result = present_accelerated(input, overlay_generation != state.overlay_generation);
        if (result != G2D_OK) return;
    }
    else
    {
        const uint64_t cpu_present_started_ns = gpu_now_ns();
        G2DStatus result;
        FbdevDamageRect fb_damage{};
        const bool     overlay_changed = overlay_generation != state.overlay_generation;
        const bool     full_cpu_present = !state.frames || overlay_changed;
        bool           have_fb_damage   = false;
        if (state.output == Output::VmwareCpu || state.output == Output::FirmwareCpu ||
            state.output == Output::FirmwareRender)
            have_fb_damage = fbdev_take_present_damage(&fb_damage);
        if (state.output == Output::VirtioCpu)
        {
            result = state.virtio_cpu.upload(state.cpu_scanout, input);
            if (result == G2D_OK) result = state.virtio_cpu.present(state.cpu_scanout);
        }
        else if (state.output == Output::FirmwareCpu || state.output == Output::FirmwareRender)
        {
            const bool fb_changed = framebuffer_generation != state.framebuffer_generation;
            const FbdevDamageRect *damage = !full_cpu_present && fb_changed && have_fb_damage ? &fb_damage : nullptr;
            if (!full_cpu_present && fb_changed && !have_fb_damage)
                __atomic_add_fetch(&state.present_stats.damage_fallbacks, 1ULL, __ATOMIC_RELAXED);
            result = present_firmware(input, damage);
        }
        else
        {
            G2DRect damage{};
            const G2DRect *damage_ptr = nullptr;
            if (!full_cpu_present && framebuffer_generation != state.framebuffer_generation && have_fb_damage)
            {
                damage = {int32_t(fb_damage.x1), int32_t(fb_damage.y1), fb_damage.x2 - fb_damage.x1,
                          fb_damage.y2 - fb_damage.y1};
                damage_ptr = &damage;
            }
            result = state.vmware_cpu.present_cpu(input, damage_ptr);
        }
        if (result != G2D_OK)
        {
            if (state.output == Output::FirmwareRender)
            {
                begin_recovery();
                return;
            }
            state.output = Output::Lost;
            write_serial_fmt("gpu desktop: CPU display lost status=%d; resources retained\n", int(result));
            return;
        }
        frame_timing.submit(cpu_present_started_ns, framebuffer_generation);
        log_frame_complete(gpu_now_ns(), G2D_OK, false);
        ++state.frames;
        if (!state.cpu_visible)
        {
            if (state.output == Output::FirmwareRender)
                write_serial_fmt("gpu desktop: GPU rendering with firmware display visible "
                                 "width=%u height=%u caps=%llx\n",
                                 state.mirror.horizontal_resolution, state.mirror.vertical_resolution,
                                 g2d_driver_capabilities());
            else
                write_serial_fmt("gpu desktop: CPU recovery frame visible width=%u height=%u\n",
                                 state.mirror.horizontal_resolution, state.mirror.vertical_resolution);
        }
        state.cpu_visible = true;
    }
    state.framebuffer_generation = framebuffer_generation;
    state.overlay_generation     = overlay_generation;
}
