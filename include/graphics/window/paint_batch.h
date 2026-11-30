#pragma once

#include <graphics/accel2d.h>

struct PaintBatch;

// Only copied commands and owned managed surfaces reach the worker, never a
// borrowed sheet/user view. A retained seed makes CPU pixels stale until an
// explicit CPU barrier; it must never be replayed from the old sheet buffer.
// Record a primitive's fills together. On failure no part of the new primitive
// is recorded. The caller must check the CPU barrier before drawing directly.
bool      paint_batch_fills(PaintBatch **batch, const G2DSurfaceView &target, const G2DRect *rects,
                            uint32_t count, G2DColor color);
inline bool paint_batch_fill(PaintBatch **batch, const G2DSurfaceView &target, const G2DRect &rect, G2DColor color)
{
    return paint_batch_fills(batch, target, &rect, 1, color);
}
// Snapshot the clipped source now. No decoder/user pixels are retained by the
// batch, including when the caller immediately changes or releases its view.
bool      paint_batch_image(PaintBatch **batch, const G2DSurfaceView &target, int32_t x, int32_t y,
                            const G2DSurfaceView &source, const G2DRect &rect, uint32_t type, uint32_t mode);
bool      paint_batch_seed(PaintBatch **batch, G2DSurface *surface, const G2DRect &client);
// After a resize, only the overlap is authoritative in the old image.
// The private CPU backing supplies the surrounding pixels of the new frame.
bool      paint_batch_seed_resized(PaintBatch **batch, G2DSurface *surface, const G2DRect &source,
                                   const G2DRect &destination);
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
