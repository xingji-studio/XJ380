#include <global_color.h>
#include <graphics/components/text_input_box.h>
#include <graphics/ime.h>
#include <input_method.h>
#include <proto.hpp>
#include <ps2/keyboard.h>
#include <ps2/mouse.h>
#include <syscall/pxapi.h>
#include <syscall/xapi_user.h>
#include <ttf.h>

extern mouse_dec ms_dec;
static XImeUi    displayed_ui;
static uint64_t  displayed_revision;
static bool      candidate_pressed;
static int       panel_x, panel_y, panel_width, panel_height;
static const int ROW_HEIGHT = 25;

static WINDOWLS *current_window()
{
    return sht_found_win(xwmii, sht_img, ms_dec.sht_now);
}

static void synchronize_focus()
{
    ImeFocus  value  = {};
    WINDOWLS *window = current_window();
    if (window && window->w_task && window->w_task->parent_group)
    {
        value.pid      = window->w_task->parent_group->pid;
        value.tid      = window->w_task->tid;
        value.window   = window->ime_user_handle;
        value.callback = (uint64_t)window->WinMPf;
        value.control  = window->ime_control;
        value.flags    = window->ime_context_flags;
        int      x = window->ime_caret_x + 12, y = window->ime_caret_y + 27;
        uint64_t control = text_input_box_ime_context(window->w_sheet, &x, &y);
        if (control)
        {
            value.control = control;
            value.flags   = XIME_CONTEXT_ENABLED | (window->ime_context_flags & XIME_CONTEXT_PASSWORD);
        }
        if (!user_session_is_ready() || window->type == XWIN_LOGIN) value.flags = 0;
        value.x = window->w_sheet->bx + x;
        value.y = window->w_sheet->by + y;
    }
    ime_set_focus(&value);
}

void graphics_ime_text(uint64_t type, uint64_t value, uint64_t callback, tcb_t task)
{
    if (type != MSG_CHAR && type != MSG_KEYDOWN) return;
    WINDOWLS *window = current_window();
    if (window && window->w_task == task && (uint64_t)window->WinMPf == callback)
        process_text_input_box_key_event(window->w_sheet, type, value);
}

uint64_t graphics_ime_set_context(uint64_t address)
{
    XImeContext context = {};
    if (!copy_from_user_pagedir(xapi_current_pagedir(), &context, (void *)address, sizeof(context)))
        return (uint64_t)-EFAULT;
    if (context.size != sizeof(context) || context.version != XIME_ABI_VERSION || context.reserved ||
        (context.flags & ~(XIME_CONTEXT_ENABLED | XIME_CONTEXT_PASSWORD)))
        return (uint64_t)-EINVAL;
    tcb_t caller = get_current_task();
    if (!caller || !caller->parent_group) return (uint64_t)-ESRCH;
    window_lifetime_lock();
    int result = -ENOENT;
    for (WINDOWLS *window = xwmii->start; window; window = window->next)
    {
        if (window->ime_user_handle != context.window) continue;
        result = -EPERM;
        if (window->w_task && window->w_task->parent_group == caller->parent_group)
        {
            window->ime_context_flags = context.flags;
            window->ime_control       = context.control;
            window->ime_caret_x       = context.caret_x < 0 ? 0 : context.caret_x > 16384 ? 16384 : context.caret_x;
            window->ime_caret_y       = context.caret_y < 0 ? 0 : context.caret_y > 16384 ? 16384 : context.caret_y;
            synchronize_focus();
            result = 0;
        }
        break;
    }
    window_lifetime_unlock();
    return (uint64_t)result;
}

void graphics_ime_initialize()
{
    panel_width  = sht_img->scrx < 440 ? (int)sht_img->scrx : 440;
    panel_height = 34 + XIME_MAX_CANDIDATES * ROW_HEIGHT;
    create_sheet(sht_img, 0, 0, panel_width, panel_height, FixedSheetType, 32765, &ime_ct_sheet_img);
    if (ime_ct_sheet_img) memset(ime_ct_sheet_img->buffer, 0, panel_width * panel_height * sizeof(SHEET_BUFFER));
    ime_set_text_sink(graphics_ime_text);
}

static void render_panel()
{
    XImeUi next = {};
    int    x = 0, y = 0;
    if (!ime_ct_sheet_img || !ime_snapshot_ui(&next, &x, &y, &displayed_revision)) return;
    int old_x = panel_x, old_y = panel_y;
    displayed_ui = next;
    memset(ime_ct_sheet_img->buffer, 0, panel_width * panel_height * sizeof(SHEET_BUFFER));
    int height = 34 + (int)next.count * ROW_HEIGHT;
    if (x + panel_width > (int)sht_img->scrx) x = (int)sht_img->scrx - panel_width;
    if (y + height > (int)sht_img->scry) y -= height + 30;
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    panel_x = x;
    panel_y = y;
    setBX(sht_img, ime_ct_sheet_img, x);
    setBY(sht_img, ime_ct_sheet_img, y);
    if (next.visible)
    {
        draw_rect(sht_img, ime_ct_sheet_img, 0, 0, panel_width - 1, height - 1, WHITE);
        draw_line(sht_img, ime_ct_sheet_img, 0, 0, panel_width - 1, 0, WIN_BLUE);
        uint32_t width = 0;
        print_box_ttfl_deferred(sht_img, ime_ct_sheet_img, next.preedit, BLACK, 10, 5, 10, &width);
        for (uint32_t i = 0; i < next.count; ++i)
        {
            int top = 32 + (int)i * ROW_HEIGHT;
            if (i == next.selected) draw_rect(sht_img, ime_ct_sheet_img, 2, top, panel_width - 3, top + 23, GRAY);
            char text[XIME_CANDIDATE_BYTES + 8];
            sprintf(text, "%u. %s", i + 1, next.candidates[i]);
            print_box_ttfl_deferred(sht_img, ime_ct_sheet_img, text, BLACK, 10, top + 2, 10, &width);
        }
    }
    refresh_part_sheet(sht_img, old_x, old_y, old_x + panel_width, old_y + panel_height);
    refresh_part_sheet(sht_img, x, y, x + panel_width, y + panel_height);
}

bool graphics_ime_hit(int x, int y)
{
    return displayed_ui.visible && x >= panel_x && x < panel_x + panel_width && y >= panel_y &&
           y < panel_y + 34 + (int)displayed_ui.count * ROW_HEIGHT;
}

bool graphics_ime_pointer(int x, int y, bool pressed)
{
    if (pressed)
    {
        candidate_pressed = graphics_ime_hit(x, y);
        return candidate_pressed;
    }
    if (!candidate_pressed) return false;
    candidate_pressed = false;
    if (graphics_ime_hit(x, y) && y >= panel_y + 32) ime_candidate_click((uint32_t)(y - panel_y - 32) / ROW_HEIGHT);
    return true;
}

static void deliver_ready()
{
    ImeDelivery delivery;
    while (ime_take_delivery(&delivery))
    {
        WINDOWLS *window = current_window();
        if (!window || !window->w_task || !window->w_task->parent_group) break;
        if (window->ime_user_handle != delivery.target.window ||
            window->w_task->parent_group->pid != delivery.target.pid || window->w_task->tid != delivery.target.tid ||
            (uint64_t)window->WinMPf != delivery.target.callback)
        {
            synchronize_focus();
            continue;
        }
        // This worker holds the existing window lifetime gate through focus
        // validation and message publication; a close cannot free its target.
        do_message_unfiltered(delivery.message, 0, delivery.value, window->WinMPf, window->w_task);
    }
}

void graphics_ime_poll()
{
    if (!sht_img || !xwmii) return;
    ime_service();
    window_lifetime_lock();
    synchronize_focus();
    deliver_ready();
    for (unsigned i = 0; i < 32; ++i)
    {
        ImeRawKey event;
        if (!keyboard_poll_gui_event(&event)) break;
        WINDOWLS *window = current_window();
        // Discard keys captured for a different focus, including a closed window.
        if (!window || !window->w_task || event.sheet != (uint64_t)window->w_sheet) continue;
        ime_set_modifiers(event.modifiers);
        do_message(event.type, 0, event.value, window->WinMPf, window->w_task);
        deliver_ready();
        if (event.type == MSG_KEYDOWN)
        {
            uint64_t value = event.value;
            uint64_t type  = value >= ' ' && value < 128 ? MSG_CHAR : MSG_SPCHAR;
            if (value == KEY_ENTER) value = '\n';
            if (value == KEY_BACKSPACE) value = '\b';
            do_message(type, 0, value, window->WinMPf, window->w_task);
        }
        if (event.type == MSG_KEYUP && event.value == KEY_CTRL)
            do_message(MSG_SPCHAR, 0, 0x9d, window->WinMPf, window->w_task);
        deliver_ready();
    }
    render_panel();
    window_lifetime_unlock();
}
