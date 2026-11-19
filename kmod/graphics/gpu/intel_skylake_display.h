#pragma once

#include "intel_ring.h"

namespace gpu {
// Gen9 firmware-mode primary-plane handoff. It validates the active linear
// scanout and its 64-bit GGTT PTEs, then lets BCS copy into that existing image.
// It never modesets, changes a plane register, or reclaims firmware mappings.
class SkylakeBootDisplay {
  public:
    G2DStatus configure(const GpuPciDevice &pci, const IntelRegisterIo &io, volatile uint64_t *table,
                        uint32_t table_bytes, uint32_t private_first, uint32_t private_pages,
                        const G2DSurfaceDesc &desc, uint64_t aperture_physical);
    G2DStatus validate() const;
    void      close_after_stop();
    bool      configured() const
    {
        return entries_ != nullptr;
    }
    const IntelLinearSurface &target() const
    {
        return target_;
    }

  private:
    struct Register
    {
        uint32_t offset, value, mask;
    };
    IntelRegisterIo    io_{};
    IntelLinearSurface target_{};
    volatile uint64_t *table_{};
    uint64_t          *entries_{};
    uint32_t           first_{}, pages_{}, register_count_{};
    Register           registers_[40]{};
    void               remember(uint32_t offset, uint32_t value, uint32_t mask = ~uint32_t(0));
};
} // namespace gpu
