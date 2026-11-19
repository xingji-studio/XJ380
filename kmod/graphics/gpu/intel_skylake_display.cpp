#include "intel_skylake_display.h"

extern "C" void *malloc(__SIZE_TYPE__);
extern "C" void  free(void *);

namespace gpu {
namespace {
// SKL PRM Vol. 2c, pp. 559-607, 640-642, 690-693 and 861-870.
// Gen9 format, pitch units, alpha, rotation and SRD addresses differ from HSW.
// All observations are read-only and gated on the documented PG1/PG2 state.
constexpr uint32_t kEnable = 1U << 31, kPg1 = 1U << 28, kPg2 = 1U << 30;
constexpr uint32_t kPrimary = 0x70180, kStride = 0x70188, kOffset = 0x701a4, kLive = 0x701ac;
constexpr uint32_t kPosition = 0x7018c, kSize = 0x70190;
constexpr uint32_t kSource = 0x6001c, kPower = 0x45400;
constexpr uint32_t kFbc = 0x43208, kPsr = 0x6f800, kPsrState = 0x6f840, kDcState = 0x45504;
} // namespace

void SkylakeBootDisplay::remember(uint32_t offset, uint32_t value, uint32_t mask)
{
    registers_[register_count_++] = {offset, value & mask, mask};
}

G2DStatus SkylakeBootDisplay::configure(const GpuPciDevice &pci, const IntelRegisterIo &io, volatile uint64_t *table,
                                        uint32_t table_bytes, uint32_t private_first, uint32_t private_pages,
                                        const G2DSurfaceDesc &desc, uint64_t aperture_physical)
{
    if (configured()) return G2D_BUSY;
    const auto &bar = pci.bars[2];
    if (!io.read || !table || (uintptr_t(table) & 7) || !table_bytes || (table_bytes & 7) || !bar.memory ||
        !bar.address || !bar.bytes || aperture_physical < bar.address || aperture_physical - bar.address >= bar.bytes ||
        !desc.width || !desc.height || desc.width > 8176 || desc.height > 4096 ||
        desc.stride_bytes < uint64_t(desc.width) * 4 || desc.stride_bytes > 32767 || (desc.stride_bytes & 63) ||
        desc.alpha_mode != G2D_ALPHA_STRAIGHT || (desc.format != G2D_RGBA8888 && desc.format != G2D_BGRA8888))
        return G2D_UNSUPPORTED;
    const uint64_t address = aperture_physical - bar.address, bytes = desc.stride_bytes * desc.height;
    const uint64_t ggtt_bytes = uint64_t(table_bytes / 8) * 4096;
    if ((address & 4095) || bytes > 32U * 1024 * 1024 || bytes > bar.bytes - address || address >= ggtt_bytes ||
        bytes > ggtt_bytes - address)
        return G2D_UNSUPPORTED;
    const uint32_t first = uint32_t(address / 4096), pages = uint32_t((bytes + 4095) / 4096);
    if (first < uint64_t(private_first) + private_pages && private_first < uint64_t(first) + pages)
        return G2D_UNSUPPORTED;

    const auto     read  = [&](uint32_t offset) { return io.read(io.context, offset); };
    const uint32_t power = read(kPower), dc_state = read(kDcState);
    // DC5/DC6 can remove PG1 between observations. No gated display access is
    // allowed until the firmware state proves PG1 is static and powered.
    if (!(power & kPg1) || (dc_state & 3)) return G2D_UNSUPPORTED;
    const uint32_t control = read(kPrimary), stride = read(kStride);
    const uint32_t format = (control >> 24) & 15, order = (control >> 20) & 1;
    const uint32_t reject = (3U << 21) | (1U << 15) | (7U << 10) | (1U << 9) | (3U << 6) | (3U << 4) | 3U;
    const uint32_t size   = (desc.height - 1) << 16 | (desc.width - 1);
    if (!(control & kEnable) || (control & reject) || format != 4 || order != (desc.format == G2D_RGBA8888 ? 1U : 0U) ||
        stride != desc.stride_bytes / 64 || read(kOffset) || read(kPosition) || read(kSize) != size ||
        read(kLive) != address || read(kSource) != ((desc.width - 1) << 16 | (desc.height - 1)) ||
        (read(kFbc) & kEnable) || (read(kPsr) & (3U << 30)) || (read(kPsrState) & (7U << 29)) || (read(0x203c) & 1) ||
        (read(0x68180) & kEnable) || (read(0x68280) & kEnable))
        return G2D_UNSUPPORTED;
    const uint32_t cursor = read(0x70080), second = read(0x70280), third = read(0x70380);
    if ((cursor & 0x3f) || ((second | third) & kEnable)) return G2D_UNSUPPORTED;

    register_count_ = 0;
    remember(kPower, power, kPg1 | kPg2);
    remember(kDcState, dc_state, 3);
    if (power & kPg2)
    {
        // All three planes exist on each pipe. Do not assume Gen7's single
        // primary/sprite pair, or read PG2 registers while that well is off.
        for (uint32_t pipe = 0x71000; pipe <= 0x72000; pipe += 0x1000)
        {
            const uint32_t cur = read(pipe + 0x80);
            if (cur & 0x3f) return G2D_UNSUPPORTED;
            remember(pipe + 0x80, cur);
            for (uint32_t plane = 1; plane <= 3; ++plane)
            {
                const uint32_t offset = pipe + plane * 0x100 + 0x80, value = read(offset);
                if (value & kEnable) return G2D_UNSUPPORTED;
                remember(offset, value);
            }
        }
        for (uint32_t offset = 0x60800; offset <= 0x62800; offset += 0x1000)
        {
            const uint32_t srd = read(offset), status = read(offset + 0x40);
            if ((srd & (3U << 30)) || (status & (7U << 29))) return G2D_UNSUPPORTED;
            remember(offset, srd, 3U << 30);
            remember(offset + 0x40, status, 7U << 29);
        }
    }
    remember(kPrimary, control);
    remember(kStride, stride);
    remember(kPosition, 0);
    remember(kSize, size);
    remember(kOffset, 0);
    remember(kLive, uint32_t(address));
    remember(kSource, (desc.width - 1) << 16 | (desc.height - 1));
    remember(kFbc, 0, kEnable);
    remember(kPsr, 0, 3U << 30);
    remember(kPsrState, 0, 7U << 29);
    remember(0x203c, 0, 1);
    remember(0x68180, 0, kEnable);
    remember(0x68280, 0, kEnable);
    remember(0x70080, cursor);
    remember(0x70280, second);
    remember(0x70380, third);

    auto *entries = static_cast<uint64_t *>(malloc(uint64_t(pages) * sizeof(uint64_t)));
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
    io_                    = io;
    table_                 = table;
    entries_               = entries;
    first_                 = first;
    pages_                 = pages;
    target_                = {address, bytes, desc.width, desc.height, uint32_t(desc.stride_bytes), desc.format};
    const G2DStatus result = validate();
    if (result != G2D_OK) close_after_stop();
    return result;
}

G2DStatus SkylakeBootDisplay::validate() const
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

void SkylakeBootDisplay::close_after_stop()
{
    free(entries_);
    entries_ = nullptr;
    table_   = nullptr;
    target_  = {};
    first_ = pages_ = register_count_ = 0;
}
} // namespace gpu
