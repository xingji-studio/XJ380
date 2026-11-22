#pragma once

#include <efi/fbc.h>
#include <graphics/frame_timing.h>
#include <stdint.h>

// Boot-lifetime CPU mirror-copy work, separate from G2DDeviceStats uploads and
// downloads. Fields are sampled independently; this is an approximate snapshot.
struct GraphicsGpuPresentStats
{
    uint64_t full_copies, partial_copies, copied_bytes, copy_time_ns;
    uint64_t queued_presents, copy_failures, map_failures, present_failures, damage_fallbacks;
};

// Only the permanent product graphics worker owns the managed compositor and
// display service. App-triggered forced refreshes keep the synchronous path.
bool graphics_gpu_is_worker();
// Small VMware damage avoids the upload/render/readback cost of GPU composition;
// native presentation and managed composition of larger regions remain available.
bool graphics_gpu_prefer_cpu_compose(uint64_t pixels);
// Native Gen9 preserves BCS groups around exact alpha work in the compositor.
bool graphics_gpu_prefer_copy_groups();
void graphics_gpu_initialize(const FrameBufferConfig &framebuffer);
void graphics_gpu_service();
// Worker-only independent pointer update, also while an ordinary GPU frame is pending.
void graphics_gpu_cursor_update();
void graphics_gpu_frame_started(uint64_t now);
// Worker-only metadata handoff after all frame regions have been published.
// The display service logs completion after the corresponding present retires.
void graphics_gpu_frame_ready(const gpu::FrameTime &frame);
bool graphics_gpu_present_stats(GraphicsGpuPresentStats *stats);
