#pragma once

#include <efi/fbc.h>

/* Product-owned development serial output overlay. */
extern "C" void serial_overlay_init(const FrameBufferConfig &fbc);
extern "C" void serial_overlay_redraw();
extern "C" void serial_overlay_redraw_part(int x1, int y1, int x2, int y2);
extern "C" void serial_overlay_show_now();
extern "C" void serial_overlay_apply_config(uint64_t flags);
extern "C" uint64_t serial_overlay_get_config();

typedef void (*SerialOverlayClearHook)(int x1, int y1, int x2, int y2);
extern "C" void serial_overlay_register_clear_hook(SerialOverlayClearHook hook);


