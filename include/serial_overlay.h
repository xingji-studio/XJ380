#pragma once

#include <efi/fbc.h>

struct SerialOverlayRect
{
    int x1;
    int y1;
    int x2;
    int y2;
};

/* Product-owned development serial output overlay. Redraw calls only mark
 * damage; show_now is the IRQ-enabled graphics-worker service point. */
extern "C" void serial_overlay_init(const FrameBufferConfig &fbc);
extern "C" void serial_overlay_redraw();
extern "C" void serial_overlay_redraw_part(int x1, int y1, int x2, int y2);
extern "C" void serial_overlay_show_now();
// Permanent graphics worker only, between renders. Immutable target and pixel
// storage must remain alive until shutdown. Does not allocate, render or wait.
extern "C" bool serial_overlay_set_target(const FrameBufferConfig *target);
extern "C" uint64_t serial_overlay_present_generation();

/* IRQ-safe request; false means the development overlay is not enabled. */
extern "C" bool serial_overlay_request_toggle();
/* Graphics worker only, before show_now. Returns true with the rectangle to
 * restore when hiding; logging continues regardless of visibility. */
extern "C" bool serial_overlay_service_visibility(SerialOverlayRect *restore);
