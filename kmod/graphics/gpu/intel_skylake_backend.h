#pragma once

#include "intel_skylake_device.h"
#include <graphics/accel2d_display.h>
#include <graphics/frame_timing.h>

namespace gpu {
// Gen9 adapter: pure fill/direct-copy batches use BCS. Alpha, special copy and
// format conversion batches use the logical RCS context, with GPU snapshots of
// aliased sources. Render capabilities are published only after device readback
// matches the production CPU backend for all exact pixel modes.
class SkylakeBackend {
  public:
    G2DStatus initialize(const GpuPciDevice &pci, const IntelRegisterIo *transport = nullptr);
    G2DStatus install();
    G2DStatus configure_display(const G2DSurfaceDesc &desc, uint64_t aperture_physical);
    G2DStatus install_display();
    bool cursor_available() const { return device_.cursor_available(); }
    G2DStatus update_cursor(const uint32_t *rgba, uint32_t width, uint32_t height, int32_t x, int32_t y, bool visible)
    { return device_.update_cursor(rgba, width, height, x, y, visible); }
    G2DStatus stop_cursor() { return device_.stop_cursor(); }
    bool      firmware_output_preserved() const
    {
        return device_.firmware_output_preserved();
    }
    G2DStatus stop();
    bool take_trace(IntelBatchTime &sample) { return trace_records_.pop(sample); }
    uint64_t dropped_traces() { return trace_records_.take_dropped(); }

  private:
    SkylakeGpu       device_;
    IntelSurface    *scratch_[2]{};
    IntelSurface    *render_test_[2]{};
    G2DDriverFence   pending_{};
    bool             checked_{};
    bool             render_checked_{};
    bool             trace_pending_{};
    uint64_t         trace_count_{}, trace_began_{}, trace_accepted_{}, trace_first_poll_{};
    uint32_t         trace_operations_{}, trace_words_{}, trace_polls_{};
    IntelBatchTimes  trace_records_{};
    G2DStatus        self_test(uint64_t generation = ~uint64_t(75));
    G2DStatus        disable_render();
    G2DStatus        render_probe(bool &pixel_mismatch, uint64_t generation);
    G2DStatus        render_self_test(bool &pixel_mismatch, uint64_t generation = ~uint64_t(81));
    G2DStatus        scratch(uint32_t format, uint32_t width, uint32_t height);
    G2DStatus        encode(const G2DDriverOperation *, uint32_t, G2DDriverFence);
    G2DStatus        encode_blt(const G2DDriverOperation *, uint32_t, G2DDriverFence);
    G2DStatus        encode_compute(const G2DDriverOperation *, uint32_t, G2DDriverFence);
    static G2DStatus query(void *, const G2DCommand *);
    static G2DStatus create(void *, const G2DSurfaceDesc *, void **);
    static void      release(void *, void *);
    static G2DStatus upload(void *, void *, const G2DSurfaceView *);
    static G2DStatus upload_region(void *, void *, const G2DSurfaceView *, const G2DRect *);
    static G2DStatus download(void *, void *, const G2DRect *, G2DSurfaceView *);
    static G2DStatus submit(void *, const G2DDriverOperation *, G2DDriverFence);
    static G2DStatus batch(void *, const G2DDriverOperation *, uint32_t, G2DDriverFence);
    static G2DStatus poll(void *, G2DDriverFence);
    static G2DStatus quiesce(void *);
    static G2DStatus present(void *, void *, const G2DSurfaceDesc *);
    static G2DStatus present_damage(void *, void *, const G2DSurfaceDesc *, const G2DRect *);
};
} // namespace gpu
