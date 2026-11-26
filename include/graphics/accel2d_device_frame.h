// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <graphics/accel2d_queue.h>

#ifdef __cplusplus
extern "C" {
#endif

// Opt-in device-authoritative frame. Uses the existing FIFO, reservations and
// driver owner; it never downloads written surfaces or replays them on CPU.
// All operations must be supported by the current native-batch driver. The
// submission is bound to that device generation, including time spent queued.
// Cancellation is effective only before execution. After device acceptance,
// destination CPU maps return BUSY until an explicit g2d_readback_image().
// Loss/timeout is reported only after successful quiesce; failed quiesce keeps
// the fence and resources pinned. Lost GPU-only pixels cannot be CPU-replayed.
// Callers must not publish a frame until its completion fence reports OK.
G2DStatus g2d_submit_device_frame(const G2DCommand *commands, uint32_t count, G2DFence *const *dependencies,
                                  uint32_t dependency_count, G2DFence **completion);

#ifdef __cplusplus
}
#endif
