#include "intel_device.h"
#include "intel_cache.h"
#include <graphics/perf.h>

extern "C" void *malloc(__SIZE_TYPE__);
extern "C" void  free(void *);
extern "C" void *memcpy(void *, const void *, __SIZE_TYPE__);

namespace gpu {
namespace {
// Intel HSW PRM: PCI GGC/GTTMMADR, GFX_FLSH_CNTL and GTSP1. Forcewake request
// bit/masked-write definitions are cross-checked against Intel's MIT-licensed
// intel_gt_regs.h (Linux v6.1). See NOTICE; no i915 implementation is included.
constexpr uint32_t kForcewake = 0xa188, kAck = 0x130044, kFlush = 0x101008;
constexpr uint32_t kArenaFirst = (128U * 1024 * 1024) / 4096;
constexpr uint32_t kArenaPages = (256U * 1024 * 1024) / 4096;

void synchronize(const void *data, uint64_t pitch, uint64_t row_bytes, uint32_t rows)
{
    GraphicsPerfScope performance(GFXPERF_INTEL_SYNC);
    const uint64_t    bytes = intel_cache_lines(data, pitch, row_bytes, rows, [](uintptr_t p) {
        __asm__ volatile("clflush (%0)" : : "r"(p) : "memory");
    });
    __asm__ volatile("mfence" ::: "memory");
    performance.finish(true, bytes);
}

void synchronize(const void *data, uint64_t bytes)
{
    synchronize(data, bytes, bytes, 1);
}

bool valid_rect(const G2DRect &rect, const G2DSurfaceDesc &desc)
{
    return rect.width && rect.height && rect.x >= 0 && rect.y >= 0 && uint64_t(rect.x) + rect.width <= desc.width &&
           uint64_t(rect.y) + rect.height <= desc.height;
}

G2DRect unite(G2DRect a, const G2DRect &b)
{
    if (!a.width || !a.height) return b;
    const int32_t  x = a.x < b.x ? a.x : b.x, y = a.y < b.y ? a.y : b.y;
    const uint32_t right =
        uint32_t(a.x) + a.width > uint32_t(b.x) + b.width ? uint32_t(a.x) + a.width : uint32_t(b.x) + b.width;
    const uint32_t bottom =
        uint32_t(a.y) + a.height > uint32_t(b.y) + b.height ? uint32_t(a.y) + a.height : uint32_t(b.y) + b.height;
    return {x, y, right - uint32_t(x), bottom - uint32_t(y)};
}

bool powered(const GpuPciDevice &pci)
{
    if (!(gpu_pci_read32(&pci, 4) & (1U << 20))) return true; // No capabilities list.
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

bool HaswellGpu::supports(const GpuPciDevice &pci)
{
    return maximum_render_threads(pci) != 0;
}

uint32_t HaswellGpu::maximum_render_threads(const GpuPciDevice &pci)
{
    if (pci.vendor != 0x8086 || (pci.class_code >> 16) != 3) return 0;
    // Initial production desktop/mobile IDs only. Reserved/server/SDV IDs are
    // not silently admitted by a broad generation mask. Skylake has a separate owner.
    // The supported Haswell GT1/GT2/GT3 SKUs have 10/20/40 EUs, seven threads
    // per EU. VFE may include power-gated slices; no kernel spawns child threads.
    switch (pci.device)
    {
    case 0x0402:
    case 0x0406:
    case 0x0a02:
    case 0x0a06:
    case 0x0a0e:
    case 0x0d02:
    case 0x0d06: return 70;
    case 0x0412:
    case 0x0416:
    case 0x0a12:
    case 0x0a16:
    case 0x0a1e:
    case 0x0d12:
    case 0x0d16: return 140;
    case 0x0422:
    case 0x0426:
    case 0x0a22:
    case 0x0a26:
    case 0x0a2e:
    case 0x0d22:
    case 0x0d26: return 280;
    default: return 0;
    }
}

bool HaswellGpu::supports_surface(const G2DSurfaceDesc &desc)
{
    uint32_t pitch{};
    return layout(desc, &pitch);
}

uint32_t HaswellGpu::read(uint32_t offset) const
{
    return io_.read(io_.context, offset);
}

void HaswellGpu::write(uint32_t offset, uint32_t value) const
{
    io_.write(io_.context, offset, value);
}

G2DStatus HaswellGpu::lose(G2DStatus status)
{
    fault_ = true;
    return status == G2D_TIMED_OUT ? status : G2D_DEVICE_LOST;
}

G2DStatus HaswellGpu::wait_ack(uint32_t expected)
{
    const uint64_t began = io_.now(io_.context);
    while ((read(kAck) & 1) != expected)
    {
        if (io_.now(io_.context) - began >= G2D_DEVICE_TIMEOUT_NS) return lose(G2D_TIMED_OUT);
        io_.sleep(io_.context, 100000);
    }
    return G2D_OK;
}

G2DStatus HaswellGpu::invalidate(void *context)
{
    auto &device = *static_cast<HaswellGpu *>(context);
    if (!device.power_ || !(device.read(kAck) & 1)) return device.lose(G2D_DEVICE_LOST);
    // PTEs are written through the snooped GGTT BAR alias, not backing DRAM.
    // A posting read orders the System Agent TLB flush before any new tail.
    __asm__ volatile("sfence" ::: "memory");
    device.write(kFlush, 1);
    device.read(kFlush);
    __asm__ volatile("mfence" ::: "memory");
    return G2D_OK;
}

G2DStatus HaswellGpu::start(const GpuPciDevice &pci, const IntelRegisterIo *transport)
{
    if (acquired_) return G2D_BUSY;
    if (!supports(pci)) return G2D_UNSUPPORTED;
    if (!gpu_boot_display_ready()) return G2D_BUSY;
    if (!pci.cookie || !pci.bars[0].memory || pci.bars[0].bytes < 4U * 1024 * 1024 ||
        (pci.bars[0].address & ((4U * 1024 * 1024) - 1)) ||
        gpu_pci_read32(&pci, 0) != (uint32_t(pci.device) << 16 | 0x8086) || !powered(pci))
        return G2D_INVALID;
    if (transport && (!transport->read || !transport->write || !transport->now || !transport->sleep))
        return G2D_INVALID;
    const uint32_t command = gpu_pci_read32(&pci, 4) & 0xffff;
    if (!(command & 2)) return G2D_UNSUPPORTED; // Never wake/reassign a disabled firmware adapter.
    const uint32_t ggms = (gpu_pci_read32(&pci, 0x50) >> 8) & 3;
    if (ggms != 1 && ggms != 2) return G2D_UNSUPPORTED;
    void     *registers{}, *table{};
    G2DStatus result = gpu_mmio_map(&pci, 0, 0, 2U * 1024 * 1024, &registers);
    if (result != G2D_OK) return result;
    result = gpu_mmio_map(&pci, 0, 2U * 1024 * 1024, ggms * 1024 * 1024, &table);
    if (result != G2D_OK) return result;
    pci_         = pci;
    pci_command_ = uint16_t(command);
    mmio_        = static_cast<volatile uint32_t *>(registers);
    io_          = transport
                       ? *transport
                       : IntelRegisterIo{
                    this, [](void *p, uint32_t offset) { return static_cast<HaswellGpu *>(p)->mmio_[offset / 4]; },
                    [](void *p, uint32_t offset, uint32_t value) {
                        static_cast<HaswellGpu *>(p)->mmio_[offset / 4] = value;
                    },
                    [](void *) { return gpu_now_ns(); }, [](void *, uint64_t ns) { gpu_sleep_ns(ns); }};
    // Bit zero belongs exclusively to this owner. Do not cancel a prior owner
    // or mistake its preexisting acknowledgement for our own power transition.
    if ((read(kForcewake) | read(kAck)) & 1) return G2D_BUSY;
    acquired_ = power_ = true;
    running_ = fault_          = false;
    firmware_output_preserved_ = false;
    firmware_output_restored_  = false;
    firmware_frame_saved_      = false;
    firmware_table_            = static_cast<volatile uint32_t *>(table);
    firmware_table_bytes_      = ggms * 1024 * 1024;
    present_sequence_          = 0;
    scanout_damage_[0] = scanout_damage_[1] = {};
    pending_                   = {};
    render_enabled_ = pending_render_ = false;
    write(kForcewake, 0x00010001);
    result = wait_ack(1);
    if (result != G2D_OK) return result;
    if ((read(0x2203c) & 1) || (read(0x2229c) & (1U << 9))) return G2D_BUSY;
    // The fixed private range stays below the 512-MiB ring-address limit. It
    // must be entirely invalid; valid scratch/firmware mappings are not reclaimed.
    result = arena_.initialize(IntelGeneration::Haswell, table, ggms * 1024 * 1024, kArenaFirst, kArenaPages,
                               invalidate, this);
    if (result != G2D_OK) return result;
    // PCI status contains RW1C bits. Never echo the upper 16 bits when enabling bus mastering.
    gpu_pci_write32(&pci_, 4, command | 4);
    if ((gpu_pci_read32(&pci_, 4) & 7) != ((command | 4) & 7)) return lose(G2D_DEVICE_LOST);
    result = arena_.allocate(64 * 1024, &commands_);
    if (result == G2D_OK) result = arena_.allocate(4096, &status_);
    if (result == G2D_OK) result = ring_.start(io_, *commands_, *status_);
    if (result == G2D_OK) running_ = true;
    return result;
}

bool HaswellGpu::owns(const IntelSurface *surface) const
{
    for (auto *p = surfaces_; p; p = p->next)
        if (p == surface) return true;
    return false;
}

G2DStatus HaswellGpu::create(const G2DSurfaceDesc &desc, IntelSurface **surface)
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
    // DMA allocation zeroes through the CPU mapping. Publish those cache
    // lines before any GPU write, even when a full overwrite needs no upload.
    synchronize(p->allocation->memory.data, p->allocation->memory.bytes);
    p->desc   = desc;
    p->linear = {p->allocation->address, p->allocation->memory.bytes, desc.width, desc.height, pitch, desc.format};
    p->next   = surfaces_;
    surfaces_ = p;
    *surface  = p;
    return G2D_OK;
}

G2DStatus HaswellGpu::idle()
{
    if (!healthy()) return G2D_DEVICE_LOST;
    if (!(read(kAck) & 1)) return lose(G2D_DEVICE_LOST);
    return pending_.sequence ? wait(pending_) : G2D_OK;
}

G2DStatus HaswellGpu::release(IntelSurface *surface)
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

G2DStatus HaswellGpu::upload(IntelSurface *surface, const G2DSurfaceView &source)
{
    return upload_region(surface, source, {0, 0, source.desc.width, source.desc.height});
}

G2DStatus HaswellGpu::upload_region(IntelSurface *surface, const G2DSurfaceView &source, const G2DRect &rect)
{
    GraphicsPerfScope performance(GFXPERF_INTEL_UPLOAD);
    if (!owns(surface) || !valid_view(source) || !(source.access & G2D_ACCESS_READ) ||
        source.desc.width != surface->desc.width || source.desc.height != surface->desc.height ||
        source.desc.format != surface->desc.format || source.desc.alpha_mode != surface->desc.alpha_mode ||
        !valid_rect(rect, source.desc))
        return G2D_INVALID;
    G2DStatus result = idle();
    if (result != G2D_OK) return result;
    auto *out = static_cast<uint8_t *>(surface->allocation->memory.data) + uint64_t(rect.y) * surface->linear.pitch +
                uint64_t(rect.x) * 4;
    auto *in = static_cast<const uint8_t *>(source.pixels) + uint64_t(rect.y) * source.desc.stride_bytes +
               uint64_t(rect.x) * 4;
    // Edge cache lines may still hold pixels from an older CPU mapping while
    // their untouched neighbours were written by the GPU. Invalidate before
    // partial stores, then flush only the changed rows before the next batch.
    if (rect.x || rect.y || rect.width != source.desc.width || rect.height != source.desc.height)
        synchronize(out, surface->linear.pitch, uint64_t(rect.width) * 4, rect.height);
    for (uint32_t y = 0; y < rect.height; ++y)
        memcpy(out + uint64_t(y) * surface->linear.pitch, in + uint64_t(y) * source.desc.stride_bytes,
               uint64_t(rect.width) * 4);
    synchronize(out, surface->linear.pitch, uint64_t(rect.width) * 4, rect.height);
    performance.finish(true, uint64_t(rect.width) * rect.height * 4);
    return G2D_OK;
}

G2DStatus HaswellGpu::download(IntelSurface *surface, const G2DRect &rect, G2DSurfaceView &target)
{
    GraphicsPerfScope performance(GFXPERF_INTEL_DOWNLOAD);
    if (!owns(surface) || !valid_view(target) || !(target.access & G2D_ACCESS_WRITE) ||
        target.desc.width != rect.width || target.desc.height != rect.height ||
        target.desc.format != surface->desc.format || target.desc.alpha_mode != surface->desc.alpha_mode ||
        !valid_rect(rect, surface->desc))
        return G2D_INVALID;
    G2DStatus result = idle();
    if (result != G2D_OK) return result;
    auto *out = static_cast<uint8_t *>(target.pixels);
    auto *in  = static_cast<const uint8_t *>(surface->allocation->memory.data) +
               uint64_t(rect.y) * surface->linear.pitch + uint64_t(rect.x) * 4;
    synchronize(in, surface->linear.pitch, uint64_t(rect.width) * 4, rect.height);
    for (uint32_t y = 0; y < rect.height; ++y)
        memcpy(out + uint64_t(y) * target.desc.stride_bytes, in + uint64_t(y) * surface->linear.pitch,
               uint64_t(rect.width) * 4);
    performance.finish(true, uint64_t(rect.width) * rect.height * 4);
    return G2D_OK;
}

G2DStatus HaswellGpu::submit(const uint32_t *words, uint32_t count, G2DDriverFence ticket)
{
    if (!healthy()) return G2D_DEVICE_LOST;
    if (!(read(kAck) & 1)) return lose(G2D_DEVICE_LOST);
    if (pending_.sequence) return G2D_BUSY;
    G2DStatus result = ring_.submit(words, count, ticket);
    if (result == G2D_OK || result == G2D_PENDING)
    {
        pending_        = ticket;
        pending_render_ = false;
        return G2D_PENDING;
    }
    if (result == G2D_TIMED_OUT || result == G2D_DEVICE_LOST) return lose(result);
    return result;
}

G2DStatus HaswellGpu::enable_render()
{
    if (!healthy()) return G2D_DEVICE_LOST;
    if (render_enabled_) return G2D_OK;
    if (pending_.sequence || display_.configured()) return G2D_BUSY;
    if (!(read(kAck) & 1)) return lose(G2D_DEVICE_LOST);
    // Gen7.5 forcewake MT covers GT/render. An active or virtual-context RCS
    // belongs to firmware/another owner and must not be reinterpreted as GGTT.
    if ((read(0x203c) & 1) || (read(0x229c) & ((1U << 15) | (1U << 9)))) return G2D_UNSUPPORTED;
    G2DStatus result = render_commands_ ? G2D_OK : arena_.allocate(256 * 1024, &render_commands_);
    if (result == G2D_OK && !render_status_) result = arena_.allocate(4096, &render_status_);
    if (result != G2D_OK) return result;
    // From the first render-ring write onward all allocations remain pinned
    // until both rings acknowledge stop. A failed start is not safe to retry.
    result = render_.start(io_, *render_commands_, *render_status_);
    if (result != G2D_OK) return lose(result);
    render_enabled_ = true;
    return G2D_OK;
}

G2DStatus HaswellGpu::disable_render()
{
    if (!healthy() || !(read(kAck) & 1)) return lose(G2D_DEVICE_LOST);
    if (pending_.sequence || display_.configured()) return G2D_BUSY;
    if (!render_enabled_) return G2D_OK;
    const G2DStatus stopped = render_.stop();
    if (stopped != G2D_OK) return lose(stopped);
    render_enabled_ = pending_render_ = false;
    IntelGttAllocation **allocations[]{&compute_, &render_status_, &render_commands_};
    for (auto **allocation : allocations)
    {
        if (!*allocation) continue;
        const G2DStatus released = arena_.release(*allocation);
        if (released != G2D_OK) return lose(released);
        *allocation = nullptr;
    }
    return G2D_OK;
}

G2DStatus HaswellGpu::prepare_compute(uint32_t pages, IntelComputeStorage *storage)
{
    if (!storage || !pages || pages > G2D_MAX_COMMANDS * 2) return G2D_INVALID;
    *storage = {};
    if (!healthy()) return G2D_DEVICE_LOST;
    if (!render_enabled_) return G2D_UNSUPPORTED;
    if (pending_.sequence) return G2D_BUSY; // Never mutate an accepted batch's heap.
    if (!(read(kAck) & 1)) return lose(G2D_DEVICE_LOST);
    if (!compute_ || compute_->pages < pages)
    {
        IntelGttAllocation *replacement{};
        G2DStatus           result = arena_.allocate(pages * 4096, &replacement);
        if (result != G2D_OK) return result;
        result = arena_.release(compute_);
        if (result != G2D_OK) return lose(result);
        compute_ = replacement;
    }
    *storage = {compute_->address, uint64_t(compute_->pages) * 4096, compute_->memory.data};
    return G2D_OK;
}

G2DStatus HaswellGpu::submit_render(const uint32_t *words, uint32_t count, G2DDriverFence ticket)
{
    if (!healthy()) return G2D_DEVICE_LOST;
    if (!render_enabled_ || !compute_) return G2D_UNSUPPORTED;
    if (!(read(kAck) & 1)) return lose(G2D_DEVICE_LOST);
    if (pending_.sequence) return G2D_BUSY;
    // Clean every immutable descriptor/CURBE/program page before the sole RCS
    // tail publication. All surface CPU writes were cleaned by upload().
    synchronize(compute_->memory.data, compute_->memory.bytes);
    const G2DStatus result = render_.submit(words, count, ticket);
    if (result == G2D_OK || result == G2D_PENDING)
    {
        pending_        = ticket;
        pending_render_ = true;
        return G2D_PENDING;
    }
    return result == G2D_TIMED_OUT || result == G2D_DEVICE_LOST ? lose(result) : result;
}

G2DStatus HaswellGpu::poll(G2DDriverFence ticket)
{
    if (!healthy() || !(read(kAck) & 1)) return lose(G2D_DEVICE_LOST);
    G2DStatus result = pending_render_ ? render_.poll(ticket) : ring_.poll(ticket);
    if (result == G2D_OK && ticket.device_generation == pending_.device_generation &&
        ticket.sequence == pending_.sequence)
        pending_ = {};
    if (result == G2D_TIMED_OUT || result == G2D_DEVICE_LOST) return lose(result);
    return result;
}

G2DStatus HaswellGpu::wait(G2DDriverFence ticket)
{
    G2DStatus result;
    while ((result = poll(ticket)) == G2D_PENDING)
        io_.sleep(io_.context, 100000);
    return result;
}

G2DStatus HaswellGpu::stop()
{
    if (!acquired_) return G2D_OK;
    if (commands_ && !(read(kAck) & 1)) return lose(G2D_DEVICE_LOST);
    bool display_frame_saved = !display_.has_private_front() || firmware_frame_saved_;
    if (display_.configured() && display_.has_private_front() && !firmware_frame_saved_ && healthy() &&
        display_.validate() == G2D_OK &&
        present_sequence_ != ~uint64_t(0))
    {
        uint32_t        words[16]{};
        IntelBltEncoder encoder(IntelGeneration::Haswell, words, 16);
        const auto     &target = display_.target();
        const auto     &source = display_.active_scanout();
        G2DStatus       copy_status = encoder.copy(target, 0, 0, source, {0, 0, target.width, target.height});
        if (copy_status == G2D_OK) copy_status = encoder.finish(false);
        const G2DDriverFence ticket{~uint64_t(76), ++present_sequence_};
        if (copy_status == G2D_OK) copy_status = submit(words, encoder.count(), ticket);
        if (copy_status == G2D_OK || copy_status == G2D_PENDING) copy_status = wait(ticket);
        display_frame_saved = copy_status == G2D_OK;
        if (display_frame_saved) firmware_frame_saved_ = true;
    }
    G2DStatus result = render_.stop();
    if (result != G2D_OK) return result;
    result = ring_.stop();
    if (result != G2D_OK) return result; // Faulted in-flight DMA remains pinned, including forcewake.
    running_ = false;
    if (display_.configured() && display_.needs_firmware_restore())
    {
        result = display_.restore_firmware();
        if (result != G2D_OK) return result; // Display DMA still owns the scanout pages.
    }
    const bool firmware_restored = !display_.configured() || display_.validate() == G2D_OK;
    firmware_output_preserved_   = display_frame_saved && firmware_restored;
    result   = arena_.close_after_stop();
    if (result != G2D_OK) return result;
    display_.close_after_stop();
    firmware_table_       = nullptr;
    firmware_table_bytes_ = 0;
    commands_ = status_ = nullptr;
    render_commands_ = render_status_ = compute_ = nullptr;
    render_enabled_ = pending_render_ = false;
    while (surfaces_)
    {
        auto *p   = surfaces_;
        surfaces_ = p->next;
        free(p);
    }
    if (power_)
    {
        write(kForcewake, 0x00010000);
        result = wait_ack(0);
        if (result != G2D_OK) return result;
        power_ = false;
    }
    gpu_pci_write32(&pci_, 4, pci_command_);
    acquired_ = fault_ = false;
    pending_           = {};
    firmware_output_restored_ = firmware_restored;
    return G2D_OK;
}

G2DStatus HaswellGpu::configure_display(const G2DSurfaceDesc &desc, uint64_t aperture_physical)
{
    if (!healthy()) return G2D_DEVICE_LOST;
    G2DStatus result = idle();
    if (result != G2D_OK) return result;
    result = display_.configure(pci_, io_, firmware_table_, firmware_table_bytes_, kArenaFirst, kArenaPages, arena_,
                                desc, aperture_physical, render_enabled_);
    if (result == G2D_DEVICE_LOST || result == G2D_TIMED_OUT) return lose(result);
    if (result == G2D_OK) scanout_damage_[0] = scanout_damage_[1] = {0, 0, desc.width, desc.height};
    return result;
}

G2DStatus HaswellGpu::present(IntelSurface *surface, const G2DRect *damage)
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
    const G2DRect changed =
        damage && valid_rect(*damage, surface->desc) ? *damage : G2DRect{0, 0, target.width, target.height};
    // Each private slot can be older than the last displayed version. Accumulate
    // every accepted change for BOTH slots and retire a slot's debt only after
    // its copy and live-address-confirmed flip succeed. No source is retained.
    for (auto &stale : scanout_damage_)
        stale = unite(stale, changed);
    const uint32_t back = display_.back_scanout_index();
    const G2DRect     area = scanout_damage_[back];
    GraphicsPerfScope copy_performance(GFXPERF_INTEL_COPY);
    const bool      initialize_scanout = display_.needs_initial_copy(back);
    uint32_t        words[32]{};
    IntelBltEncoder encoder(IntelGeneration::Haswell, words, 32);
    if (initialize_scanout)
    {
        IntelLinearSurface padded_target = target, padded_scanout = display_.scanout(back);
        padded_target.width = padded_scanout.width = target.pitch / 4;
        result = encoder.copy(padded_scanout, 0, 0, padded_target,
                              {0, 0, padded_target.width, target.height});
    }
    if (result == G2D_OK) result = encoder.copy(display_.scanout(back), area.x, area.y, surface->linear, area);
    if (result == G2D_OK) result = encoder.finish(false);
    // Internal display tickets are disjoint from the ABI queue and startup test.
    const G2DDriverFence ticket{~uint64_t(76), ++present_sequence_};
    if (result == G2D_OK) result = submit(words, encoder.count(), ticket);
    if (result == G2D_OK || result == G2D_PENDING) result = wait(ticket);
    copy_performance.finish(result == G2D_OK,
                            result == G2D_OK ? uint64_t(area.width) * area.height * 4 +
                                                   (initialize_scanout ? uint64_t(target.pitch) * target.height : 0)
                                             : 0);
    if (result != G2D_OK) return result;
    if (initialize_scanout) display_.mark_scanout_initialized(back);
    result = display_.validate();
    GraphicsPerfScope flip_performance(GFXPERF_INTEL_FLIP);
    if (result == G2D_OK) result = display_.flip_to_scanout(back);
    if (result == G2D_OK) scanout_damage_[back] = {};
    flip_performance.finish(result == G2D_OK);
    performance.finish(result == G2D_OK);
    return result == G2D_DEVICE_LOST || result == G2D_TIMED_OUT ? lose(result) : result;
}
} // namespace gpu
