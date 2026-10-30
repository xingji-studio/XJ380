#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
#include "../include/user/permission_types.h"
struct UserInfo;
using pcb_t = void *;
using tcb_t = void *;
using vfs_node_t = void *;
#include "permissions_api.inc"
struct SHEET_BUFFER { uint8_t r, g, b, a; };
struct SHEET { void *buffer; };
struct SHEET_INFO { unsigned scrx = 1280, scry = 768; };
static SHEET_INFO manager;
static SHEET_INFO *sht_img = &manager;
static SHEET mouse_sheet;
SHEET *mouse_ct_sheet_img = &mouse_sheet;
struct mouse_dec
{
    uint8_t btn = 0, pending_btn_down = 0, pending_btn_up = 0, last_btn = 0;
    bool left, right, center, left_release_pending, win_move_lock, win_resize_lock;
    bool win_move_pending, win_resize_pending;
    void *left_press_window, *left_release_window;
    int scroll, last_mouse_x, last_mouse_y;
};
mouse_dec ms_dec = {};
static int mouse_x, mouse_y;
static int get_mouse_x() { return mouse_x; }
static int get_mouse_y() { return mouse_y; }
static constexpr int FixedSheetType = 0;
static bool backend;
static size_t prompt_index;
static std::vector<PermissionPrompt> prompts;
static std::vector<uint64_t> answers;
bool permissions_prompt(PermissionPrompt *out)
{
    if (prompt_index == prompts.size()) return false;
    *out = prompts[prompt_index];
    return true;
}
void permissions_answer(uint64_t token, bool approved)
{
    assert(prompt_index < prompts.size() && token == prompts[prompt_index].token && approved);
    answers.push_back(token);
    ++prompt_index;
}
void permissions_set_backend(bool available) { backend = available; }
struct ImeRawKey {};
static bool keyboard_poll_gui_event(ImeRawKey *) { return false; }
static void create_sheet(SHEET_INFO *s, unsigned, unsigned, unsigned, unsigned, int, int, SHEET **out)
{
    *out = new SHEET{calloc(s->scrx * s->scry, sizeof(SHEET_BUFFER))};
}
static void draw_rect(SHEET_INFO *, SHEET *, int, int, int, int, const SHEET_BUFFER &) {}
static void PrintString(SHEET_INFO *, SHEET *, int, int, const char *, const SHEET_BUFFER &) {}
static void lift_sheet(SHEET_INFO *, SHEET *) {}
static void refresh_sheet(SHEET_INFO *) {}
static void move_mouse(SHEET_INFO *, SHEET *, int, int) {}
#include "permissions_gui_production.inc"

static void event(uint8_t buttons, uint8_t down, uint8_t up)
{
    ms_dec.btn = buttons;
    ms_dec.pending_btn_down = down;
    ms_dec.pending_btn_up = up;
    assert(graphics_permissions_mouse());
}

static void click()
{
    event(1, 1, 0);
    event(0, 0, 1);
}

int main()
{
    for (uint64_t token = 1; token <= 5; ++token)
    {
        PermissionPrompt p = {};
        p.token = token;
        p.asking = XPERM_CS;
        p.target_type = XUT_Custom;
        prompts.push_back(p);
    }
    graphics_permissions_initialize();
    assert(backend);
    graphics_permissions_poll();
    mouse_x = panel_x + 100;
    mouse_y = button_y + 10;
    click();
    graphics_permissions_poll();
    click(); // A fresh click without moving must approve the next permission.
    assert((answers == std::vector<uint64_t>{1, 2}));

    ms_dec.btn = 1; // A press held across a new dialog may not approve it.
    graphics_permissions_poll();
    event(0, 0, 1);
    assert(answers.size() == 2);
    click();
    assert(answers.back() == 3);

    ms_dec.btn = 0;
    ms_dec.pending_btn_down = ms_dec.pending_btn_up = 1;
    graphics_permissions_poll();
    event(0, 1, 1); // A complete queued click from the preceding view is discarded.
    assert(answers.size() == 3);
    click();
    assert(answers.back() == 4);

    graphics_permissions_poll();
    event(1, 1, 0);
    mouse_x = panel_x + panel_w - 40; // Press and release in different buttons.
    event(0, 0, 1);
    assert(answers.size() == 4);
    mouse_x = panel_x + 100;
    click();
    graphics_permissions_poll();
    assert(answers.size() == 5 && !graphics_permissions_active());
    assert(!graphics_permissions_mouse());
    free(permission_ct_sheet_img->buffer);
    delete permission_ct_sheet_img;
    puts("fresh clicks, held presses, stale input and modal isolation passed");
}
