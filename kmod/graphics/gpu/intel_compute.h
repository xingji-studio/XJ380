#pragma once

#include "intel_command.h"

namespace gpu {
struct IntelComputeStorage
{
    uint64_t address, bytes; // Owner-pinned private GGTT storage; not a CPU Surface.
    void    *data;
};

struct IntelPixelDispatch
{
    uint32_t           type, mode;
    IntelLinearSurface dst, src;
    G2DRect            rect;
    uint32_t           dst_x, dst_y, alpha_threshold;
};

// Original Gen7.5 GPGPU state builder, not an engine owner. The caller must
// exclusively own an idle RCS, hold acknowledged forcewake, reserve the entire
// GGTT state page and both surfaces through completion, and perform CPU/GPU
// cache transitions. Source and destination allocations must be independent;
// the adapter snapshots aliased source pixels before dispatch.
//
// One private 4 KiB page contains the interface descriptor, CURBE, binding table,
// RAW buffer states, and the exact integer EU program. All rejection is atomic:
// neither state nor caller command words are modified. Successful encoding is
// still unpublished; it does not advertise hardware support or start rendering.
G2DStatus intel_haswell_compute(const IntelComputeStorage &storage, const IntelPixelDispatch &dispatch,
                                uint32_t *commands, uint32_t capacity, uint32_t *count);

// Original Gen7.5 ordered render completion packet. The owner appends this only
// after complete immutable rendering bytes and CPU cache clean are ready.
G2DStatus intel_haswell_render_fence(uint64_t address, uint64_t value, uint32_t *commands, uint32_t capacity);
} // namespace gpu
