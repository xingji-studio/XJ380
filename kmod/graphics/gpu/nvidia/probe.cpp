#include <fs/vfs/vfs.h>
#include <graphics/diagnostic_log.h>
#include <graphics/perf.h>
#include <proto.hpp>
#include <task/scheduler.h>

#include "boot.h"
#include "copy_backend.h"
#include "copy_engine.h"
#include "copy_probe.h"
#include "probe.h"

namespace gpu::nvidia {
namespace {
GpuPciDevice candidate;
GspSession session;
NvidiaCopyBackend renderer;
Scanout output;
uint64_t console_reservation;
bool install_renderer;
bool display_ready;
int32_t restart_status{G2D_UNSUPPORTED};
bool boot_falcon_gsp;
GspArchitecture falcon_architecture;
constexpr uint32_t kCopyBarBytes = (kSubmitDoorbell & ~(kPageBytes - 1)) + kPageBytes;
constexpr uint32_t kMaxGspBarBytes = 64U << 20;

uint32_t boot_bar_bytes(uint32_t required)
{
    // Boot commands address BAR0 directly. Include the full register aperture
    // where possible, while bounding the permanent mapping.
    const uint64_t bytes = candidate.bars[0].bytes;
    return bytes >= required && bytes <= kMaxGspBarBytes ? uint32_t(bytes) : required;
}

void report(const GpuPciDevice &pci, const BootResult &result)
{
    const char *file = result.file ? result.file : "-";
    const char *const format = "gpu nvidia: pci=%04x:%02x:%02x.%x id=%04x:%04x stage=%s status=%d "
                               "detail=0x%x file=%s dma=%s\n";
    const char *dma = result.published ? "retained" : "host";
    write_serial_fmt(format, pci.segment, pci.bus, pci.slot, pci.function, pci.vendor, pci.device,
                     result.stage, int(result.status), result.detail, file, dma);
    graphics_diagnostics_printf(format, pci.segment, pci.bus, pci.slot, pci.function, pci.vendor, pci.device,
                               result.stage, int(result.status), result.detail, file, dma);
}

size_t read_file(void *context, uint64_t offset, void *dst, size_t bytes)
{
    return vfs_read(static_cast<vfs_node_t>(context), dst, offset, bytes);
}

struct FirmwareNode
{
    vfs_node_t node;

    explicit FirmwareNode(const char *path) : node(path ? vfs_open(path) : nullptr) {}
    ~FirmwareNode()
    {
        if (node) vfs_close(node);
    }

    FirmwareFile file() const
    {
        return node && node->type == file_none ? FirmwareFile{node, node->size, read_file} : FirmwareFile{};
    }
};

uint32_t read_bar(void *context, uint32_t offset)
{
    return static_cast<volatile uint32_t *>(context)[offset / 4];
}

void write_bar(void *context, uint32_t offset, uint32_t value)
{
    static_cast<volatile uint32_t *>(context)[offset / 4] = value;
}

void report_copy(const CopyProbeResult &copy)
{
    report(candidate, copy.result);
    const char *const format = "gpu nvidia: copy engine=%u runlist=%u completed_batches=%u verified_words=%u\n";
    write_serial_fmt(format, copy.engine, copy.runlist, copy.submissions, copy.verified_words);
    graphics_diagnostics_printf(format, copy.engine, copy.runlist, copy.submissions, copy.verified_words);
}

void start_copy(const BootRegisters &registers, bool copy_mappable)
{
    if (!copy_mappable)
    {
        report(candidate, {"copy-doorbell-bar", G2D_UNSUPPORTED});
        return;
    }
    BootResult graphics{};
    const CopyProbeResult copy = install_renderer
                               ? renderer.initialize(registers, session, &graphics, output)
                               : test_copy(registers, session);
    report_copy(copy);
    if (graphics.stage) report(candidate, graphics);
    if (!install_renderer || copy.result.status != G2D_OK) return;

    BootResult display{"scanout-composite", G2D_UNSUPPORTED};
    if (output.framebuffer.pixels)
    {
        display = renderer.configure_display(output);
        report(candidate, display);
        if (display.status == G2D_TIMED_OUT || display.status == G2D_DEVICE_LOST)
        {
            report(candidate, renderer.stop());
            return;
        }
    }

    const uint64_t started = gpu_now_ns();
    G2DStatus result_install;
    do
    {
        result_install = renderer.install();
        if (result_install != G2D_BUSY) break;
        gpu_sleep_ns(1000000);
    } while (gpu_now_ns() - started < G2D_DEVICE_TIMEOUT_NS);
    if (result_install == G2D_OK) graphics_perf_set_renderer(candidate.vendor, candidate.device);
    report(candidate, {"driver-register", result_install, 0, nullptr, true});
    if (result_install != G2D_OK)
        report(candidate, renderer.stop());
    else if (display.status == G2D_OK)
        __atomic_store_n(&display_ready, true, __ATOMIC_RELEASE);
}

void falcon_worker()
{
    const bool ampere = falcon_architecture == GspArchitecture::Ampere;
    const bool turing = falcon_architecture == GspArchitecture::Turing;
    const FirmwareNode gsp(turing ? "/system/firmware/nvidia/tu102-gsp-570.190.bin" :
                                    "/system/firmware/nvidia/ga102-gsp-570.190.bin");
    const FirmwareNode bootloader(turing ? "/system/firmware/nvidia/tu102-bootloader-570.190.bin" :
                                  ampere ? "/system/firmware/nvidia/ga102-bootloader-570.190.bin" :
                                           "/system/firmware/nvidia/ad102-bootloader-570.190.bin");
    const FirmwareNode booter(turing ? "/system/firmware/nvidia/tu102-booter-load-570.190.bin" :
                              ampere ? "/system/firmware/nvidia/ga102-booter-load-570.190.bin" :
                                       "/system/firmware/nvidia/ad102-booter-load-570.190.bin");
    const FirmwareNode alternate_booter(turing ? "/system/firmware/nvidia/tu116-booter-load-570.190.bin" : nullptr);
    const FirmwareNode generic_loader(turing ? "/system/firmware/nvidia/tu102-sec2-loader-570.190.bin" : nullptr);
    const FalconBootFiles files{gsp.file(), bootloader.file(), booter.file(), alternate_booter.file(),
                                generic_loader.file()};
    const char *const boot_file = turing ? kTuringBootloaderFile : ampere ? kAmpereBootloaderFile : kAdaBootloaderFile;
    const char *missing = !files.gsp.read ? (turing ? kTuringGspFile : kGspFile) :
                          !files.bootloader.read ? boot_file :
                          !turing && !files.booter.read ? (ampere ? kAmpereBooterFile : kAdaBooterFile) :
                          turing && !files.generic_loader.read ? kTuringLoaderFile : nullptr;
    if (missing)
    {
        report(candidate, {"falcon-firmware-open", G2D_UNSUPPORTED, 0, missing});
        return;
    }
    void *bar = nullptr;
    const bool copy_mappable = boot_falcon_gsp && candidate.bars[0].bytes >= kCopyBarBytes;
    const uint32_t bytes = boot_falcon_gsp ? boot_bar_bytes(copy_mappable ? kCopyBarBytes : kFalconBootBarBytes)
                                          : kFalconProbeBarBytes;
    const G2DStatus mapped = gpu_mmio_map(&candidate, 0, 0, bytes, &bar);
    if (mapped != G2D_OK)
    {
        report(candidate, {"falcon-bar0-map", mapped});
        return;
    }
    const BootRegisters registers{bar, read_bar, write_bar, bytes};
    FalconBootInputs inputs{};
    const BootResult result = boot_falcon(candidate, registers, files, falcon_architecture, inputs,
                                          boot_falcon_gsp ? &session : nullptr, console_reservation);
    report(candidate, result);
    if (!inputs.firmware.gsp.image.bytes) return;
    const char *const family = turing ? "Turing" : ampere ? "Ampere" : "Ada";
    const char *const format = "gpu nvidia: %s 570.190 gsp=%llu bootloader=%llu sec2=%llu fwsec=%llu "
                               "fwsec-version=%u sec2-version=%u\n";
    const auto &gsp_layout = inputs.firmware.gsp;
    write_serial_fmt(format, family, gsp_layout.image.bytes, gsp_layout.bootloader.bytes,
                     inputs.firmware.booter.image.bytes, inputs.vbios.fwsec.image.bytes,
                     inputs.fwsec_version, inputs.sec2_version);
    graphics_diagnostics_printf(format, family, gsp_layout.image.bytes, gsp_layout.bootloader.bytes,
                                inputs.firmware.booter.image.bytes, inputs.vbios.fwsec.image.bytes,
                                inputs.fwsec_version, inputs.sec2_version);
    if (result.status == G2D_OK && boot_falcon_gsp)
    {
        if (session.pci_woke_d3hot)
            report(candidate, {"falcon-pci-d3hot", G2D_OK, session.pci_restored_bars, nullptr, true});
        const char *const ready = "gpu nvidia: %s GSP active chip=%s%u vram=%llu engine-caps=%x/%x/%x boot-seq=%u\n";
        const char *const chip_prefix = turing ? "TU" : ampere ? "GA" : "AD";
        write_serial_fmt(ready, family, chip_prefix, session.chip_model, result.vram_bytes, result.engine_caps[0],
                         result.engine_caps[1], result.engine_caps[2], session.boot_sequences);
        graphics_diagnostics_printf(ready, family, chip_prefix, session.chip_model, result.vram_bytes,
                                    result.engine_caps[0], result.engine_caps[1], result.engine_caps[2],
                                    session.boot_sequences);
        start_copy(registers, copy_mappable);
    }
}

void worker()
{
    const FirmwareNode gsp("/system/firmware/nvidia/ga102-gsp-570.190.bin");
    const FirmwareNode bootloader("/system/firmware/nvidia/gb202-bootloader-570.190.bin");
    const FirmwareNode fmc("/system/firmware/nvidia/gb202-fmc-570.190.bin");
    const FirmwareFiles files{gsp.file(), bootloader.file(), fmc.file()};
    const char *missing = !files.gsp.read ? kGspFile : !files.bootloader.read ? kBootloaderFile :
                          !files.fmc.read ? kFmcFile : nullptr;
    if (missing)
    {
        report(candidate, {"firmware-open", G2D_UNSUPPORTED, 0, missing});
        return;
    }
    void *bar = nullptr;
    const bool copy_mappable = candidate.bars[0].bytes >= kCopyBarBytes;
    const uint32_t bytes = boot_bar_bytes(copy_mappable ? kCopyBarBytes : kBootBarBytes);
    const G2DStatus mapped = gpu_mmio_map(&candidate, 0, 0, bytes, &bar);
    if (mapped != G2D_OK)
    {
        report(candidate, {"bar0-map", mapped});
        return;
    }
    const BootRegisters registers{bar, read_bar, write_bar, bytes};
    const BootResult result = boot_blackwell(candidate, registers, files, session, console_reservation);
    report(candidate, result);
    if (result.status != G2D_OK) return;
    if (session.pci_woke_d3hot)
        report(candidate, {"pci-d3hot", G2D_OK, session.pci_restored_bars, nullptr, true});
    if (console_reservation)
    {
        if (output.console.physical < session.console_base ||
            output.console.physical - session.console_base >= session.console_bytes ||
            output.console.bytes > session.console_bytes - (output.console.physical - session.console_base))
        {
            report(candidate, {"scanout-reservation", G2D_UNSUPPORTED, result.detail, nullptr, true});
            return;
        }
    }
    const char *const firmware_format = "gpu nvidia: GSP 570.190 chip=GB%u vram=%llu engine-caps=%x/%x/%x "
                                        "display=gop boot-seq=%u\n";
    write_serial_fmt(firmware_format, session.chip_model, result.vram_bytes, result.engine_caps[0], result.engine_caps[1],
                     result.engine_caps[2], session.boot_sequences);
    graphics_diagnostics_printf(firmware_format, session.chip_model, result.vram_bytes, result.engine_caps[0],
                                result.engine_caps[1], result.engine_caps[2], session.boot_sequences);
    start_copy(registers, copy_mappable);
}

G2DSurfaceView framebuffer_view(const FrameBufferConfig &framebuffer, uint64_t bytes)
{
    const G2DSurfaceDesc desc{framebuffer.horizontal_resolution, framebuffer.vertical_resolution,
                              uint64_t(framebuffer.pixels_per_scan_line) * 4,
                              framebuffer.pixel_format == kRGBR ? G2D_RGBA8888 : G2D_BGRA8888, G2D_ALPHA_STRAIGHT};
    return {desc, framebuffer.frame_buffer, bytes, G2D_ACCESS_READ_WRITE};
}

bool prepare_falcon_output(const GpuPciDevice &device, const FrameBufferConfig &framebuffer,
                           uint64_t physical, bool render)
{
    const uint64_t pixels = uint64_t(framebuffer.pixels_per_scan_line) * framebuffer.vertical_resolution;
    if (!framebuffer.frame_buffer || !pixels || pixels > __UINT64_MAX__ / 4)
        return false;
    const uint64_t bytes = pixels * 4;
    CopyPages console{};
    uint64_t reserved = 0;
    const auto mapping = plan_console(device, physical, bytes, render, console, reserved);
    if (mapping.status != G2D_OK)
    {
        if (render) report(device, mapping);
        return false;
    }
    const auto &fb = framebuffer;
    const bool format = fb.pixel_format == kRGBR || fb.pixel_format == kBGRR;
    if (!render || !format || !fb.horizontal_resolution || fb.pixels_per_scan_line < fb.horizontal_resolution ||
        fb.horizontal_resolution > 8192 || fb.vertical_resolution > 8192 || bytes > kMaxScanoutBytes ||
        uint64_t(fb.horizontal_resolution) * fb.vertical_resolution > 8U * 1024 * 1024)
        return !console.bytes; // An idle secondary GPU can still run the compute or CE probe.
    if (console.bytes && !has_bar(device.bars[0], kCopyBarBytes)) return false;
    console_reservation = reserved;
    output = {framebuffer_view(framebuffer, bytes), console};
    return true;
}

bool schedule_probe(const GpuPciDevice &pci, void (*entry)())
{
    candidate = pci;
    report(candidate, {"probe-scheduled", G2D_PENDING});
    const int64_t tid = int64_t(create_kernel_thread((void *)entry, nullptr, (char *)"nvidia-gsp", nullptr));
    if (tid < 0) report(candidate, {"probe-thread", G2D_NO_MEMORY});
    return tid >= 0;
}

void restart_worker()
{
    // Self-tests operate on private allocations. The desktop can continue to
    // publish through GOP while the new channels are being configured.
    auto result = check_active_pci_binding(candidate);
    if (result.status == G2D_OK)
    {
        result = renderer.restart();
        if (result.status != G2D_OK) report(candidate, renderer.stop());
    }
    report(candidate, result);
    __atomic_store_n(&restart_status, int32_t(result.status), __ATOMIC_RELEASE);
}
} // namespace

bool start_nvidia(const FrameBufferConfig &framebuffer, uint64_t physical, bool render)
{
    const uint64_t pixels = uint64_t(framebuffer.pixels_per_scan_line) * framebuffer.vertical_resolution;
    const bool supported_format = framebuffer.pixel_format == kRGBR || framebuffer.pixel_format == kBGRR;
    GpuPciDevice pci{};
    GpuPciDevice selected{};
    GpuPciDevice falcon{};
    GspArchitecture falcon_family{};
    bool multiple_falcon = false;
    for (uint32_t index = 0; gpu_pci_device(index, &pci) == G2D_OK; ++index)
    {
        if (!supports_blackwell_pci(pci.vendor, pci.device))
        {
            const bool ada = supports_ada_pci(pci.vendor, pci.device);
            const bool ampere = supports_ampere_pci(pci.vendor, pci.device);
            if (!ada && !ampere && !supports_turing_pci(pci.vendor, pci.device)) continue;
            const auto family = ada ? GspArchitecture::Ada : ampere ? GspArchitecture::Ampere : GspArchitecture::Turing;
            if (!falcon.cookie || family < falcon_family)
            {
                falcon = pci;
                falcon_family = family;
                multiple_falcon = false;
            }
            else if (family == falcon_family)
                multiple_falcon = true;
            continue;
        }
        if (selected.cookie)
        {
            report(pci, {"multiple-targets", G2D_UNSUPPORTED});
            return false;
        }
        selected = pci;
    }
    if (!selected.cookie)
    {
        if (falcon.cookie)
        {
            if (multiple_falcon || !has_bar(falcon.bars[0], kFalconProbeBarBytes))
            {
                report(falcon, {multiple_falcon ? "falcon-multiple-targets" : "falcon-pci-bars", G2D_UNSUPPORTED});
                return false;
            }
            falcon_architecture = falcon_family;
            boot_falcon_gsp = has_bar(falcon.bars[0], kFalconBootBarBytes) && has_bar(falcon.bars[1], 1) &&
                              has_bar(falcon.bars[3], 1) &&
                              prepare_falcon_output(falcon, framebuffer, physical, render);
            install_renderer = render;
            return schedule_probe(falcon, falcon_worker);
        }
        write_serial_string("gpu nvidia: probe skipped reason=no-supported-pci-device family=gb20x/ad10x/ga10x/tu10x-tu11x\n");
        return false;
    }
    if (!has_bar(selected.bars[0], kBootBarBytes) || !has_bar(selected.bars[1], 1) ||
        !has_bar(selected.bars[3], 1))
    {
        report(selected, {"pci-bars", G2D_UNSUPPORTED});
        return false;
    }
    if (!framebuffer.frame_buffer || !physical || !framebuffer.horizontal_resolution ||
        framebuffer.pixels_per_scan_line < framebuffer.horizontal_resolution || !pixels ||
        pixels > kMaxScanoutBytes / 4 || !supported_format ||
        uint64_t(framebuffer.horizontal_resolution) * framebuffer.vertical_resolution > 8U * 1024 * 1024)
    {
        report(selected, {"gop-layout", G2D_UNSUPPORTED});
        return false;
    }
    const uint64_t framebuffer_bytes = pixels * 4;
    CopyPages console{};
    uint64_t reserve = 0;
    const auto mapping = plan_console(selected, physical, framebuffer_bytes, render, console, reserve);
    if (mapping.status != G2D_OK)
    {
        report(selected, mapping);
        return false;
    }

    // The existing display path can start while this task reads the signed
    // firmware and waits for FSP. graphics_gpu_initialize invokes us once.
    output = {framebuffer_view(framebuffer, framebuffer_bytes), console};
    console_reservation = reserve;
    install_renderer = render;
    return schedule_probe(selected, worker);
}

bool take_display(ReadyDisplay &display)
{
    if (!__atomic_load_n(&display_ready, __ATOMIC_ACQUIRE)) return false;
    __atomic_store_n(&display_ready, false, __ATOMIC_RELAXED);
    display = {candidate, &renderer};
    return true;
}

bool start_display_restart()
{
    if (!renderer.can_restart()) return false;
    __atomic_store_n(&restart_status, G2D_PENDING, __ATOMIC_RELAXED);
    return schedule_probe(candidate, restart_worker);
}

G2DStatus display_restart_status()
{
    return G2DStatus(__atomic_load_n(&restart_status, __ATOMIC_ACQUIRE));
}
} // namespace gpu::nvidia
