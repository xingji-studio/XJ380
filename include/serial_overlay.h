#pragma once

#include <efi/fbc.h>

/* Product-owned development serial output overlay. Redraw calls only mark
 * damage; show_now is the IRQ-enabled graphics-worker service point. */
extern "C" void serial_overlay_init(const FrameBufferConfig &fbc);
extern "C" void serial_overlay_redraw();
extern "C" void serial_overlay_redraw_part(int x1, int y1, int x2, int y2);
extern "C" void serial_overlay_show_now();
