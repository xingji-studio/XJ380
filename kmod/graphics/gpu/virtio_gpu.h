#pragma once

#include "virtio_transport.h"
#include <graphics/accel2d_driver.h>

namespace gpu {
struct DisplayPatch;

struct VirtioScanoutTiming
{
    uint64_t set_ns, flush_ns;
};

struct VirtioDrawTiming
{
    uint64_t fence, sleep_ns;
    uint32_t sleeps;
};

struct VirtioResource
{
    G2DSurfaceDesc  desc;
    GpuDmaBuffer    backing;
    uint32_t        id;
    uint32_t        render_view[2], sampler_view[2], context_mask;
    bool            three_dimensional, top_origin, exposed;
    VirtioResource *next;
};

class VirtioGpu {
  public:
    G2DStatus start(const GpuPciDevice &pci, bool enable_3d = true);
    // Same PCI binding, after acknowledged reset and release of all old handles.
    G2DStatus restart(bool enable_3d = true);
    // Result of the initial display query after negotiating VirGL. Retained
    // across stop so the display worker can decide after reset acknowledgement.
    bool startup_display_query_timed_out() const
    {
        return startup_display_query_timed_out_;
    }
    G2DStatus open_context(uint32_t id);
    G2DStatus select_context(uint32_t id);
    G2DStatus attach_context(VirtioResource *resource);
    uint32_t  current_context() const
    {
        return context_;
    }
    G2DStatus create(const G2DSurfaceDesc &desc, bool three_dimensional, uint32_t bind, VirtioResource **resource);
    void      release(VirtioResource *resource);
    G2DStatus upload(VirtioResource *resource, const G2DSurfaceView &host, const DisplayPatch *patch = nullptr);
    G2DStatus upload_region(VirtioResource *resource, const G2DSurfaceView &host, const G2DRect &rect);
    G2DStatus upload_regions(VirtioResource *resource, const G2DSurfaceView &host, const G2DRect *regions,
                            uint32_t count);
    G2DStatus download(VirtioResource *resource, const G2DRect &rect, G2DSurfaceView &host);
    G2DStatus present(VirtioResource *resource, uint32_t scanout = 0, VirtioScanoutTiming *timing = nullptr);
    G2DStatus submit_3d(const uint32_t *words, uint32_t count, G2DDriverFence ticket);
    G2DStatus execute_3d(const uint32_t *words, uint32_t count, uint64_t timeout_ns = G2D_DEVICE_TIMEOUT_NS,
                         VirtioDrawTiming *timing = nullptr);
    G2DStatus poll(G2DDriverFence ticket);
    G2DStatus stop();
    bool      has_3d() const
    {
        return context_ != 0 && healthy_;
    }
    bool healthy() const
    {
        return healthy_;
    }
    uint32_t width() const
    {
        return width_;
    }
    uint32_t height() const
    {
        return height_;
    }
    uint32_t capset_bytes() const
    {
        return capset_bytes_;
    }
    const uint8_t *capset() const
    {
        return static_cast<const uint8_t *>(capset_);
    }

  private:
    VirtioTransport transport_;
    VirtioResource *resources_{};
    void           *capset_{};
    uint32_t        capset_bytes_{}, next_resource_{}, context_{}, contexts_{}, width_{1024}, height_{768}, scanouts_{};
    uint64_t        next_fence_{}, pending_token_{}, pending_fence_{};
    G2DDriverFence  pending_ticket_{};
    bool            healthy_{}, stopped_{true}, startup_display_query_timed_out_{};
    G2DStatus       rpc(void *request, uint32_t bytes, uint32_t expected, void *response, uint32_t capacity);
    G2DStatus       command(void *request, uint32_t bytes);
    G2DStatus       finish_start();
    G2DStatus       upload_pixels(VirtioResource *resource, const G2DSurfaceView &host, const G2DRect &rect,
                                  const DisplayPatch *patch);
    G2DStatus       transfer(VirtioResource *resource, const G2DRect &rect, bool to_host);
};
} // namespace gpu
