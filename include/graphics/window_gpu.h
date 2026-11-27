// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <graphics/accel2d.h>

struct SHEET;
struct WINDOWLS;
struct GfxRetainedImage;

struct WindowGpuLayer
{
    GfxRetainedImage *image;
    G2DRect           source;
    int32_t           x, y;                   // Destination relative to the sheet, including server borders.
    bool              preserve_alpha = false; // Native paint replaces CPU pixels and keeps legacy sheet blending.
};

// Metadata-only operations under the existing sheet manager lock. Snapshot
// returns an independent image reference. Detach transfers the registry's
// reference; the caller releases it after unlocking, in ordinary task context.
bool                  window_gpu_snapshot_locked(const SHEET *sheet, WindowGpuLayer *layer);
const WindowGpuLayer *window_gpu_layer_locked(const SHEET *sheet);
GfxRetainedImage     *window_gpu_detach_locked(const SHEET *sheet);
void                  window_gpu_release_layer(WindowGpuLayer *layer);
// Publish a completed native paint image. Retains the new immutable image and
// transfers the old reference through retired, for release after unlocking.
// On failure neither the registry nor the sheet generation changes.
bool window_gpu_publish_paint_locked(SHEET *sheet, const WindowGpuLayer &layer, GfxRetainedImage **retired);

// Rebind an existing, current image to a replacement sheet buffer. Called in
// the resize commit under the sheet lock after advancing buffer_generation;
// stale layers are never revived. No allocation, image access or ref release.
void window_gpu_resize_locked(const SHEET *sheet, uint64_t old_generation, uint32_t width, uint32_t height, int32_t x,
                              int32_t y);

// Explicit, lazy recovery for CPU drawing/readback. Pins the window
// lifetime, performs GPU work without spin locks, then publishes CPU pixels.
int     window_gpu_materialize(WINDOWLS *window);
int     window_gpu_materialize_sheet(SHEET *sheet);
