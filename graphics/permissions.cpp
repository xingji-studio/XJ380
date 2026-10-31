#include <graphics/permissions.h>
#include <graphics/ime.h>
#include <user/permissions.h>
#include <font.h>
#include <proto.hpp>
#include <ps2/mouse.h>
#include <stdio.h>

SHEET *permission_ct_sheet_img;
static uint64_t displayed_token;
static int panel_x, panel_y, panel_w, button_y;
static bool armed;
static int pressed_button;
extern mouse_dec ms_dec;
extern SHEET *mouse_ct_sheet_img;

bool graphics_permissions_active()
{
    return __atomic_load_n(&displayed_token, __ATOMIC_ACQUIRE) != 0;
}

static const char *type_name(UserType type)
{
    static const char *names[] = {"Root", "System", "Admin", "Visitor", "Custom"};
    return type >= XUT_Root && type <= XUT_Custom ? names[type] : "Invalid";
}

static void text(int x, int y, const char *value)
{
    // Keep metadata from inserting control characters into the trusted prompt.
    char safe[256];
    size_t i = 0;
    for (; value[i] && i + 1 < sizeof(safe); ++i)
        safe[i] = (unsigned char)value[i] < 32 ? '?' : value[i];
    safe[i] = 0;
    PrintString(sht_img, permission_ct_sheet_img, x, y, safe, {235, 240, 248, 255});
}

void graphics_permissions_initialize()
{
    if (!sht_img || sht_img->scrx < 480 || sht_img->scry < 440) return;
    create_sheet(sht_img, 0, 0, sht_img->scrx, sht_img->scry, FixedSheetType, 32765,
                 &permission_ct_sheet_img);
    permissions_set_backend(permission_ct_sheet_img != NULL);
}

void graphics_permissions_poll()
{
    if (!permission_ct_sheet_img) return;
    PermissionPrompt prompt = {};
    bool pending = permissions_prompt(&prompt);
    uint64_t previous = __atomic_load_n(&displayed_token, __ATOMIC_ACQUIRE);
    if ((!pending && !previous) || (pending && previous == prompt.token)) return;
    // Discard queued application keystrokes when entering/leaving a secure dialog.
    ImeRawKey key;
    while (keyboard_poll_gui_event(&key)) {}
    size_t bytes = (size_t)sht_img->scrx * sht_img->scry * sizeof(SHEET_BUFFER);
    memset(permission_ct_sheet_img->buffer, 0, bytes);
    if (pending)
    {
        panel_w = sht_img->scrx > 760 ? 720 : sht_img->scrx - 32;
        panel_x = (sht_img->scrx - panel_w) / 2;
        panel_y = (sht_img->scry - 420) / 2;
        button_y = panel_y + 366;
        draw_rect(sht_img, permission_ct_sheet_img, 0, 0, sht_img->scrx - 1, sht_img->scry - 1,
                  {8, 12, 24, 180});
        draw_rect(sht_img, permission_ct_sheet_img, panel_x, panel_y, panel_x + panel_w, panel_y + 420,
                  {28, 36, 54, 255});
        text(panel_x + 20, panel_y + 16, "XJ380 - Permission approval");
        char line[256];
        snprintf(line, sizeof(line), "Program: %s   PID: %llu   PPID: %llu   TID: %llu", prompt.name,
                 (unsigned long long)prompt.pid, (unsigned long long)prompt.ppid, (unsigned long long)prompt.tid);
        text(panel_x + 20, panel_y + 44, line);
        snprintf(line, sizeof(line), "Owner: %s   Current: %s   Target: %s", prompt.user,
                 type_name(prompt.current_type), type_name(prompt.target_type));
        text(panel_x + 20, panel_y + 66, line);
        text(panel_x + 20, panel_y + 88, "Executable:");
        size_t columns = (panel_w - 40) / 8;
        for (size_t row = 0; row < 3; ++row)
        {
            size_t offset = row * columns, length = strlen(prompt.path);
            if (offset >= length) break;
            size_t count = length - offset < columns ? length - offset : columns;
            memcpy(line, prompt.path + offset, count);
            line[count] = 0;
            if (row == 2 && offset + count < length && count >= 3)
            {
                memcpy(line, "...", 3);
                memcpy(line + 3, prompt.path + length - count + 3, count - 3);
            }
            text(panel_x + 20, panel_y + 108 + row * 18, line);
        }
        if (prompt.resource[0])
        {
            text(panel_x + 20, panel_y + 166, "Requested file / directory:");
            for (size_t row = 0; row < 2; ++row)
            {
                size_t offset = row * columns, length = strlen(prompt.resource);
                if (offset >= length) break;
                size_t count = length - offset < columns ? length - offset : columns;
                memcpy(line, prompt.resource + offset, count);
                line[count] = 0;
                if (row == 1 && offset + count < length && count >= 3)
                {
                    memcpy(line, "...", 3);
                    memcpy(line + 3, prompt.resource + length - count + 3, count - 3);
                }
                text(panel_x + 20, panel_y + 184 + row * 18, line);
            }
        }
        if (prompt.special_id)
        {
            const char *description = prompt.special_id == XSPT_ReadPicture ? "List and read your pictures" :
                prompt.special_id == XSPT_WritePicture ? "Create and write your pictures" : "Delete your pictures";
            snprintf(line, sizeof(line), "Special permission #%llu: %s", (unsigned long long)prompt.special_id,
                     description);
            text(panel_x + 20, panel_y + 230, line);
            text(panel_x + 20, panel_y + 264, "Your choice is remembered for this user and executable.");
            text(panel_x + 20, panel_y + 286, "Approval and denial both apply to future launches.");
            text(panel_x + 20, panel_y + 308, "Other users' albums are never included.");
            text(panel_x + 20, panel_y + 330, "Ordinary file grants cannot override this decision.");
        }
        else
        {
            static const char *labels[] = {"R  Read ordinary files", "W  Write ordinary files",
                "CS Access own settings", "NV Visit other directories", "SV Visit system directories",
                "SR Read system files", "SW Write system files"};
            for (unsigned i = 0; i < 7; ++i)
            {
                uint8_t bit = XPERM_R >> i;
                snprintf(line, sizeof(line), "%s  [%c -> %c] %s", labels[i], prompt.current & bit ? 'Y' : 'N',
                         (prompt.current | prompt.asking) & bit ? 'Y' : 'N', prompt.asking & bit ? "REQUESTING" : "");
                text(panel_x + 20, panel_y + 228 + i * 18, line);
            }
        }
        draw_rect(sht_img, permission_ct_sheet_img, panel_x + 20, button_y, panel_x + panel_w / 2 - 10,
                  button_y + 34, {45, 112, 76, 255});
        draw_rect(sht_img, permission_ct_sheet_img, panel_x + panel_w / 2 + 10, button_y,
                  panel_x + panel_w - 20, button_y + 34, {132, 57, 64, 255});
        text(panel_x + 40, button_y + 9, "Approve");
        text(panel_x + panel_w / 2 + 30, button_y + 9, "Deny");
        // A released pointer can begin a fresh click immediately, even when it
        // stays over the same button for the next permission. Pending/held
        // presses belong to the previous view and must be released first.
        armed = ms_dec.btn == 0 && !(__atomic_load_n(&ms_dec.pending_btn_down, __ATOMIC_ACQUIRE) & 1);
        pressed_button = 0;
    }
    __atomic_store_n(&displayed_token, pending ? prompt.token : 0, __ATOMIC_RELEASE);
    lift_sheet(sht_img, permission_ct_sheet_img);
    refresh_sheet(sht_img);
}

bool graphics_permissions_mouse()
{
    uint64_t token = __atomic_load_n(&displayed_token, __ATOMIC_ACQUIRE);
    if (!token) return false;
    int x = get_mouse_x(), y = get_mouse_y();
    uint8_t down = __atomic_exchange_n(&ms_dec.pending_btn_down, 0, __ATOMIC_ACQ_REL);
    uint8_t up = __atomic_exchange_n(&ms_dec.pending_btn_up, 0, __ATOMIC_ACQ_REL);
    int button = y >= button_y && y <= button_y + 34 ?
        (x >= panel_x + 20 && x <= panel_x + panel_w / 2 - 10 ? 1 :
         x >= panel_x + panel_w / 2 + 10 && x <= panel_x + panel_w - 20 ? 2 : 0) : 0;
    // A prompt never accepts a click already held when it appeared.
    if (armed && (down & 1)) pressed_button = button;
    if (armed && (up & 1))
    {
        if (pressed_button && pressed_button == button) permissions_answer(token, button == 1);
        pressed_button = 0;
    }
    if (!ms_dec.btn) armed = true;
    ms_dec.left = ms_dec.right = ms_dec.center = false;
    ms_dec.left_release_pending = false;
    ms_dec.left_press_window = ms_dec.left_release_window = NULL;
    ms_dec.win_move_lock = ms_dec.win_resize_lock = false;
    ms_dec.win_move_pending = ms_dec.win_resize_pending = false;
    ms_dec.scroll = 0;
    move_mouse(sht_img, mouse_ct_sheet_img, x, y);
    refresh_sheet(sht_img);
    ms_dec.last_mouse_x = x;
    ms_dec.last_mouse_y = y;
    ms_dec.last_btn = ms_dec.btn;
    return true;
}
