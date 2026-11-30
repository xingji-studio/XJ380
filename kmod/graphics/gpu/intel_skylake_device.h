#pragma once

#include "intel_device.h"
#include "intel_skylake_display.h"
#include "intel_skylake_render.h"
#include "intel_skylake_ring.h"

namespace gpu {
// Independent Gen9 owner for the Skylake-U HD 520 first target (PCI 8086:1916).
// BCS uses independent direct-ring scheduling. RCS uses an original Gen9 logical
// context/Execlists owner, admitted only after a disabled firmware engine and an
// acknowledged Render-only reset. The firmware display remains preserved.
class SkylakeGpu {
  public:
    G2DStatus   start(const GpuPciDevice &pci, const IntelRegisterIo *transport = nullptr);
    static bool supports(const GpuPciDevice &pci);
    static bool supports_surface(const G2DSurfaceDesc &desc);
    G2DStatus   create(const G2DSurfaceDesc &desc, IntelSurface **surface);
    G2DStatus   release(IntelSurface *surface);
    G2DStatus   upload(IntelSurface *surface, const G2DSurfaceView &source);
    G2DStatus   upload_region(IntelSurface *surface, const G2DSurfaceView &source, const G2DRect &rect);
    G2DStatus upload_regions(IntelSurface *surface, const G2DSurfaceView &source, const G2DRect *regions,
                            uint32_t count);
    G2DStatus   download(IntelSurface *surface, const G2DRect &rect, G2DSurfaceView &target);
    G2DStatus   configure_display(const G2DSurfaceDesc &desc, uint64_t aperture_physical);
    G2DStatus   present(IntelSurface *surface, const G2DRect *damage = nullptr, uint32_t count = 1);
    bool cursor_available() const { return display_.cursor_available(); }
    G2DStatus update_cursor(const uint32_t *rgba, uint32_t width, uint32_t height, int32_t x, int32_t y, bool visible)
    { return display_.update_cursor(rgba, width, height, x, y, visible); }
    G2DStatus stop_cursor() { return display_.stop_cursor(); }
    G2DStatus   submit(const uint32_t *words, uint32_t count, G2DDriverFence ticket);
    G2DStatus   enable_render();
    // Retire only our acknowledged RCS context. Keep the tested BCS ring,
    // forcewake references, GGTT arena and firmware display owner intact.
    G2DStatus   disable_render();
    G2DStatus   prepare_compute(uint32_t pages, IntelComputeStorage *storage);
    // The address and page count describe the state referenced by this batch.
    // A fence-only submission has no commands or compute state.
    G2DStatus   submit_render(const uint32_t *words, uint32_t count, G2DDriverFence ticket,
                             uint64_t compute_address, uint32_t compute_pages);
    bool        render_enabled() const
    {
        return render_enabled_;
    }
    G2DStatus poll(G2DDriverFence ticket);
    G2DStatus wait(G2DDriverFence ticket);
    G2DStatus stop();
    bool      healthy() const
    {
        return running_ && !fault_ && arena_.healthy() && ring_.healthy() && (!render_enabled_ || render_.healthy());
    }
    bool owns(const IntelSurface *surface) const;
    bool firmware_output_preserved() const
    {
        return firmware_output_preserved_;
    }
    // Address/layout restoration permits a complete CPU redraw after stop;
    // it does not assert that a lost GPU-only frame was copied back.
    bool firmware_output_restored() const
    {
        return firmware_output_restored_;
    }
    bool display_configured() const
    {
        return display_.configured();
    }

  private:
    GpuPciDevice        pci_{};
    IntelRegisterIo     io_{};
    volatile uint32_t  *mmio_{};
    IntelGgtt           arena_;
    SkylakeBltRing      ring_;
    SkylakeRenderQueue  render_;
    SkylakeBootDisplay  display_;
    volatile uint64_t  *firmware_table_{};
    uint32_t            firmware_table_bytes_{};
    IntelGttAllocation *commands_{}, *status_{};
    IntelGttAllocation *render_commands_{}, *render_context_{}, *render_status_{}, *compute_{};
    IntelSurface       *surfaces_{};
    G2DDriverFence      pending_{};
    uint16_t            pci_command_{};
    uint64_t            present_sequence_{};
    // Each private scanout can be two versions old. Retire only the damage
    // copied into a slot after that slot has successfully become visible.
    G2DScanoutDamage    scanout_damage_[2]{};
    bool                flushopt_{};
    bool                acquired_{}, power_{}, render_power_{}, running_{}, fault_{}, firmware_output_preserved_{},
        firmware_frame_saved_{}, firmware_output_restored_{};
    bool                render_enabled_{}, pending_render_{};
    uint32_t            read(uint32_t offset) const;
    void                write(uint32_t offset, uint32_t value) const;
    G2DStatus           wait_ack(uint32_t offset, uint32_t expected);
    bool                awake() const;
    G2DStatus           idle();
    G2DStatus           lose(G2DStatus status);
    static G2DStatus    invalidate(void *context);
};
} // namespace gpu
