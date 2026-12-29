#include <krlibc.h>
#include <x3api.h>
#include <xclipboard.h>
#include <xtext_layout.h>

#include "cm_proto.h"
#include "cm_xingji_client.h"

namespace {
enum Action : UINT64
{
    LOGIN = 1800100,
    UPDATE,
    LOGOUT,
    COPY,
    BROWSER,
    CANCEL
};
constexpr UINT32 WHITE = 0xffffffff, DIM = 0xc8e5f5ff, ACCENT = 0x8feaffff;
const char      *notice;
UINT64           input_after;

// The verification page is fixed. Encode only its public URL, never a pairing code or token.
// QR version 3-M, generated offline with qrcode-terminal. Bit 0 is the leftmost module.
constexpr char   QR_URL[]  = "https://uc.xingjisoft.com/oauth/device";
constexpr UINT32 QR_ROWS[] = {
    0x1fdd077fu, 0x10517541u, 0x17557c5du, 0x174a715du, 0x1759d45du, 0x104f6241u, 0x1fd5557fu, 0x00079f00u,
    0x1a5e2aedu, 0x11ff3c8au, 0x0cd7375bu, 0x11741b18u, 0x0686d0d9u, 0x1c49c404u, 0x1d3f2cfbu, 0x08f9db03u,
    0x0bbc4b63u, 0x0e12d188u, 0x0493f771u, 0x04ffec18u, 0x07ffe7c6u, 0x1f1c0500u, 0x0b5a497fu, 0x03156741u,
    0x05f2085du, 0x13bfa35du, 0x149d435du, 0x0bf19241u, 0x0a5d797fu,
};
constexpr int QR_MODULES = sizeof(QR_ROWS) / sizeof(QR_ROWS[0]);
constexpr int QR_BORDER  = 4;
constexpr int QR_SCALE   = 5;
constexpr int QR_SIZE    = (QR_MODULES + 2 * QR_BORDER) * QR_SCALE;

bool draw_verification_qr(HDLE surface, int x, int y)
{
    if (strcmp(xingji_verification_url(), QR_URL)) return false;

    // Cache opaque, integer-sized modules and their white quiet zone across countdown repaints.
    static XCOLORA pixels[QR_SIZE * QR_SIZE];
    static bool    ready;
    if (!ready)
    {
        for (int py = 0; py < QR_SIZE; ++py)
        {
            int    row  = py / QR_SCALE - QR_BORDER;
            UINT64 bits = row >= 0 && row < QR_MODULES ? (UINT64)QR_ROWS[row] << QR_BORDER : 0;
            for (int px = 0; px < QR_SIZE; ++px)
            {
                UINT8 value               = ((bits >> (px / QR_SCALE)) & 1) ? 0 : 255;
                pixels[py * QR_SIZE + px] = {value, value, value, 255};
            }
        }
        ready = true;
    }
    return xapi_PaintBitmapOver(handle, surface, x, y, QR_SIZE, QR_SIZE, pixels) >= 0;
}

const char *tr(const char *key)
{
    return xj380_tr_key_lang(read_settings_language(), key);
}

int button(Action action, const char *key, int x, int y)
{
    const char *label = tr(key);
    ctrlmenu_control(XPAINT_BUTTON, action, x, y, label);
    return x + xtext_metrics(XTEXT_FONT_UI, 10, label).advance_x + 36;
}

// Use an explicit UTC timestamp. The XAPI calendar clock is local, while the
// server stores Unix seconds. Avoid applying the local offset twice.
void registration_date(uint64_t timestamp, char *out, size_t capacity)
{
    unsigned days = (unsigned)(timestamp / 86400);
    unsigned year = 1970, month = 0;
    unsigned lengths[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    for (;; ++year)
    {
        bool leap = !(year % 4) && ((year % 100) || !(year % 400));
        if (days < 365U + leap)
        {
            if (leap) ++lengths[1];
            break;
        }
        days -= 365U + leap;
    }
    while (month < 11 && days >= lengths[month])
    {
        days -= lengths[month];
        ++month;
    }
    snprintf(out, capacity, "%04u-%02u-%02u %02u:%02u UTC", year, month + 1, days + 1,
             (unsigned)(timestamp / 3600 % 24), (unsigned)(timestamp / 60 % 60));
}
} // namespace

const char *cm_xingji_username()
{
    const XingjiView &v = xingji_view();
    return v.can_refresh && v.username[0] ? v.username : NULL;
}

void cm_xingji_init()
{
    xingji_init();
}

bool cm_xingji_draw_avatar(int center_x, int center_y)
{
    const XingjiAvatar *avatar = xingji_avatar();
    if (!avatar) return false;
    static_assert(sizeof(XCOLORA) == 4, "The avatar uses tightly packed RGBA pixels");
    constexpr int radius = XINGJI_AVATAR_SIZE / 2;
    return xapi_PaintBitmapOver(handle, ctrlmenu_draw_handle(), center_x - radius, center_y - radius,
                                XINGJI_AVATAR_SIZE, XINGJI_AVATAR_SIZE, (const XCOLORA *)avatar->rgba) >= 0;
}

void cm_xingji_close()
{
    xingji_close();
}
bool cm_xingji_modal()
{
    return xingji_view().authorizing;
}

void cm_xingji_tick(UINT64 now, bool visible)
{
    bool modal = cm_xingji_modal();
    if (!xingji_tick(now, visible)) return;
    if (modal && !cm_xingji_modal()) input_after = ctrlmenu_clock_ns();
    if (visible || cindex == 1) ctrlmenu_invalidate(modal || cindex == 1 ? CM_BODY : CM_CONTENT);
}

bool cm_xingji_control(UINT64 id)
{
    if (id < LOGIN || id > LOGOUT) return false;
    const XingjiView &v = xingji_view();
    if (v.busy) return true;
    if (id == LOGIN && !v.can_refresh)
    {
        notice = NULL;
        xingji_login();
    }
    else if (id == UPDATE && v.can_refresh)
        xingji_refresh();
    else if (id == LOGOUT && v.can_clear)
        xingji_logout();
    ctrlmenu_invalidate(CM_BODY);
    return true;
}

bool cm_xingji_event(UINT64 type, UINT64 high, UINT64 low, UINT64 timestamp)
{
    if (type == MSG_RESIZE) return false;
    if (timestamp < input_after) return true;
    if (!cm_xingji_modal()) return false;
    const XingjiView &v = xingji_view();
    if ((type == MSG_CRL && high == CANCEL) ||
        ((type == MSG_CHAR || type == MSG_SPCHAR) && (low == XKEY_ESC || low == 27)))
    {
        xingji_cancel();
        input_after = ctrlmenu_clock_ns();
    }
    else if (type == MSG_CRL && high == COPY && v.code[0])
    {
        notice =
            xapi_ClipboardSetText(v.code, strlen(v.code)) < 0 ? "ctrlmenu.online.copy_error" : "ctrlmenu.online.copied";
    }
    else if (type == MSG_CRL && high == BROWSER && v.code[0])
    {
        char *path   = (char *)"/apps/builtin/browser/browser.elf";
        char *args[] = {path, (char *)xingji_verification_url(), NULL};
        notice       = (INT64)xapi_RunArgs(path, args) < 0 ? "ctrlmenu.online.browser_error" : NULL;
    }
    else
        return true;
    ctrlmenu_invalidate(CM_BODY);
    return true;
}

int cm_xingji_height()
{
    return xingji_view().username[0] ? 220 : 146;
}

void cm_xingji_draw(int y, int left, int right, int top, int bottom)
{
    const XingjiView &v       = xingji_view();
    HDLE              surface = ctrlmenu_draw_handle();
    int               height = cm_xingji_height(), width = right - left;
    if (y >= bottom || y + height < top || width < 100) return;
    int start = y < top ? top : y, end = y + height - 6;
    if (end > bottom) end = bottom;
    if (start < end) xapi_DrawRect(surface, left, start, right, end, 0x173c58e8, true);
    bool avatar = y >= top && y + 76 <= bottom && width >= 160 && cm_xingji_draw_avatar(left + 44, y + 40);
    if (y >= top && y + 46 <= bottom)
    {
        xapi_DrawRect(surface, left, y, right, y + 2, 0x00a2e8ff, true);
        if (!avatar) xapi_DrawFA(surface, left + 16, y + 13, 19, (char *)"user");
        int inset = avatar ? 86 : 51;
        xtext_draw_ui_rect(surface, left + inset, y + 5, width - inset - 14, 38, tr("ctrlmenu.online.title"), 16,
                           WHITE);
    }
    int row = y + 46;
    if (v.username[0])
    {
        if (row >= top && row + 32 <= bottom)
        {
            char line[576];
            snprintf(line, sizeof(line), "%s   ·   ID %s", v.username, v.subject);
            int inset = avatar ? 86 : 16;
            xtext_draw_ui_rect(surface, left + inset, row, width - inset - 16, 32, line, 14, WHITE, XTEXT_ALIGN_LEFT,
                               10);
        }
        row += 34;
        if (row >= top && row + 30 <= bottom)
        {
            char date[48], line[224];
            if (v.registered_at) registration_date(v.registered_at, date, sizeof(date));
            snprintf(line, sizeof(line), "XJ380 Computer   ·   %s",
                     v.registered_at ? date : tr("ctrlmenu.online.pending"));
            xtext_draw_ui_rect(surface, left + 16, row, width - 32, 30, line, 11, DIM, XTEXT_ALIGN_LEFT, 9);
        }
        row += 40;
    }
    if (row >= top && row + 44 <= bottom)
        xtext_draw_ui_wrapped_rect(surface, left + 16, row, width - 32, 44, tr(v.status), 11,
                                   v.connected ? ACCENT : DIM, 9);
    row += 50;
    if (v.busy || row < top || row + 32 > bottom) return;
    int x = left + 16;
    if (!v.throttled)
        x = v.can_refresh ? button(UPDATE, "ctrlmenu.online.refresh", x, row)
                          : button(LOGIN, "ctrlmenu.online.login", x, row);
    if (v.can_clear) button(LOGOUT, "ctrlmenu.online.logout", x, row);
}

void cm_xingji_paint()
{
    const XingjiView &v = xingji_view();
    ctrlmenu_reset_controls();
    HDLE surface = ctrlmenu_draw_handle();
    int  width   = (int)win_width - 32;
    if (width > 684) width = 684;
    int x = ((int)win_width - width) / 2, y = ((int)win_height - 314) / 2;
    if (y < 122) y = 122;
    xapi_DrawRect(surface, x, y, x + width, y + 314, 0x12324aff, true);
    xapi_DrawRect(surface, x, y, x + width, y + 3, 0x00a2e8ff, true);
    x     += 20;
    width -= 40;
    xtext_draw_ui_rect(surface, x, y + 10, width, 38, tr("ctrlmenu.online.pairing_title"), 19, WHITE);
    int next = x;
    if (v.code[0])
    {
        // Leave room for the manual URL even when the display is too narrow for both columns.
        constexpr int inset   = QR_SIZE + 20;
        bool          show_qr = width >= inset + 320 && draw_verification_qr(surface, x + width - QR_SIZE, y + 56);
        if (show_qr) width -= inset;
        xtext_draw_ui_wrapped_rect(surface, x, y + 48, width, 60,
                                   tr(show_qr ? "ctrlmenu.online.instructions" : "ctrlmenu.online.manual"), 11, DIM, 9);
        xtext_draw_ui_rect(surface, x, y + 108, width, 30, xingji_verification_url(), 13, ACCENT, XTEXT_ALIGN_CENTER,
                           9);
        xapi_DrawRect(surface, x, y + 144, x + width, y + 202, 0x0a2335ff, true);
        xtext_draw_ui_rect(surface, x, y + 144, width, 58, v.code, 26, WHITE, XTEXT_ALIGN_CENTER);
        char wait[192];
        snprintf(wait, sizeof(wait), "%s   %02u:%02u", tr(notice ? notice : "ctrlmenu.online.waiting"), v.seconds / 60,
                 v.seconds % 60);
        xtext_draw_ui_rect(surface, x, y + 212, width, 36, wait, 11, DIM, XTEXT_ALIGN_CENTER, 9);
        next = button(BROWSER, "ctrlmenu.online.browser", next, y + 264);
        next = button(COPY, "ctrlmenu.online.copy", next, y + 264);
    }
    else
        xtext_draw_ui_wrapped_rect(surface, x, y + 52, width, 54, tr("ctrlmenu.online.checking"), 11, DIM, 9);
    button(CANCEL, "ctrlmenu.account.cancel", next, y + 264);
}
