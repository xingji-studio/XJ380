#pragma once

#include "virtio_gpu.h"

namespace gpu {
// Fixed product pixel program. All byte arithmetic, divisions and endpoint choices execute on the GPU.
class VirglPixelPipeline {
  public:
    G2DStatus initialize(VirtioGpu &device);
    G2DStatus create_views(VirtioGpu &device, VirtioResource &resource);
    G2DStatus release_views(VirtioGpu &device, VirtioResource &resource);
    static constexpr uint32_t kUnbindWords = 8;
    // Caller reserves kUnbindWords to release framebuffer and sampler bindings.
    static uint32_t *append_unbind(uint32_t *words);
    bool      ready() const
    {
        return ready_;
    }
    // Caller reserves 128 dwords. Coordinates are clipped; background is a GPU snapshot.
    uint32_t *draw(uint32_t *words, const G2DDriverOperation &op, VirtioResource &dst, VirtioResource &src,
                   VirtioResource &background, uint32_t sx, uint32_t sy, uint32_t dx, uint32_t dy, uint32_t width,
                   uint32_t height, bool opaque_output = false) const;
    void      reset()
    {
        ready_ = false;
    }

  private:
    uint32_t next_object_{16};
    uint32_t context_index_{};
    bool     ready_{};
};
} // namespace gpu
