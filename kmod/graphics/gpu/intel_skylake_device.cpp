#include "intel_skylake_device.h"
#include <graphics/perf.h>

extern void      write_serial_fmt(const char *, ...);
extern "C" void *malloc(__SIZE_TYPE__);
extern "C" void  free(void *);
extern "C" void *memcpy(void *, const void *, __SIZE_TYPE__);

namespace gpu {
namespace {
// Skylake GT forcewake and GGTT TLB invalidation. The owner retains the forcewake
// reference through BCS shutdown; a timeout never releases live DMA mappings.
constexpr uint32_t kForcewake = 0xa188, kAck = 0x130044, kFlush = 0x101008;
constexpr uint32_t kRenderWake = 0xa278, kRenderAck = 0xd84;
constexpr uint32_t kArenaFirst = (128U * 1024 * 1024) / 4096;
constexpr uint32_t kArenaPages = (256U * 1024 * 1024) / 4096;

void synchronize(const void *data, uint64_t bytes)
{
    GraphicsPerfScope performance(GFXPERF_INTEL_SYNC);
    const uintptr_t end = uintptr_t(data) + bytes;
    for (uintptr_t p = uintptr_t(data) & ~uintptr_t(63); p < end; p += 64)
        __asm__ volatile("clflush (%0)" : : "r"(p) : "memory");
    __asm__ volatile("mfence" : : : "memory");
    performance.finish(true, bytes);
}

bool powered(const GpuPciDevice &pci)
{
    if (!(gpu_pci_read32(&pci, 4) & (1U << 20))) return true;
    uint32_t cursor = gpu_pci_read32(&pci, 0x34) & 0xff;
    uint64_t seen   = 0;
    while (cursor)
    {
        if (cursor < 0x40 || cursor > 0xfc || (cursor & 3) || (seen & (1ULL << (cursor / 4)))) return false;
        seen                      |= 1ULL << (cursor / 4);
        const uint32_t capability  = gpu_pci_read32(&pci, cursor);
        if ((capability & 0xff) == 1) return cursor <= 0xf8 && (gpu_pci_read32(&pci, cursor + 4) & 3) == 0;
        cursor = (capability >> 8) & 0xff;
    }
    return true;
}

bool layout(const G2DSurfaceDesc &desc, uint32_t *pitch)
{
    if (!desc.width || !desc.height || desc.width > 8176 || desc.height > 32767 ||
        desc.stride_bytes < uint64_t(desc.width) * 4 || desc.stride_bytes > 32U * 1024 * 1024 / desc.height ||
        (desc.format != G2D_RGBA8888 && desc.format != G2D_BGRA8888) || desc.alpha_mode != G2D_ALPHA_STRAIGHT)
        return false;
    *pitch = (desc.width * 4 + 63) & ~63U;
    return uint64_t(*pitch) * desc.height <= 32U * 1024 * 1024;
}

bool valid_view(const G2DSurfaceView &view)
{
    G2DSurfaceView checked{};
    return g2d_surface_wrap(&checked, &view.desc, view.pixels, view.bytes, view.access) == G2D_OK;
}
} // namespace

bool SkylakeGpu::supports(const GpuPciDevice &pci)
{
    // First production target: Skylake-U GT2 HD 520 in the user's i5-6300U.
    // Keep the admission list exact until other Gen9 SKUs have their own tests.
    return pci.vendor == 0x8086 && pci.device == 0x1916 && (pci.class_code >> 16) == 3;
}

bool SkylakeGpu::supports_surface(const G2DSurfaceDesc &desc)
{
    uint32_t pitch{};
    return layout(desc, &pitch);
}

uint32_t SkylakeGpu::read(uint32_t offset) const
{
    return io_.read(io_.context, offset);
}

void SkylakeGpu::write(uint32_t offset, uint32_t value) const
{
    io_.write(io_.context, offset, value);
}

G2DStatus SkylakeGpu::lose(G2DStatus status)
{
    fault_ = true;
    return status == G2D_TIMED_OUT ? status : G2D_DEVICE_LOST;
}

G2DStatus SkylakeGpu::wait_ack(uint32_t offset, uint32_t expected)
{
    const uint64_t began = io_.now(io_.context);
    while ((read(offset) & 1) != expected)
    {
        if (io_.now(io_.context) - began >= G2D_DEVICE_TIMEOUT_NS) return lose(G2D_TIMED_OUT);
        io_.sleep(io_.context, 100000);
    }
    return G2D_OK;
}

bool SkylakeGpu::awake() const
{
    return (read(kAck) & read(kRenderAck) & 1) != 0;
}

G2DStatus SkylakeGpu::invalidate(void *context)
{
    auto &device = *static_cast<SkylakeGpu *>(context);
    if (!device.power_ || !(device.read(kAck) & 1)) return device.lose(G2D_DEVICE_LOST);
    // PTE updates use the UC GGTT BAR alias. Publish them before invalidating
    // the GT translation cache, and complete the posted MMIO write before tails.
    __asm__ volatile("sfence" : : : "memory");
    device.write(kFlush, 1);
    device.read(kFlush);
    __asm__ volatile("mfence" : : : "memory");
    return G2D_OK;
}

G2DStatus SkylakeGpu::start(const GpuPciDevice &pci, const IntelRegisterIo *transport)
{
    if (acquired_) return G2D_BUSY;
    if (!supports(pci)) return G2D_UNSUPPORTED;
    if (!gpu_boot_display_ready()) return G2D_BUSY;
    if (!pci.cookie || !pci.bars[0].memory || pci.bars[0].bytes < 16U * 1024 * 1024 ||
        (pci.bars[0].address & ((16U * 1024 * 1024) - 1)) ||
        gpu_pci_read32(&pci, 0) != (uint32_t(pci.device) << 16 | 0x8086) || !powered(pci))
        return G2D_INVALID;
    if (transport && (!transport->read || !transport->write || !transport->now || !transport->sleep))
        return G2D_INVALID;
    const uint32_t command = gpu_pci_read32(&pci, 4) & 0xffff;
    if (!(command & 2)) return G2D_UNSUPPORTED;
    // SKL GGC mirror: [7:6] encodes 2/4/8 MiB of GGTT PTEs. [15:8]
    // selects stolen framebuffer memory and must not size the GGTT mapping.
    const uint32_t ggms = (gpu_pci_read32(&pci, 0x50) >> 6) & 3;
    if (!ggms) return G2D_UNSUPPORTED;
    const uint32_t table_bytes = (1U << ggms) * 1024 * 1024;
    const auto step = [](const char *name, G2DStatus status) {
        write_serial_fmt("gpu skylake: start step=%s status=%d\n", name, int(status));
        return status;
    };
    write_serial_fmt("gpu skylake: PCI command=%x ggms=%u BAR0=%llx bytes=%llu\n",
                     command, ggms, pci.bars[0].address, pci.bars[0].bytes);
    void          *registers{}, *table{};
    G2DStatus      result = step("register-map", gpu_mmio_map(&pci, 0, 0, 2U * 1024 * 1024, &registers));
    if (result != G2D_OK) return result;
    // SKL BAR0 reserves [2, 8) MiB. Its 64-bit GGTT alias starts at 8 MiB.
    result = step("ggtt-map", gpu_mmio_map(&pci, 0, 8U * 1024 * 1024, table_bytes, &table));
    if (result != G2D_OK) return result;

    pci_         = pci;
    pci_command_ = uint16_t(command);
    mmio_        = static_cast<volatile uint32_t *>(registers);
    io_          = transport
                       ? *transport
                       : IntelRegisterIo{
                    this, [](void *p, uint32_t offset) { return static_cast<SkylakeGpu *>(p)->mmio_[offset / 4]; },
                    [](void *p, uint32_t offset, uint32_t value) {
                        static_cast<SkylakeGpu *>(p)->mmio_[offset / 4] = value;
                    },
                    [](void *) { return gpu_now_ns(); }, [](void *, uint64_t ns) { gpu_sleep_ns(ns); }};
    if ((read(kForcewake) | read(kAck) | read(kRenderWake) | read(kRenderAck)) & 1) return G2D_BUSY;
    acquired_ = power_ = true;
    running_ = fault_          = false;
    firmware_output_preserved_ = false;
    firmware_table_            = static_cast<volatile uint64_t *>(table);
    firmware_table_bytes_      = table_bytes;
    present_sequence_          = 0;
    pending_                   = {};
    write(kForcewake, 0x00010001);
    result = wait_ack(kAck, 1);
    if (result != G2D_OK) return result;
    // RCS admission/snapshot reads are in the Render domain (SKL PRM Vol. 13).
    // Keep a separate acknowledged reference; GTI/Blit forcewake is not enough.
    render_power_ = true;
    write(kRenderWake, 0x00010001);
    result = wait_ack(kRenderAck, 1);
    if (result != G2D_OK) return result;

    // Execlist mode belongs to the boot/firmware owner. Reject it rather than
    // switching scheduling models or fabricating a Gen9 context image.
    constexpr uint32_t kGfxMode = 0x2229c;
    if (read(kGfxMode) & ((1U << 15) | (1U << 9))) return G2D_BUSY;
    if (read(0x2203c) & 1) return G2D_BUSY;
    result = step("ggtt-arena", arena_.initialize(IntelGeneration::Skylake, table, firmware_table_bytes_,
                                                  kArenaFirst, kArenaPages, invalidate, this));
    if (result != G2D_OK) return result;
    gpu_pci_write32(&pci_, 4, command | 4);
    if ((gpu_pci_read32(&pci_, 4) & 7) != ((command | 4) & 7)) return lose(G2D_DEVICE_LOST);
    result = step("ring-memory", arena_.allocate(64 * 1024, &commands_));
    if (result == G2D_OK) result = step("status-memory", arena_.allocate(4096, &status_));
    if (result == G2D_OK) result = step("bcs-ring", ring_.start(io_, *commands_, *status_));
    if (result == G2D_OK) running_ = true;
    return result;
}

bool SkylakeGpu::owns(const IntelSurface *surface) const
{
    for (auto *p = surfaces_; p; p = p->next)
        if (p == surface) return true;
    return false;
}

G2DStatus SkylakeGpu::create(const G2DSurfaceDesc &desc, IntelSurface **surface)
{
    if (!surface) return G2D_INVALID;
    *surface = nullptr;
    if (!healthy()) return G2D_DEVICE_LOST;
    uint32_t pitch{};
    if (!layout(desc, &pitch)) return G2D_UNSUPPORTED;
    auto *p = static_cast<IntelSurface *>(malloc(sizeof(IntelSurface)));
    if (!p) return G2D_NO_MEMORY;
    *p               = {};
    G2DStatus result = arena_.allocate(pitch * desc.height, &p->allocation);
    if (result != G2D_OK)
    {
        free(p);
        return result;
    }
    p->desc   = desc;
    p->linear = {p->allocation->address, p->allocation->memory.bytes, desc.width, desc.height, pitch, desc.format};
    p->next   = surfaces_;
    surfaces_ = p;
    *surface  = p;
    return G2D_OK;
}

G2DStatus SkylakeGpu::idle()
{
    if (!healthy()) return G2D_DEVICE_LOST;
    if (!awake()) return lose(G2D_DEVICE_LOST);
    return pending_.sequence ? wait(pending_) : G2D_OK;
}

G2DStatus SkylakeGpu::release(IntelSurface *surface)
{
    if (!surface) return G2D_OK;
    if (!owns(surface)) return G2D_INVALID;
    G2DStatus result = idle();
    if (result != G2D_OK) return result;
    result = arena_.release(surface->allocation);
    if (result != G2D_OK) return result;
    IntelSurface **p = &surfaces_;
    while (*p != surface)
        p = &(*p)->next;
    *p = surface->next;
    free(surface);
    return G2D_OK;
}

G2DStatus SkylakeGpu::upload(IntelSurface *surface, const G2DSurfaceView &source)
{
    GraphicsPerfScope performance(GFXPERF_INTEL_UPLOAD);
    if (!owns(surface) || !valid_view(source) || !(source.access & G2D_ACCESS_READ) ||
        source.desc.width != surface->desc.width || source.desc.height != surface->desc.height ||
        source.desc.format != surface->desc.format || source.desc.alpha_mode != surface->desc.alpha_mode)
        return G2D_INVALID;
    G2DStatus result = idle();
    if (result != G2D_OK) return result;
    auto *out = static_cast<uint8_t *>(surface->allocation->memory.data);
    auto *in  = static_cast<const uint8_t *>(source.pixels);
    for (uint32_t y = 0; y < source.desc.height; ++y)
        memcpy(out + uint64_t(y) * surface->linear.pitch, in + uint64_t(y) * source.desc.stride_bytes,
               uint64_t(source.desc.width) * 4);
    synchronize(out, surface->allocation->memory.bytes);
    performance.finish(true, uint64_t(source.desc.width) * source.desc.height * 4);
    return G2D_OK;
}

G2DStatus SkylakeGpu::download(IntelSurface *surface, const G2DRect &rect, G2DSurfaceView &target)
{
    GraphicsPerfScope performance(GFXPERF_INTEL_DOWNLOAD);
    if (!owns(surface) || !valid_view(target) || !(target.access & G2D_ACCESS_WRITE) ||
        target.desc.width != rect.width || target.desc.height != rect.height ||
        target.desc.format != surface->desc.format || target.desc.alpha_mode != surface->desc.alpha_mode ||
        rect.x < 0 || rect.y < 0 || uint64_t(rect.x) + rect.width > surface->desc.width ||
        uint64_t(rect.y) + rect.height > surface->desc.height)
        return G2D_INVALID;
    G2DStatus result = idle();
    if (result != G2D_OK) return result;
    auto *out = static_cast<uint8_t *>(target.pixels);
    auto *in  = static_cast<const uint8_t *>(surface->allocation->memory.data);
    synchronize(in, surface->allocation->memory.bytes);
    for (uint32_t y = 0; y < rect.height; ++y)
        memcpy(out + uint64_t(y) * target.desc.stride_bytes,
               in + uint64_t(uint32_t(rect.y) + y) * surface->linear.pitch + uint64_t(rect.x) * 4,
               uint64_t(rect.width) * 4);
    performance.finish(true, uint64_t(rect.width) * rect.height * 4);
    return G2D_OK;
}

G2DStatus SkylakeGpu::submit(const uint32_t *words, uint32_t count, G2DDriverFence ticket)
{
    if (!healthy()) return G2D_DEVICE_LOST;
    if (!awake()) return lose(G2D_DEVICE_LOST);
    if (pending_.sequence) return G2D_BUSY;
    G2DStatus result = ring_.submit(words, count, ticket);
    if (result == G2D_OK || result == G2D_PENDING)
    {
        pending_ = ticket;
        return G2D_PENDING;
    }
    if (result == G2D_TIMED_OUT || result == G2D_DEVICE_LOST) return lose(result);
    return result;
}

G2DStatus SkylakeGpu::poll(G2DDriverFence ticket)
{
    if (!healthy() || !awake()) return lose(G2D_DEVICE_LOST);
    G2DStatus result = ring_.poll(ticket);
    if (result == G2D_OK && ticket.device_generation == pending_.device_generation &&
        ticket.sequence == pending_.sequence)
        pending_ = {};
    if (result == G2D_TIMED_OUT || result == G2D_DEVICE_LOST) return lose(result);
    return result;
}

G2DStatus SkylakeGpu::wait(G2DDriverFence ticket)
{
    G2DStatus result;
    while ((result = poll(ticket)) == G2D_PENDING)
        io_.sleep(io_.context, 100000);
    return result;
}

G2DStatus SkylakeGpu::stop()
{
    if (!acquired_) return G2D_OK;
    if (commands_ && !awake()) return lose(G2D_DEVICE_LOST);
    firmware_output_preserved_ = !display_.configured() || display_.validate() == G2D_OK;
    G2DStatus result           = ring_.stop();
    if (result != G2D_OK)
    {
        firmware_output_preserved_ = false;
        return result;
    }
    running_ = false;
    result   = arena_.close_after_stop();
    if (result != G2D_OK) return result;
    display_.close_after_stop();
    firmware_table_       = nullptr;
    firmware_table_bytes_ = 0;
    commands_ = status_ = nullptr;
    while (surfaces_)
    {
        auto *p   = surfaces_;
        surfaces_ = p->next;
        free(p);
    }
    if (render_power_)
    {
        write(kRenderWake, 0x00010000);
        result = wait_ack(kRenderAck, 0);
        if (result != G2D_OK) return result;
        render_power_ = false;
    }
    if (power_)
    {
        write(kForcewake, 0x00010000);
        result = wait_ack(kAck, 0);
        if (result != G2D_OK) return result;
        power_ = false;
    }
    gpu_pci_write32(&pci_, 4, pci_command_);
    acquired_ = fault_ = false;
    pending_           = {};
    return G2D_OK;
}

G2DStatus SkylakeGpu::configure_display(const G2DSurfaceDesc &desc, uint64_t aperture_physical)
{
    if (!healthy()) return G2D_DEVICE_LOST;
    G2DStatus result = idle();
    if (result != G2D_OK) return result;
    return display_.configure(pci_, io_, firmware_table_, firmware_table_bytes_, kArenaFirst, kArenaPages, desc,
                              aperture_physical);
}

G2DStatus SkylakeGpu::present(IntelSurface *surface)
{
    GraphicsPerfScope performance(GFXPERF_INTEL_PRESENT);
    if (!owns(surface)) return G2D_INVALID;
    if (!display_.configured()) return G2D_UNSUPPORTED;
    G2DStatus result = idle();
    if (result != G2D_OK) return result;
    result = display_.validate();
    if (result != G2D_OK) return result == G2D_DEVICE_LOST ? lose(result) : result;
    const auto &target = display_.target();
    if (surface->desc.width != target.width || surface->desc.height != target.height ||
        surface->desc.format != target.format)
        return G2D_UNSUPPORTED;
    if (present_sequence_ == ~uint64_t(0)) return lose(G2D_DEVICE_LOST);
    GraphicsPerfScope copy_performance(GFXPERF_INTEL_COPY);
    uint32_t        words[16]{};
    IntelBltEncoder encoder(IntelGeneration::Skylake, words, 16);
    result = encoder.copy(target, 0, 0, surface->linear, {0, 0, target.width, target.height});
    if (result == G2D_OK) result = encoder.finish(false);
    const G2DDriverFence ticket{~uint64_t(93), ++present_sequence_};
    if (result == G2D_OK) result = submit(words, encoder.count(), ticket);
    if (result == G2D_OK || result == G2D_PENDING) result = wait(ticket);
    copy_performance.finish(result == G2D_OK, result == G2D_OK ? uint64_t(target.width) * target.height * 4 : 0);
    if (result != G2D_OK) return result;
    result = display_.validate();
    performance.finish(result == G2D_OK);
    return result == G2D_DEVICE_LOST ? lose(result) : result;
}
} // namespace gpu
