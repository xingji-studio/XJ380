#pragma once

#include "intel_skylake_device.h"
#include <graphics/accel2d_display.h>

namespace gpu {
// Initial Gen9 adapter: exact fill and same-format RGBA copies, including
// overlapping copies through private scratch. Alpha modes/format conversion
// remain CPU operations until a separately validated EU program is available.
class SkylakeBackend {
  public:
    G2DStatus initialize(const GpuPciDevice &pci, const IntelRegisterIo *transport = nullptr);
    G2DStatus install();
    G2DStatus configure_display(const G2DSurfaceDesc &desc, uint64_t aperture_physical);
    G2DStatus install_display();
    bool      firmware_output_preserved() const
    {
        return device_.firmware_output_preserved();
    }
    G2DStatus stop();

  private:
    SkylakeGpu       device_;
    IntelSurface    *scratch_[2]{};
    G2DDriverFence   pending_{};
    bool             checked_{};
    G2DStatus        self_test();
    G2DStatus        scratch(uint32_t format, uint32_t width, uint32_t height);
    G2DStatus        encode(const G2DDriverOperation *, uint32_t, G2DDriverFence);
    static G2DStatus query(void *, const G2DCommand *);
    static G2DStatus create(void *, const G2DSurfaceDesc *, void **);
    static void      release(void *, void *);
    static G2DStatus upload(void *, void *, const G2DSurfaceView *);
    static G2DStatus download(void *, void *, const G2DRect *, G2DSurfaceView *);
    static G2DStatus submit(void *, const G2DDriverOperation *, G2DDriverFence);
    static G2DStatus batch(void *, const G2DDriverOperation *, uint32_t, G2DDriverFence);
    static G2DStatus poll(void *, G2DDriverFence);
    static G2DStatus quiesce(void *);
    static G2DStatus present(void *, void *, const G2DSurfaceDesc *);
};
} // namespace gpu
