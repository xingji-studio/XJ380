#pragma once

#include <graphics/accel2d.h>

struct PaintBatch;

// Only copied commands and owned managed surfaces reach the worker, never a
// borrowed sheet/user view. A retained seed makes CPU pixels stale until an
// explicit CPU barrier; it must never be replayed from the old sheet buffer.
// False means the caller must perform this fill on CPU; older fills have then
// already been flushed so a fallback cannot reorder the drawing operations.
bool      paint_batch_fill(PaintBatch **batch, const G2DSurfaceView &target, const G2DRect &rect, G2DColor color);
// Snapshot the clipped source now. No decoder/user pixels are retained by the
// batch, including when the caller immediately changes or releases its view.
bool      paint_batch_image(PaintBatch **batch, const G2DSurfaceView &target, int32_t x, int32_t y,
                            const G2DSurfaceView &source, const G2DRect &rect, uint32_t type, uint32_t mode);
bool      paint_batch_seed(PaintBatch **batch, G2DSurface *surface, const G2DRect &client);
// On OK transfers an immutable, completed device surface to the caller, with
// no readback. UNSUPPORTED selects the ordinary CPU-checkpoint path. Failure
// does not discard commands: a valid CPU checkpoint can still be replayed.
// A non-null publication clips writes to that rectangle and requires a retained
// seed for unchanged pixels. Commands outside it are never made visible.
G2DStatus paint_batch_complete_device(PaintBatch *batch, const G2DSurfaceView &target, G2DSurface **surface,
                                      const G2DRect *publication = nullptr);
bool      paint_batch_flush(PaintBatch *batch, const G2DSurfaceView &target);
bool      paint_batch_failed(const PaintBatch *batch);
void      paint_batch_discard(PaintBatch *batch);
void      paint_batch_destroy(PaintBatch *batch);
