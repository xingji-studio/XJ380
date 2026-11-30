#include "intel_skylake_device.h"
#include "intel_cache.h"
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

void synchronize(const void *data, uint64_t pitch, uint64_t row_bytes, uint32_t rows, bool optimized)
{
    GraphicsPerfScope performance(GFXPERF_INTEL_SYNC);
    const uint64_t bytes = intel_cache_lines(data, pitch, row_bytes, rows, [optimized](uintptr_t p) {
        if (optimized)
            __asm__ volatile("clflushopt (%0)" : : "r"(p) : "memory");
        else
            __asm__ volatile("clflush (%0)" : : "r"(p) : "memory");
    });
    // CLFLUSHOPT needs an explicit completion fence before DMA publication or
    // CPU readback. Preserve the CPU load/store barrier of the old path too.
    if (optimized) __asm__ volatile("sfence" : : : "memory");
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
    firmware_output_restored_  = false;
    firmware_frame_saved_      = false;
    firmware_table_            = static_cast<volatile uint64_t *>(table);
    firmware_table_bytes_      = table_bytes;
    present_sequence_          = 0;
    scanout_damage_[0] = scanout_damage_[1] = {};
    flushopt_                  = intel_cpu_flushopt();
    write_serial_fmt("gpu skylake: cache-line=64 writeback=%s\n", flushopt_ ? "clflushopt" : "clflush");
    pending_                   = {};
    render_enabled_ = pending_render_ = false;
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
    // DMA allocation zeroes through the CPU mapping. Publish those cache
    // lines before any GPU write, even when a full overwrite needs no upload.
    const auto &memory = p->allocation->memory;
    synchronize(memory.data, memory.bytes, memory.bytes, 1, flushopt_);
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
    return upload_region(surface, source, {0, 0, source.desc.width, source.desc.height});
}

G2DStatus SkylakeGpu::upload_region(IntelSurface *surface, const G2DSurfaceView &source, const G2DRect &rect)
{
    return upload_regions(surface, source, &rect, 1);
}

G2DStatus SkylakeGpu::upload_regions(IntelSurface *surface, const G2DSurfaceView &source, const G2DRect *regions,
                                     uint32_t count)
{
    GraphicsPerfScope performance(GFXPERF_INTEL_UPLOAD);
    if (!owns(surface) || !regions || !count || count > G2D_UPLOAD_MAX_REGIONS ||
        !valid_view(source) || !(source.access & G2D_ACCESS_READ) ||
        source.desc.width != surface->desc.width || source.desc.height != surface->desc.height ||
        source.desc.format != surface->desc.format || source.desc.alpha_mode != surface->desc.alpha_mode)
        return G2D_INVALID;
    for (uint32_t i = 0; i < count; ++i)
        if (!g2d_damage_valid(regions[i], source.desc)) return G2D_INVALID;
    const G2DStatus result = idle();
    if (result != G2D_OK) return result;

    uint64_t bytes = 0;
    for (uint32_t i = 0; i < count; ++i)
    {
        const auto &rect = regions[i];
        const uint64_t row_bytes = uint64_t(rect.width) * 4;
        auto *out = static_cast<uint8_t *>(surface->allocation->memory.data) +
                    uint64_t(rect.y) * surface->linear.pitch + uint64_t(rect.x) * 4;
        const auto *in = static_cast<const uint8_t *>(source.pixels) +
                         uint64_t(rect.y) * source.desc.stride_bytes + uint64_t(rect.x) * 4;
        // Invalidate edge lines that may contain GPU pixels outside the region.
        // A full overwrite needs only the final writeback.
        if (rect.width != source.desc.width || rect.height != source.desc.height)
            synchronize(out, surface->linear.pitch, row_bytes, rect.height, flushopt_);
        for (uint32_t y = 0; y < rect.height; ++y)
            memcpy(out + uint64_t(y) * surface->linear.pitch, in + uint64_t(y) * source.desc.stride_bytes, row_bytes);
        synchronize(out, surface->linear.pitch, row_bytes, rect.height, flushopt_);
        bytes += row_bytes * rect.height;
    }
    performance.finish(true, bytes);
    return G2D_OK;
}

G2DStatus SkylakeGpu::download(IntelSurface *surface, const G2DRect &rect, G2DSurfaceView &target)
{
    GraphicsPerfScope performance(GFXPERF_INTEL_DOWNLOAD);
    if (!owns(surface) || !valid_view(target) || !(target.access & G2D_ACCESS_WRITE) ||
        target.desc.width != rect.width || target.desc.height != rect.height ||
        target.desc.format != surface->desc.format || target.desc.alpha_mode != surface->desc.alpha_mode ||
        !g2d_damage_valid(rect, surface->desc))
        return G2D_INVALID;
    G2DStatus result = idle();
    if (result != G2D_OK) return result;
    auto *out = static_cast<uint8_t *>(target.pixels);
    auto *in  = static_cast<const uint8_t *>(surface->allocation->memory.data) +
                uint64_t(rect.y) * surface->linear.pitch + uint64_t(rect.x) * 4;
    synchronize(in, surface->linear.pitch, uint64_t(rect.width) * 4, rect.height, flushopt_);
    for (uint32_t y = 0; y < rect.height; ++y)
        memcpy(out + uint64_t(y) * target.desc.stride_bytes,
               in + uint64_t(y) * surface->linear.pitch,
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
        pending_        = ticket;
        pending_render_ = false;
        return G2D_PENDING;
    }
    if (result == G2D_TIMED_OUT || result == G2D_DEVICE_LOST) return lose(result);
    return result;
}

G2DStatus SkylakeGpu::enable_render()
{
    if (!healthy()) return G2D_DEVICE_LOST;
    if (render_enabled_) return G2D_OK;
    if (pending_.sequence || display_.configured()) return G2D_BUSY;
    if (!awake()) return lose(G2D_DEVICE_LOST);
    // Never cancel enabled firmware work, pending Execlists, PPGTT or a reset
    // owned by somebody else. Direct->Execlists is performed by the independent
    // RCS owner only after the required ready/Render-reset acknowledgement.
    const uint32_t control = read(0x203c), mode = read(0x229c), execlist = read(0x2234);
    const uint32_t reset = read(0x20d0), gdrst = read(0x941c);
    write_serial_fmt("gpu skylake: RCS admission control=%x mode=%x execlist=%x reset=%x gdrst=%x\n", control, mode,
                     execlist, reset, gdrst);
    if ((control & 1) || (mode & (1U << 9)) || (execlist & 0xc01c) || (reset & 3) || (gdrst & 0x3ff))
        return G2D_UNSUPPORTED;
    G2DStatus result = render_commands_ ? G2D_OK : arena_.allocate(256 * 1024, &render_commands_);
    if (result == G2D_OK && !render_context_) result = arena_.allocate(20 * 4096, &render_context_);
    if (result == G2D_OK && !render_status_) result = arena_.allocate(4096, &render_status_);
    if (result != G2D_OK) return result; // Partial allocations are retained for a safe retry or stop.
    result = render_.start(io_, *render_commands_, *render_context_, *render_status_);
    if (result != G2D_OK) return lose(result);
    render_enabled_ = true;
    return G2D_OK;
}

G2DStatus SkylakeGpu::disable_render()
{
    if (!healthy()) return G2D_DEVICE_LOST;
    if (!awake()) return lose(G2D_DEVICE_LOST);
    if (pending_.sequence) return G2D_BUSY;
    if (!render_enabled_) return G2D_OK;
    const G2DStatus stopped = render_.stop();
    if (stopped != G2D_OK) return lose(stopped);
    // The Render-only reset retired the cached logical context. Its backing
    // pages can now be unmapped without touching BCS or the firmware GGTT.
    render_enabled_ = pending_render_ = false;
    IntelGttAllocation **allocations[]{&compute_, &render_status_, &render_context_, &render_commands_};
    for (auto **allocation : allocations)
    {
        if (!*allocation) continue;
        const G2DStatus released = arena_.release(*allocation);
        if (released != G2D_OK) return lose(released);
        *allocation = nullptr;
    }
    return G2D_OK;
}

G2DStatus SkylakeGpu::prepare_compute(uint32_t pages, IntelComputeStorage *storage)
{
    if (!storage || !pages || pages > G2D_MAX_COMMANDS * 2) return G2D_INVALID;
    *storage = {};
    if (!healthy()) return G2D_DEVICE_LOST;
    if (!render_enabled_) return G2D_UNSUPPORTED;
    if (pending_.sequence) return G2D_BUSY;
    if (!awake()) return lose(G2D_DEVICE_LOST);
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

G2DStatus SkylakeGpu::submit_render(const uint32_t *words, uint32_t count, G2DDriverFence ticket,
                                   uint64_t compute_address, uint32_t compute_pages)
{
    if (!healthy()) return G2D_DEVICE_LOST;
    if (!render_enabled_) return G2D_UNSUPPORTED;
    if (!awake()) return lose(G2D_DEVICE_LOST);
    if (pending_.sequence) return G2D_BUSY;
    if (bool(count) != bool(compute_pages) || (!compute_pages && compute_address)) return G2D_INVALID;
    if (compute_pages)
    {
        if (!compute_ || (compute_address & 4095) || compute_address < compute_->address) return G2D_INVALID;
        const uint64_t offset = compute_address - compute_->address;
        const uint64_t bytes  = uint64_t(compute_pages) * 4096;
        const uint64_t limit  = uint64_t(compute_->pages) * 4096;
        if (offset >= limit || bytes > limit - offset) return G2D_INVALID;
        synchronize(static_cast<const uint8_t *>(compute_->memory.data) + offset, bytes, bytes, 1, flushopt_);
    }
    const G2DStatus result = render_.submit(words, count, ticket);
    if (result == G2D_OK || result == G2D_PENDING)
    {
        pending_        = ticket;
        pending_render_ = true;
        return G2D_PENDING;
    }
    return result == G2D_TIMED_OUT || result == G2D_DEVICE_LOST ? lose(result) : result;
}

G2DStatus SkylakeGpu::poll(G2DDriverFence ticket)
{
    if (!healthy() || !awake()) return lose(G2D_DEVICE_LOST);
    G2DStatus result = pending_render_ ? render_.poll(ticket) : ring_.poll(ticket);
    if (result == G2D_OK && ticket.device_generation == pending_.device_generation &&
        ticket.sequence == pending_.sequence)
        pending_ = {};
    if (result == G2D_TIMED_OUT || result == G2D_DEVICE_LOST) return lose(result);
    return result;
}

G2DStatus SkylakeGpu::wait(G2DDriverFence ticket)
{
    // Small BCS copies commonly complete before a scheduler tick. Give them a
    // bounded observation window before sleeping, without extending any device
    // deadline or turning a stuck clock/device into an unbounded busy wait.
    const uint64_t began = io_.now(io_.context);
    uint32_t probes = 0;
    G2DStatus result;
    while ((result = poll(ticket)) == G2D_PENDING)
    {
        const uint64_t now = io_.now(io_.context);
        if (probes < 32 && now >= began && now - began < 200000)
        {
            ++probes;
            __asm__ volatile("pause" : : : "memory");
        }
        else
            io_.sleep(io_.context, 100000);
    }
    return result;
}

G2DStatus SkylakeGpu::stop()
{
    if (!acquired_) return G2D_OK;
    if (commands_ && !awake()) return lose(G2D_DEVICE_LOST);
    if (pending_.sequence && healthy())
    {
        const G2DStatus result = wait(pending_);
        if (result != G2D_OK) return result;
    }
    // Withdraw the worker's cursor leases and retire display fetches before any
    // arena teardown, independently of RCS/BCS completion or primary flips.
    const G2DStatus cursor_stopped = display_.stop_cursor();
    if (cursor_stopped != G2D_OK) return cursor_stopped;
    bool display_frame_saved = !display_.has_private_front() || firmware_frame_saved_;
    if (display_.configured() && display_.has_private_front() && !firmware_frame_saved_ && healthy() &&
        display_.validate() == G2D_OK &&
        present_sequence_ != ~uint64_t(0))
    {
        uint32_t        words[16]{};
        IntelBltEncoder encoder(IntelGeneration::Skylake, words, 16);
        const auto     &target = display_.target();
        const auto     &source = display_.active_scanout();
        G2DStatus       copy_status = encoder.copy(target, 0, 0, source, {0, 0, target.width, target.height});
        if (copy_status == G2D_OK) copy_status = encoder.finish(false);
        const G2DDriverFence ticket{~uint64_t(93), ++present_sequence_};
        if (copy_status == G2D_OK) copy_status = submit(words, encoder.count(), ticket);
        if (copy_status == G2D_OK || copy_status == G2D_PENDING) copy_status = wait(ticket);
        display_frame_saved = copy_status == G2D_OK;
        if (display_frame_saved) firmware_frame_saved_ = true;
    }
    G2DStatus result           = render_.stop();
    if (result == G2D_OK) result = ring_.stop();
    if (result != G2D_OK)
    {
        firmware_output_preserved_ = false;
        return result;
    }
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
    render_commands_ = render_context_ = render_status_ = compute_ = nullptr;
    render_enabled_ = pending_render_ = false;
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
    firmware_output_restored_ = firmware_restored;
    return G2D_OK;
}

G2DStatus SkylakeGpu::configure_display(const G2DSurfaceDesc &desc, uint64_t aperture_physical)
{
    if (!healthy()) return G2D_DEVICE_LOST;
    G2DStatus result = idle();
    if (result != G2D_OK) return result;
    result = display_.configure(pci_, io_, firmware_table_, firmware_table_bytes_, kArenaFirst, kArenaPages, arena_,
                                desc, aperture_physical, render_enabled_);
    if (result == G2D_DEVICE_LOST || result == G2D_TIMED_OUT) return lose(result);
    if (result == G2D_OK)
        for (auto &damage : scanout_damage_)
        {
            damage = {};
            damage.add({0, 0, desc.width, desc.height});
        }
    return result;
}

G2DStatus SkylakeGpu::present(IntelSurface *surface, const G2DRect *regions, uint32_t count)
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
    const auto changed = g2d_display_damage(surface->desc, regions, count);
    // The back slot can be older than the last displayed version. Remember
    // every changed region until that slot's copy and confirmed flip retire.
    for (auto &stale : scanout_damage_) stale.add(changed);
    const uint32_t  back = display_.back_scanout_index();
    const auto     &damage = scanout_damage_[back];
    GraphicsPerfScope copy_performance(GFXPERF_INTEL_COPY);
    const bool initialize_scanout = display_.needs_initial_copy(back);
    // Each BLT copy uses at most 10 dwords, including the initial padding copy.
    uint32_t words[10 * (G2DScanoutDamage::capacity + 1) + 2]{};
    IntelBltEncoder encoder(IntelGeneration::Skylake, words, sizeof(words) / sizeof(words[0]));
    if (initialize_scanout)
    {
        IntelLinearSurface padded_target = target, padded_scanout = display_.scanout(back);
        padded_target.width = padded_scanout.width = target.pitch / 4;
        result = encoder.copy(padded_scanout, 0, 0, padded_target,
                              {0, 0, padded_target.width, target.height});
    }
    uint64_t copied_bytes = initialize_scanout ? uint64_t(target.pitch) * target.height : 0;
    for (uint32_t i = 0; result == G2D_OK && i < damage.count; ++i)
    {
        const auto &area = damage.regions[i];
        result = encoder.copy(display_.scanout(back), area.x, area.y, surface->linear, area);
        copied_bytes += g2d_damage_pixels(area) * 4;
    }
    if (result == G2D_OK) result = encoder.finish(false);
    const G2DDriverFence ticket{~uint64_t(93), ++present_sequence_};
    if (result == G2D_OK) result = submit(words, encoder.count(), ticket);
    if (result == G2D_OK || result == G2D_PENDING) result = wait(ticket);
    copy_performance.finish(result == G2D_OK, result == G2D_OK ? copied_bytes : 0);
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
