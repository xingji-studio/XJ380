#pragma once

#include "intel_compute.h"

namespace gpu {
// Gen9 GT2 (8086:1916) state builder. This is not an engine owner. The caller
// must own an idle RCS and pin the private GGTT state/surface allocations through
// completion. PPGTT and the Resource Streamer are disabled. MOCS table index 1
// must be configured UC in both GAM and L3; L3 must have a valid URB allocation.
// The 24-EU GT2 maximum is 168 hardware threads, including power-gated EUs.
//
// Each dispatch owns an immutable 4 KiB page. Validation is atomic, including
// command capacity: rejection changes neither the page, commands nor count.
G2DStatus intel_skylake_compute(const IntelComputeStorage &storage, const IntelPixelDispatch &dispatch,
                                uint32_t *commands, uint32_t capacity, uint32_t *count);

// Twelve DWords: a separate stalling write drain precedes the Gen9 six-DWord
// PIPE_CONTROL post-sync QWord write, as required in GPGPU mode. The owner still
// waits for context retirement before reusing context/ring/state memory.
G2DStatus intel_skylake_render_fence(uint64_t address, uint64_t value, uint32_t *commands, uint32_t capacity);
} // namespace gpu
