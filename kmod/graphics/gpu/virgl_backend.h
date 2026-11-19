#pragma once

#include "virgl_pixel.h"
#include "virtio_gpu.h"
#include <graphics/accel2d_display.h>
#include <graphics/accel2d_driver3.h>

namespace gpu {
// Product G2D adapter. Unsupported pixel modes stay on the CPU until an exact shader is installed.
class VirglBackend {
  public:
    G2DStatus initialize(const GpuPciDevice &pci);
    G2DStatus install();
    G2DStatus install_display();
    // Configure once during display takeover, before registration. No live modesetting yet.
    G2DStatus configure_display(uint32_t width, uint32_t height);
    uint32_t  display_width() const
    {
        return display_width_;
    }
    uint32_t display_height() const
    {
        return display_height_;
    }
    G2DStatus stop();
    bool      healthy() const
    {
        return device_.healthy();
    }

  private:
    VirtioGpu          device_;
    VirglPixelPipeline pixels_;
    VirglPixelPipeline display_pixels_;
    bool               checked_{};
    VirtioResource    *palette_{};
    VirtioResource    *scratch_[2][2]{};
    VirtioResource    *scanout_[2]{};
    uint32_t           scanout_slot_{};
    uint32_t           display_width_{}, display_height_{};
    bool               display_installed_{};
    bool               display_checked_{};
    bool               format_supported(uint32_t format) const;
    G2DStatus          encode(const G2DDriverOperation *operations, uint32_t count, G2DDriverFence ticket);
    G2DStatus          scratch(uint32_t format, uint32_t width, uint32_t height, uint32_t slot = 0);
    void               retire(VirtioResource *resource);
    G2DStatus          self_test();
    G2DStatus          validate_display_copy(VirtioResource &source, VirtioResource &back);
    static G2DStatus   query(void *, const G2DCommand *);
    static G2DStatus   create(void *, const G2DSurfaceDesc *, void **);
    static void        release(void *, void *);
    static G2DStatus   upload(void *, void *, const G2DSurfaceView *);
    static G2DStatus   download(void *, void *, const G2DRect *, G2DSurfaceView *);
    static G2DStatus   submit(void *, const G2DDriverOperation *, G2DDriverFence);
    static G2DStatus   batch(void *, const G2DDriverOperation *, uint32_t, G2DDriverFence);
    static G2DStatus   poll(void *, G2DDriverFence);
    static G2DStatus   quiesce(void *);
    static G2DStatus   present(void *, void *, const G2DSurfaceDesc *);
};
} // namespace gpu
