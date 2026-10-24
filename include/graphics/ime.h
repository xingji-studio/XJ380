#pragma once
#include <graphics/window/window.h>
#include <stdint.h>

struct ImeRawKey
{
    uint64_t type, value, sheet;
    uint32_t modifiers;
};
bool          keyboard_poll_gui_event(ImeRawKey *event);
void          graphics_ime_initialize();
void          graphics_ime_poll();
bool          graphics_ime_pointer(int x, int y, bool pressed);
bool          graphics_ime_hit(int x, int y);
void          graphics_ime_text(uint64_t type, uint64_t value, uint64_t callback, tcb_t task);
uint64_t      graphics_ime_set_context(uint64_t address);
extern SHEET *ime_ct_sheet_img;
