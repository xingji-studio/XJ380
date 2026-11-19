#include "intel_display.h"

extern "C" void *malloc(__SIZE_TYPE__);
extern "C" void  free(void *);

namespace gpu {
namespace {
// Intel HSW PRM vol. 2c pp. 478, 481, 514-515, 579, 629, 637, 717-729;
// vol. 11a, Primary Plane. These are hardware facts, not i915 implementation.
constexpr uint32_t kEnable = 1U << 31, kWellState = 1U << 30;
constexpr uint32_t kPrimary = 0x70180, kStride = 0x70188, kOffset = 0x701a4, kLive = 0x701ac;
constexpr uint32_t kSource = 0x6001c, kPower = 0x45400;
constexpr uint32_t kFbc = 0x43208, kIps = 0x43408, kPsr = 0x64800, kPsrState = 0x64840;
} // namespace

void HaswellBootDisplay::remember(uint32_t offset, uint32_t value, uint32_t mask)
{
    registers_[register_count_++] = {offset, value & mask, mask};
}

G2DStatus HaswellBootDisplay::configure(const GpuPciDevice &pci, const IntelRegisterIo &io, volatile uint32_t *table,
                                        uint32_t table_bytes, uint32_t private_first, uint32_t private_pages,
                                        const G2DSurfaceDesc &desc, uint64_t aperture_physical)
{
    if (configured()) return G2D_BUSY;
    const auto &bar = pci.bars[2];
    if (!io.read || !table || (uintptr_t(table) & 3) || !table_bytes || (table_bytes & 3) || !bar.memory ||
        !bar.address || !bar.bytes || aperture_physical < bar.address || aperture_physical - bar.address >= bar.bytes ||
        !desc.width || !desc.height || desc.width > 8176 || desc.height > 4096 ||
        desc.stride_bytes < uint64_t(desc.width) * 4 || desc.stride_bytes > 32767 || (desc.stride_bytes & 63) ||
        desc.alpha_mode != G2D_ALPHA_STRAIGHT || (desc.format != G2D_RGBA8888 && desc.format != G2D_BGRA8888))
        return G2D_UNSUPPORTED;
    const uint64_t address = aperture_physical - bar.address, bytes = desc.stride_bytes * desc.height;
    if ((address & 4095) || bytes > 32U * 1024 * 1024 || bytes > bar.bytes - address ||
        address >= uint64_t(table_bytes / 4) * 4096 || bytes > uint64_t(table_bytes / 4) * 4096 - address)
        return G2D_UNSUPPORTED;
    const uint32_t first = uint32_t(address / 4096), pages = uint32_t((bytes + 4095) / 4096);
    if (first < uint64_t(private_first) + private_pages && private_first < uint64_t(first) + pages)
        return G2D_UNSUPPORTED; // Never reinterpret a private render/guard page as scanout.

    const auto     read    = [&](uint32_t offset) { return io.read(io.context, offset); };
    const uint32_t control = read(kPrimary), format = (control >> 26) & 15, power = read(kPower);
    if (!(control & kEnable) || (control & ((1U << 15) | (1U << 10) | (1U << 9))) ||
        format != (desc.format == G2D_BGRA8888 ? 6U : 14U) || read(kStride) != desc.stride_bytes || read(kOffset) ||
        read(kLive) != address || read(kSource) != ((desc.width - 1) << 16 | (desc.height - 1)) ||
        (read(kFbc) & kEnable) || (read(kIps) & kEnable) || (read(kPsr) & kEnable) || (read(kPsrState) & (7U << 29)) ||
        (read(0x203c) & 1))
        return G2D_UNSUPPORTED;
    // Preserve firmware color policy, but refuse any additional visible plane.
    // B/C registers are in the switchable well: never read them while it is off.
    const uint32_t cursor = read(0x70080), sprite = read(0x70280);
    if ((cursor & 0x3f) || (sprite & kEnable)) return G2D_UNSUPPORTED;
    register_count_ = 0;
    remember(kPower, power, kWellState);
    if (power & kWellState)
        for (uint32_t base = 0x71000; base <= 0x72000; base += 0x1000)
        {
            const uint32_t primary = read(base + 0x180), cur = read(base + 0x80), spr = read(base + 0x280);
            if ((primary & kEnable) || (cur & 0x3f) || (spr & kEnable)) return G2D_UNSUPPORTED;
            remember(base + 0x180, primary);
            remember(base + 0x80, cur);
            remember(base + 0x280, spr);
        }
    remember(kPrimary, control);
    remember(kStride, uint32_t(desc.stride_bytes));
    remember(kOffset, 0);
    remember(kLive, uint32_t(address));
    remember(kSource, (desc.width - 1) << 16 | (desc.height - 1));
    remember(kFbc, 0, kEnable);
    remember(kIps, 0, kEnable);
    remember(kPsr, 0, kEnable);
    remember(kPsrState, 0, 7U << 29);
    remember(0x203c, 0, 1);
    remember(0x70080, cursor);
    remember(0x70280, sprite);

    auto *entries = static_cast<uint32_t *>(malloc(uint64_t(pages) * 4));
    if (!entries) return G2D_NO_MEMORY;
    for (uint32_t i = 0; i < pages; ++i)
    {
        entries[i] = table[first + i];
        if (!(entries[i] & 1))
        {
            free(entries);
            return G2D_UNSUPPORTED;
        }
    }
    io_      = io;
    table_   = table;
    entries_ = entries;
    first_   = first;
    pages_   = pages;
    target_  = {address, bytes, desc.width, desc.height, uint32_t(desc.stride_bytes), desc.format};
    // Recheck after allocation/snapshotting; no device writes were made on rejection.
    const G2DStatus result = validate();
    if (result != G2D_OK) close_after_stop();
    return result;
}

G2DStatus HaswellBootDisplay::validate() const
{
    if (!configured()) return G2D_UNSUPPORTED;
    for (uint32_t i = 0; i < register_count_; ++i)
    {
        const auto &reg = registers_[i];
        if ((io_.read(io_.context, reg.offset) & reg.mask) != reg.value) return G2D_DEVICE_LOST;
    }
    for (uint32_t i = 0; i < pages_; ++i)
        if (table_[first_ + i] != entries_[i]) return G2D_DEVICE_LOST;
    return G2D_OK;
}

void HaswellBootDisplay::close_after_stop()
{
    free(entries_);
    entries_ = nullptr;
    table_   = nullptr;
    target_  = {};
    first_ = pages_ = register_count_ = 0;
}
} // namespace gpu
