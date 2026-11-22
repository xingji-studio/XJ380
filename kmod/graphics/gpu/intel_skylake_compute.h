#pragma once

#include "intel_compute.h"

namespace gpu {
// Gen9 GT2 (8086:1916) state builder. This is not an engine owner. The caller
// must own an idle RCS and pin the private GGTT state/surface allocations through
// completion. PPGTT and the Resource Streamer are disabled. MOCS table index 1
// is UC for state/instructions; index 2 qualifies pixel-data cacheability in
// GAM and L3. L3 must have a valid URB allocation. Pipeline flushes must include coherent lines.
// The 24-EU GT2 maximum is 168 hardware threads, including power-gated EUs.
//
// Each dispatch owns an immutable 4 KiB page. Up to sixteen consecutive pages
// share one SBA/VFE setup; the 16-bit binding-table pointer bounds each group
// to 64 KiB. Page zero establishes the group, and later pages must immediately
// follow it in the same ordered RCS submission with the same pinned storage.
// Validation is atomic: rejection changes neither the page, commands nor count.
G2DStatus intel_skylake_compute(const IntelComputeStorage &storage, const IntelPixelDispatch &dispatch,
                                uint32_t *commands, uint32_t capacity, uint32_t *count, uint32_t page_index = 0);

// Twelve DWords: a separate stalling write drain precedes the Gen9 six-DWord
// PIPE_CONTROL post-sync QWord write, as required in GPGPU mode. The owner still
// waits for context retirement before reusing context/ring/state memory.
G2DStatus intel_skylake_render_fence(uint64_t address, uint64_t value, uint32_t *commands, uint32_t capacity);
} // namespace gpu
