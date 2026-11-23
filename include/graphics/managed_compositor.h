#pragma once

#include <graphics/accel2d_queue.h>
#include <graphics/perf.h>

namespace gpu {
struct ManagedCompositorStats
{
    uint64_t frames, batches, gpu_commands, cpu_commands, uploads, unchanged_sources;
    uint64_t copy_groups, blend_groups, split_rectangles, split_copy_pixels, split_blend_pixels;
    uint64_t transparent_rectangles, transparent_pixels;
};

// Product compositor state owned by the permanent graphics worker. The caller
// serializes complete begin/draw/finish scopes, outside all sheet spin locks.
// Inputs are immutable private snapshots during a frame. Views are copied into
// managed storage synchronously; no borrowed pixel address reaches the queue.
class ManagedCompositor {
  public:
    G2DStatus begin(uint32_t width, uint32_t height, bool native_copy_groups = false);
    // A resumable scope never waits for a fence. PENDING means the attempted
    // fill/composite was not recorded, or finish has not published the canvas;
    // retry that same operation after returning to the input/service loop.
    G2DStatus begin_async(uint32_t width, uint32_t height, bool native_copy_groups = false);
    G2DStatus fill(const G2DRect &rect, G2DColor color);
    G2DStatus composite(int32_t x, int32_t y, const G2DSurfaceView &source, const G2DRect &rect, uint32_t mode);
    // Copies only damage back to the legacy CPU canvas for screenshots/fbdev.
    // The managed output and unchanged source versions remain reusable on GPU.
    G2DStatus finish(G2DSurfaceView &canvas, const G2DRect &damage);
    // Drops only unpublished commands and frame-local lookup keys. Accepted
    // work and its Surface references stay owned by the queue/completion fence.
    void      discard();
    G2DStatus close();
    ManagedCompositorStats stats() const
    {
        return stats_;
    }

  private:
    struct Source
    {
        G2DSurface    *surface;
        const void    *frame_key;
        const void    *previous_key; // Lookup preference only; bytes are compared every new frame.
        G2DSurfaceDesc desc;
        uint64_t       bytes;
        uint32_t       view_width, view_height;
        bool           opaque, transparent;
    };
    static constexpr uint32_t kSources     = 32;
    static constexpr uint64_t kSourceBytes = 64ULL * 1024 * 1024;
    G2DSurface               *output_{};
    Source                    sources_[kSources]{};
    G2DCommand                commands_[G2D_MAX_COMMANDS]{};
    G2DFence                 *pending_{};
    GraphicsPerfStamp         pending_performance_{};
    uint64_t                  source_bytes_{};
    uint32_t                  width_{}, height_{}, count_{};
    bool                      active_{}, asynchronous_{}, draining_{}, native_copy_groups_{};
    ManagedCompositorStats    stats_{};
    G2DStatus                 flush();
    G2DStatus                 retire_completion(bool wait);
    G2DStatus                 source(const G2DSurfaceView &view, Source **result);
    G2DStatus                 append(const G2DCommand &command);
    // Either record the whole expansion, or return PENDING before recording
    // any of it. Retrying one composite must never apply alpha twice.
    G2DStatus                 append_group(const G2DCommand *commands, uint32_t count);
    void                      clear_sources();
};
} // namespace gpu
