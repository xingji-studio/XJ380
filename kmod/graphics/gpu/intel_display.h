#pragma once

#include "intel_ring.h"

namespace gpu {
// Haswell firmware-mode handoff, initially primary A only. This consumes the
// boot owner's permanent linear aperture surface without reprogramming planes,
// clocks or links. The owner must redirect every CPU producer before BLT writes.
// No PRI_SURF read is allowed: HSW documents a flip-reverting read side effect.
class HaswellBootDisplay {
  public:
    G2DStatus configure(const GpuPciDevice &pci, const IntelRegisterIo &io, volatile uint32_t *table,
                        uint32_t table_bytes, uint32_t private_first, uint32_t private_pages,
                        const G2DSurfaceDesc &desc, uint64_t aperture_physical);
    G2DStatus validate() const;
    // Only after BLT DMA stopped. Firmware mappings/storage are never freed or changed.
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
    volatile uint32_t *table_{};
    uint32_t          *entries_{};
    uint32_t           first_{}, pages_{}, register_count_{};
    Register           registers_[24]{};
    void               remember(uint32_t offset, uint32_t value, uint32_t mask = ~uint32_t(0));
};
} // namespace gpu
