#pragma once

#include <syscall/pxapi.h>
#include <xpaint.h>

struct WindowPaintCall
{
    void *state;
    bool valid;

    WindowPaintCall(uint64_t syscall, uint64_t handle);
    ~WindowPaintCall();
};

bool window_paint_is_handle(uint64_t handle);
WINDOW_HANDLE *window_paint_resolve(uint64_t handle);
bool window_paint_refresh(WINDOW_HANDLE *handle, int x1, int y1, int x2, int y2);
int64_t window_paint_control(uint64_t operation, uint64_t handle, uint64_t first, uint64_t second);
void window_paint_forget_window(WINDOWLS *window);
void window_paint_process_exit(pcb_t process);
void window_paint_note_control_change(SHEET *sheet);
bool window_paint_manages_controls(SHEET *sheet);
bool window_paint_render_control(SHEET *sheet, int x, int y, int width, int height,
                                 void (*render)(SHEET *, void *), void *context);
