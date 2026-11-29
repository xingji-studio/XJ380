// Real Intel adapters, G2D FIFO and extracted production display-worker code.
// PCI/MMIO/command execution remains an independent model, not real silicon.
#include "../kmod/graphics/gpu/cursor_handoff.h"
#include "../kmod/graphics/gpu/display_patch.h"
#include "../kmod/graphics/gpu/intel_skylake_device.h"
#include <fbdev.h>
#include <graphics/gpu_runtime.h>
#include <serial_overlay.h>

// The original entry point is not executed; renaming it removes C++'s special
// implicit return rule for main in the pre-existing Haswell fixture.
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wreturn-type"
#define main existing_intel_owner_main
#if XJ380_RUNTIME_SKYLAKE
#include "intel_skylake_device_harness.cpp"
#else
#include "intel_device_harness.cpp"
namespace gpu {
#include "intel_runtime_skylake_selector.inc"
} // namespace gpu
#endif
#undef main
#pragma GCC diagnostic pop

namespace {
template <class Backend, bool Skylake> struct DisplayRuntime
{
    struct OwnerSlot
    {
        Backend *owner{};
        G2DStatus stop()
        {
            assert(owner);
            return owner->stop();
        }
        bool firmware_output_preserved()
        {
            assert(owner);
            return owner->firmware_output_preserved();
        }
        bool firmware_output_restored()
        {
            assert(owner);
            return owner->firmware_output_restored();
        }
        bool take_trace(gpu::IntelBatchTime &sample)
        {
            if constexpr (Skylake)
                return owner && owner->take_trace(sample);
            return false;
        }
        uint64_t dropped_traces()
        {
            if constexpr (Skylake)
                return owner ? owner->dropped_traces() : 0;
            return 0;
        }
    };
    struct UnusedOutput
    {
        template <class... Args> G2DStatus start(Args &&...)
        {
            assert(false && "An Intel runtime must not bind another device");
            return G2D_INVALID;
        }
        template <class... Args> G2DStatus restart(Args &&... args) { return start(args...); }
        template <class... Args> G2DStatus stop(Args &&... args) { return start(args...); }
        template <class... Args> G2DStatus create(Args &&... args) { return start(args...); }
        template <class... Args> G2DStatus upload(Args &&... args) { return start(args...); }
        template <class... Args> G2DStatus present(Args &&... args) { return start(args...); }
        template <class... Args> G2DStatus present_cpu(Args &&... args) { return start(args...); }
        uint64_t partial_scanout_pixels() const { assert(false); return 0; }
    };

#include "intel_runtime_state.inc"

    DisplayState state;
    gpu::FrameTimingTracker frame_timing;
    gpu::CursorHandoff cursor_handoff;
    void *sht_img{this};
    uint64_t framebuffer_version{1}, overlay_version{1};
    unsigned rebuild_requests{};
    bool worker{true}, overlay_visible{}, update_pending{};
    SerialOverlayRect overlay_rect{7, 8, 12, 11};
    uint8_t overlay_pixels[5 * 3 * 4]{};
    FbdevPresentUpdate update{};

    bool graphics_gpu_is_worker() { return worker; }
    void graphics_gpu_initialize(const FrameBufferConfig &) { assert(false); }
    void graphics_diagnostics_start() {}
    template <class... Args> void graphics_diagnostics_printf(const char *, Args...) {}
    void restart_acceleration(uint64_t) { assert(false && "Intel has no automatic runtime restart"); }
    uint64_t fbdev_present_generation() { return framebuffer_version; }
    uint64_t serial_overlay_present_generation() { return overlay_version; }
    bool graphics_permissions_active() { return false; }
    bool serial_overlay_present_frame(SerialOverlayFrame *frame)
    {
        if (!overlay_visible) return false;
        *frame = {overlay_rect, overlay_pixels, 5 * 4};
        return true;
    }
    bool fbdev_take_present_update(FbdevPresentUpdate *result)
    {
        if (!update_pending) return false;
        *result = update;
        update_pending = false;
        return true;
    }
    bool fbdev_take_present_damage(FbdevDamageRect *rect)
    {
        FbdevPresentUpdate current{};
        if (!fbdev_take_present_update(&current)) return false;
        *rect = current.damage;
        return true;
    }
    void refresh_part_sheet(void *sheet, int x1, int y1, int x2, int y2)
    {
        assert(sheet == this && !x1 && !y1);
        assert(uint32_t(x2) == state.mirror.horizontal_resolution && uint32_t(y2) == state.mirror.vertical_resolution);
        ++rebuild_requests;
    }
    void publish(FbdevDamageRect damage, bool exact, bool complete, bool advance = true)
    {
        if (advance) ++framebuffer_version;
        update = {damage, framebuffer_version, exact, complete};
        update_pending = true;
    }

#include "intel_runtime_production.inc"

    ~DisplayRuntime()
    {
        assert(!state.pending && !state.overlay_pending && !state.registered);
        g2d_surface_release(state.surface);
        g2d_surface_release(state.composed_surface);
        g2d_surface_release(state.overlay_surface);
        g2d_surface_release(state.overlay_output);
    }
};

template <class Backend, bool Skylake>
void runtime_scene_recovery(Device &device, Backend &backend, const G2DSurfaceDesc &display, const char *name)
{
    DisplayRuntime<Backend, Skylake> runtime;
    auto &state = runtime.state;
    if constexpr (Skylake)
        state.skylake.owner = &backend;
    else
        state.haswell.owner = &backend;
    state.pci = device.descriptor();
    state.renderer = &backend;
    state.registered = state.selected = true;
    state.output = decltype(runtime)::Output::Accelerated;
    std::vector<uint8_t> mirror(display.stride_bytes * display.height, 0x22);
    const FrameBufferConfig firmware{device.firmware.data(), uint32_t(display.stride_bytes / 4), display.width,
                                      display.height, display.format == G2D_RGBA8888 ? kRGBR : kBGRR};
    state.firmware = &firmware;
    state.mirror = {mirror.data(), firmware.pixels_per_scan_line, display.width, display.height, firmware.pixel_format};
    G2DSurfaceDesc transfer = display;
    transfer.stride_bytes = uint64_t(display.width) * 4;
    assert(g2d_surface_create(&transfer, &state.surface) == G2D_OK);
    const G2DSurfaceDesc rgba{display.width, display.height, uint64_t(display.width) * 4,
                              G2D_RGBA8888, G2D_ALPHA_STRAIGHT};
    std::vector<uint8_t> reference(rgba.stride_bytes * rgba.height, 0);
    G2DSurfaceView expected{rgba, reference.data(), reference.size(), G2D_ACCESS_READ_WRITE};
    const G2DSurfaceDesc bitmap_desc{17, 13, 80, G2D_BGRA8888, G2D_ALPHA_STRAIGHT};
    std::vector<uint8_t> bitmap(bitmap_desc.stride_bytes * bitmap_desc.height, 0x53);
    for (uint32_t y = 0; y < bitmap_desc.height; ++y)
        for (uint32_t x = 0; x < bitmap_desc.width; ++x)
        {
            auto *p = bitmap.data() + y * bitmap_desc.stride_bytes + x * 4;
            p[0] = uint8_t(x * 19 + 31);
            p[1] = uint8_t(y * 29 + 67);
            p[2] = uint8_t(x * 13 + y * 17);
            p[3] = uint8_t(x * 23 + y * 31);
        }
    const G2DSurfaceView source{bitmap_desc, bitmap.data(), bitmap.size(), G2D_ACCESS_READ};
    auto draw = [&](gpu::ManagedCompositor &compositor, G2DColor color) {
        const G2DRect full{0, 0, display.width, display.height};
        assert(compositor.fill(full, color) == G2D_OK);
        G2DOperation operation{G2D_OP_FILL, 0, &expected, nullptr, full, 0, 0, color, 0};
        assert(g2d_execute(&operation) == G2D_OK);
        for (uint32_t mode = 0; mode < 4; ++mode)
        {
            const G2DRect rect{0, 0, bitmap_desc.width, bitmap_desc.height};
            const int32_t x = 3 + mode * 17, y = 2 + mode * 6;
            assert(compositor.composite(x, y, source, rect, mode) == G2D_OK);
            operation = {G2D_OP_COMPOSITE, mode, &expected, &source, rect, x, y, {}, 0};
            assert(g2d_execute(&operation) == G2D_OK);
        }
    };
    auto compare_display = [&](std::vector<uint8_t> baseline, bool decorated = false) {
        G2DSurfaceView visible{display, baseline.data(), baseline.size(), G2D_ACCESS_WRITE};
        const G2DRect full{0, 0, display.width, display.height};
        assert(g2d_blit(&visible, 0, 0, &expected, &full, G2D_COPY_RGBA, 0) == G2D_OK);
        if (decorated)
        {
            const auto &panel = runtime.overlay_rect;
            const size_t row_bytes = size_t(panel.x2 - panel.x1) * 4;
            for (int y = panel.y1; y < panel.y2; ++y)
                std::memcpy(baseline.data() + y * display.stride_bytes + panel.x1 * 4,
                            runtime.overlay_pixels + (y - panel.y1) * row_bytes, row_bytes);
        }
        assert(device.visible_scanout() == baseline);
        return baseline;
    };
    auto service = [&] {
        Device::sleep(&device, 20000000);
        g2d_service();
        runtime.graphics_gpu_service(false);
    };

    // The same producer used by sheet composition hands off GPU-only pixels.
    runtime.cursor_handoff.allow(true);
    runtime.cursor_handoff.separate(true);
    gpu::FrameTime frame{};
    frame.request.add(gpu_now_ns(), true);
    frame.started_ns = gpu_now_ns();
    frame.width = display.width;
    frame.height = display.height;
    frame.full = true;
    runtime.graphics_gpu_frame_started(frame.started_ns);
    gpu::ManagedCompositor compositor;
    assert(runtime.graphics_gpu_composed_format() == display.format);
    assert(compositor.begin_gpu_async(display.width, display.height, runtime.graphics_gpu_composed_format()) == G2D_OK);
    draw(compositor, {73, 101, 179, 255});
    G2DSurface *scene{};
    G2DStatus finished = G2D_PENDING;
    for (unsigned i = 0; i < 256 && finished == G2D_PENDING; ++i)
    {
        finished = compositor.finish_gpu(&scene);
        if (finished == G2D_PENDING)
        {
            Device::sleep(&device, 1000000);
            g2d_service();
        }
    }
    assert(finished == G2D_OK && scene);
    G2DSurfaceDesc scene_desc{};
    assert(g2d_surface_describe(scene, &scene_desc) == G2D_OK && scene_desc.format == display.format);
    G2DSurfaceMap forbidden{};
    assert(g2d_cpu_begin(scene, G2D_ACCESS_READ, &forbidden) == G2D_BUSY);
    runtime.worker = false;
    assert(!runtime.graphics_gpu_composed_format());
    assert(runtime.graphics_gpu_present_composed(scene, nullptr) == G2D_BAD_CONTEXT);
    runtime.worker = true;
    G2DSurfaceDesc incompatible = transfer;
    incompatible.format = display.format == G2D_RGBA8888 ? G2D_BGRA8888 : G2D_RGBA8888;
    G2DSurface *wrong_format{};
    assert(g2d_surface_create(&incompatible, &wrong_format) == G2D_OK);
    assert(runtime.graphics_gpu_present_composed(wrong_format, nullptr) == G2D_UNSUPPORTED);
    assert(g2d_driver_capabilities() && state.output == decltype(runtime)::Output::Accelerated);
    g2d_surface_release(wrong_format);
    const auto padding_baseline = device.visible_scanout();
    for (size_t i = 0; i < sizeof(runtime.overlay_pixels); ++i)
        runtime.overlay_pixels[i] = uint8_t(23 + i * 13);
    runtime.overlay_visible = true;
    ++runtime.overlay_version;
    const uint64_t present_started = gpu_now_ns();
    G2DStatus submitted = runtime.graphics_gpu_present_composed(scene, nullptr);
    assert(submitted == G2D_PENDING);
    for (unsigned i = 0; i < 32 && (submitted == G2D_PENDING || submitted == G2D_BUSY); ++i)
    {
        service();
        assert(device.visible_scanout() == padding_baseline && state.frames == 0);
        submitted = runtime.graphics_gpu_present_composed(scene, nullptr);
    }
    assert(submitted == G2D_OK && state.frames == 1 && state.composed_surface == scene);
    const uint64_t present_completed = gpu_now_ns();
    assert(!runtime.cursor_handoff.visible());
    frame.ready_ns = gpu_now_ns();
    runtime.graphics_gpu_frame_ready(frame);
    assert(runtime.cursor_handoff.visible());
    gpu::FrameTime measured{};
    assert(runtime.frame_timing.pop(measured));
    assert(measured.direct_present && measured.gpu_completion && !measured.failed);
    assert(measured.ready_ns == measured.submitted_ns && measured.submitted_ns >= present_started);
    assert(measured.completed_ns >= measured.submitted_ns && measured.completed_ns <= present_completed);
    assert(!runtime.frame_timing.pop(measured));
    g2d_surface_release(scene);
    assert(compositor.stats().gpu_commands && !compositor.stats().cpu_commands);
    assert(compositor.close() == G2D_OK);
    const auto old_visible = compare_display(padding_baseline, true);
    assert(mirror != old_visible);
    service();
    assert(state.frames == 1 && !state.pending && !state.overlay_pending && device.visible_scanout() == old_visible);

    // Overlay composition queues a new scanout behind its GPU copy. Lose the
    // presentation acknowledgement while the previously displayed frame lives.
    runtime.overlay_pixels[0] ^= 0xff;
    ++runtime.overlay_version;
    device.refuse_flip = true;
    service();
    assert(state.pending);
    G2DSurfaceDesc overlay_desc{};
    assert(g2d_surface_describe(state.overlay_output, &overlay_desc) == G2D_OK && overlay_desc.format == display.format);
    G2DFenceInfo info{};
    for (unsigned i = 0; i < 32; ++i)
    {
        g2d_service();
        assert(g2d_fence_info(state.pending, &info) == G2D_OK);
        if (info.state == G2D_FENCE_QUIESCING) break;
        Device::sleep(&device, 20000000);
    }
    assert(info.state == G2D_FENCE_QUIESCING && !g2d_driver_capabilities());
    const auto pinned = device.memory.size();
    const auto table = device.table;
    const auto releases = device.releases;
    for (unsigned i = 0; i < 3; ++i)
    {
        service();
        assert(state.pending && !runtime.rebuild_requests && state.registered);
        assert(device.memory.size() == pinned && device.table == table && device.releases == releases);
        assert(device.visible_scanout() == old_visible && !state.cpu_rebuild_pending);
        assert(!backend.firmware_output_restored());
    }
    device.refuse_flip = false;
    for (unsigned i = 0; i < 32 && !state.cpu_rebuild_pending; ++i) service();
    assert(state.cpu_rebuild_pending && runtime.rebuild_requests == 1 && !state.cpu_visible);
    assert(!state.registered && !state.pending && !state.composed_surface && !state.overlay_pending);
    assert(state.output == decltype(runtime)::Output::FirmwareCpu);
    assert(device.memory.empty() && device.table == device.original && backend.firmware_output_restored());
    assert(!backend.firmware_output_preserved());
    // A fault cannot promise that old scanout pixels were checkpointed. The
    // restored firmware buffer must remain untouched until the fresh scene.
    const auto fallback_visible = device.visible_scanout();
    assert(fallback_visible != mirror);
    G2DDeviceStats stats{};
    assert(g2d_device_stats(&stats) == G2D_OK && !stats.downloads);

    // Delayed, partial, bounding-union and incomplete full-size publications
    // cannot turn the obsolete CPU mirror into an authoritative whole scene.
    const FbdevDamageRect full{0, 0, display.width, display.height};
    auto reject = [&](FbdevDamageRect damage, bool exact, bool complete, bool advance = true) {
        runtime.publish(damage, exact, complete, advance);
        service();
        assert(state.cpu_rebuild_pending && !state.cpu_visible && runtime.rebuild_requests == 1);
        assert(device.firmware == fallback_visible && !state.present_stats.full_copies && !state.present_stats.partial_copies);
    };
    reject(full, true, true, false);
    reject({1, 1, 3, 3}, true, false);
    reject(full, false, false);
    reject(full, true, false);
    reject(full, false, true);

    // Rebuild from fresh producer snapshots through the actual managed CPU
    // path. The fixture models the sheet worker's complete fbdev publication,
    // not execution of sheet.cpp, input scheduling or physical hardware.
    assert(compositor.begin(display.width, display.height) == G2D_OK);
    draw(compositor, {149, 37, 211, 255});
    auto canvas = runtime.mirror_view();
    canvas.access = G2D_ACCESS_READ_WRITE;
    assert(compositor.finish(canvas, {0, 0, display.width, display.height}) == G2D_OK);
    assert(compositor.stats().cpu_commands && compositor.close() == G2D_OK);
    service();
    assert(state.cpu_rebuild_pending && device.firmware == fallback_visible);
    runtime.publish(full, true, true);
    service();
    assert(!state.cpu_rebuild_pending && state.cpu_visible && state.present_stats.full_copies == 1);
    auto rebuilt = compare_display(fallback_visible, true);
    assert(rebuilt != old_visible);
    const auto copies = state.present_stats.full_copies;
    for (unsigned i = 0; i < 3; ++i) service();
    assert(state.present_stats.full_copies == copies && !state.present_stats.partial_copies);

    // Ordinary small updates resume as bounded firmware copies after the one
    // complete recovery frame. Row padding remains outside every publication.
    const G2DRect patch{1, 1, 3, 2};
    const G2DColor color{17, 227, 93, 255};
    G2DOperation operation{G2D_OP_FILL, 0, &canvas, nullptr, patch, 0, 0, color, 0};
    assert(g2d_execute(&operation) == G2D_OK);
    operation.dst = &expected;
    assert(g2d_execute(&operation) == G2D_OK);
    runtime.publish({1, 1, 4, 3}, true, false);
    service();
    assert(state.present_stats.full_copies == copies && state.present_stats.partial_copies == 1);
    compare_display(rebuilt, true);
    runtime.overlay_visible = false;
    service();
    compare_display(rebuilt);
    assert(state.present_stats.full_copies == copies + 1);
    assert(g2d_device_stats(&stats) == G2D_OK && !stats.downloads);
    std::fprintf(stderr, "Intel runtime scene-loss: backend=%s format=%u pinned_retries=3 "
                         "rebuild_requests=1 rejected_publications=5 stale_mirror_presents=0 "
                         "recovery_full_copies=1 later_partial_copies=1 downloads=0 "
                         "pixel_mismatches=0 padding_checked=1 format_matched=1 decorated_direct_presents=1\n",
                 name, display.format);
}

template <class Backend>
void healthy_restart(Device &device, Backend &backend, const G2DSurfaceDesc &display, uint64_t aperture,
                       const char *name)
{
    // Repeating a completed stop retains its result; a new acquisition must
    // revoke it until its own healthy shutdown has safely restored the output.
    assert(backend.stop() == G2D_OK && backend.firmware_output_restored());
    auto io = device.io();
    assert(backend.initialize(device.descriptor(), &io) == G2D_OK);
    assert(!backend.firmware_output_restored() && !backend.firmware_output_preserved());
    assert(backend.install() == G2D_OK);
    assert(backend.configure_display(display, aperture) == G2D_OK && backend.install_display() == G2D_OK);
    auto desc = display;
    desc.stride_bytes = uint64_t(desc.width) * 4;
    G2DSurface *surface{};
    assert(g2d_surface_create(&desc, &surface) == G2D_OK);
    const G2DColor color{41, 179, 97, 255};
    const G2DCommand command{sizeof(G2DCommand), G2D_OP_FILL, 0, surface, nullptr,
                             {0, 0, desc.width, desc.height}, 0, 0, color, 0};
    G2DFence *fence{};
    assert(g2d_submit_device_frame(&command, 1, nullptr, 0, &fence) == G2D_OK);
    assert(g2d_fence_wait(fence, G2D_DEVICE_TIMEOUT_NS * 2) == G2D_OK);
    G2DFenceInfo info{};
    assert(g2d_fence_info(fence, &info) == G2D_OK && info.device_commands == 1 && !info.cpu_commands);
    g2d_fence_release(fence);
    assert(g2d_present_surface(surface) == G2D_OK);
    const auto visible = device.visible_scanout();
    for (uint32_t y = 0; y < desc.height; ++y)
        for (uint32_t x = 0; x < desc.width; ++x)
        {
            const auto *p = visible.data() + y * display.stride_bytes + x * 4;
            assert(p[0] == (desc.format == G2D_RGBA8888 ? color.r : color.b));
            assert(p[1] == color.g && p[2] == (desc.format == G2D_RGBA8888 ? color.b : color.r));
        }
    G2DDeviceStats stats{};
    assert(g2d_device_stats(&stats) == G2D_OK && !stats.downloads);
    g2d_surface_release(surface);
    assert(g2d_unregister_driver(&backend) == G2D_OK);
    assert(backend.firmware_output_restored() && backend.firmware_output_preserved());
    assert(device.visible_scanout() == visible && device.memory.empty() && device.table == device.original);
    assert(backend.stop() == G2D_OK && backend.firmware_output_restored());
    std::fprintf(stderr, "Intel runtime healthy-restart: backend=%s format=%u flag_revoked=1 "
                         "healthy_frame_preserved=1 stop_idempotent=1 downloads=0\n", name, display.format);
}
} // namespace

int main()
{
    for (const auto format : {G2D_RGBA8888, G2D_BGRA8888})
    {
#if XJ380_RUNTIME_SKYLAKE
        Device device;
        device.registers[0x229c] = 0;
        gpu::SkylakeBackend backend;
        const char *name = "skylake";
#else
        Device device(1, true);
        gpu::HaswellBackend backend;
        const char *name = "haswell";
#endif
        const auto aperture = device.firmware_display(83, 37, 384, format);
        auto io = device.io();
        const G2DSurfaceDesc display{83, 37, 384, format, G2D_ALPHA_STRAIGHT};
        assert(backend.initialize(device.descriptor(), &io) == G2D_OK && backend.install() == G2D_OK);
        assert(backend.configure_display(display, aperture) == G2D_OK && backend.install_display() == G2D_OK);
        runtime_scene_recovery<decltype(backend), bool(XJ380_RUNTIME_SKYLAKE)>(device, backend, display, name);
        healthy_restart(device, backend, display, aperture, name);
        assert(g2d_trim_device_cache() == G2D_OK && device.memory.empty() && device.table == device.original);
    }
    std::puts("PASS Intel production display worker waits for a complete rebuilt scene after GPU presentation loss");
}
