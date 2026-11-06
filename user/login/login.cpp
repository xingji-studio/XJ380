#include <xtext_layout.h>
#include <x3api.h>
#include <xapi_json.h>
#include <xj380_i18n.h>

static HDLE   g_handle = 0;
static UINT64 g_width  = 0;
static UINT64 g_height = 0;
static int    g_language = XJ380_LANGUAGE_ZH_CN;

static const UINT32 BLUE       = 0x0f4c9aff;
static const UINT32 ACCENT     = 0x00a2e8ff;
static const UINT32 WHITE      = 0xffffffff;
static const UINT32 BLACK      = 0x000000ff;
static const UINT32 RED        = 0xff2d2dff;
static const UINT32 GREEN      = 0x02e16eff;
static const UINT32 LIGHT_LINE = 0xe6e6e6ff;

static char g_username[64];
static char g_password[128];
static char g_confirm[128];
static int  g_focus = 0;
static bool g_oobe = false;
static LoginUserInfo g_users[128];
static UINT64 g_user_count = 0;
static UINT64 g_selected_user = 0;
static char g_message[160];

enum LoginState
{
    LOGIN_ACTIVE,
    LOGIN_CLOSING,
    LOGIN_CLOSED,
};

static UINT32 g_login_state = LOGIN_ACTIVE;
static bool g_frame_drawn = false;
static bool g_oobe_submitting = false;
static const char *LOGIN_DEFAULT_BACKGROUND = "/system/resources/image/background3.png";

struct Rect
{
    int x;
    int y;
    int w;
    int h;
};

struct RegionCache
{
    Rect     rect;
    XCOLORA *pixels;
};

static RegionCache g_input_cache[3];
static RegionCache g_message_cache;
static RegionCache g_login_input_cache;
static RegionCache g_login_message_cache;

static Rect OOBE_INPUT_RECTS[3] = {
    {224, 136, 321, 29},
    {224, 186, 321, 29},
    {224, 236, 321, 29},
};
static Rect OOBE_MESSAGE_RECT = {64, 350, 620, 28};
static Rect LOGIN_INPUT_RECT = {128, 168, 301, 29};
static Rect LOGIN_MESSAGE_RECT = {64, 210, 520, 28};
static Rect OOBE_SUBMIT_RECT = {224, 294, 151, 35};

UINT32 g_message_color = RED;

static char *login_tr(const char *zh_cn, const char *en_us)
{
    return xj380_tr_lang(g_language, zh_cn, en_us);
}

static void copy_cstr(char *dst, size_t dst_size, const char *src)
{
    if (dst == NULL || dst_size == 0) return;
    memset(dst, 0, dst_size);
    if (src == NULL) return;
    strncpy(dst, src, dst_size - 1);
}

static void clear_passwords()
{
    volatile char *password = g_password;
    volatile char *confirm = g_confirm;
    for (size_t i = 0; i < sizeof(g_password); ++i) password[i] = 0;
    for (size_t i = 0; i < sizeof(g_confirm); ++i) confirm[i] = 0;
}

static bool username_char_ok(char ch)
{
    return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '_' ||
           ch == '-' || ch == ' ';
}

static bool username_ok(const char *username)
{
    if (username == NULL || username[0] == '\0') return false;
    if (username[0] == ' ') return false;
    size_t len = strlen(username);
    if (len == 0 || len >= sizeof(g_username) || username[len - 1] == ' ') return false;
    for (size_t i = 0; i < len; i++)
    {
        if (!username_char_ok(username[i])) return false;
    }
    return true;
}

static bool append_char(char *buf, size_t size, char ch)
{
    size_t len = strlen(buf);
    if (len + 1 >= size) return false;
    buf[len] = ch;
    buf[len + 1] = '\0';
    return true;
}

static void backspace_char(char *buf)
{
    size_t len = strlen(buf);
    if (len == 0) return;
    buf[len - 1] = '\0';
}

static void free_region_cache(RegionCache *cache)
{
    if (cache == NULL) return;
    if (cache->pixels != NULL)
    {
        free(cache->pixels);
        cache->pixels = NULL;
    }
    memset(&cache->rect, 0, sizeof(cache->rect));
}

static bool alloc_region_cache(RegionCache *cache, Rect rect)
{
    if (cache == NULL || rect.w <= 0 || rect.h <= 0) return false;
    if (cache->pixels != NULL && cache->rect.w == rect.w && cache->rect.h == rect.h) return true;

    free_region_cache(cache);
    cache->pixels = (XCOLORA *)malloc((size_t)rect.w * (size_t)rect.h * sizeof(XCOLORA));
    if (cache->pixels == NULL) return false;
    cache->rect = rect;
    return true;
}

static void capture_region(RegionCache *cache, Rect rect)
{
    if (!alloc_region_cache(cache, rect)) return;
    xapi_ReadBufferA(g_handle, rect.x, rect.y, rect.w, rect.h, (XCOLOR *)cache->pixels);
}

static void restore_region(RegionCache *cache)
{
    if (cache == NULL || cache->pixels == NULL) return;
    xapi_WriteBufferA(g_handle, cache->rect.x, cache->rect.y, cache->rect.w, cache->rect.h, cache->pixels);
}

static void draw_background()
{
    char configured_path[256];
    copy_cstr(configured_path, sizeof(configured_path), LOGIN_DEFAULT_BACKGROUND);

    if (!g_oobe && g_user_count > 0 && g_selected_user < g_user_count)
    {
        char settings_path[256];
        snprintf(settings_path, sizeof(settings_path), "/users/%s/settings.json", g_users[g_selected_user].name);
        XFILE *file = xapi_OpenFile(settings_path);
        if (file != NULL && file->buffer != NULL && file->length > 0 && file->length <= 65535)
        {
            char *json_text = (char *)malloc((size_t)file->length + 1);
            if (json_text != NULL)
            {
                memcpy(json_text, file->buffer, (size_t)file->length);
                json_text[file->length] = '\0';
                XJsonDocument document;
                memset(&document, 0, sizeof(document));
                if (xapi_parseJson(json_text, &document) == XAPI_JSON_PARSE_OK && document.root != NULL &&
                    document.root->type == XAPI_JSON_VALUE_OBJECT)
                {
                    XJsonValue *background = xapi_jsonObjectGet(document.root, "ctrlmenu_background");
                    if (background != NULL && background->type == XAPI_JSON_VALUE_STRING &&
                        background->as.stringValue != NULL && background->as.stringValue[0] != '\0')
                        copy_cstr(configured_path, sizeof(configured_path), background->as.stringValue);
                }
                xapi_freeJsonDocument(&document);
                free(json_text);
            }
        }
        if (file != NULL) xapi_CloseFile(file);
    }

    UINT32 image_width = 0;
    UINT32 image_height = 0;
    xapi_GetPicSize(&image_width, &image_height, configured_path);
    if ((image_width == 0 || image_height == 0) && strcmp(configured_path, LOGIN_DEFAULT_BACKGROUND) != 0)
    {
        copy_cstr(configured_path, sizeof(configured_path), LOGIN_DEFAULT_BACKGROUND);
        xapi_GetPicSize(&image_width, &image_height, configured_path);
    }
    if (image_width != 0 && image_height != 0)
    {
        xapi_DrawPicture(g_handle, 0, 0, (UINT32)g_width, (UINT32)g_height, configured_path);
        return;
    }

    xapi_DrawRect(g_handle, 0, 0, (UINT32)g_width - 1, (UINT32)g_height - 1, BLUE, true);
}

static void capture_oobe_dynamic_regions()
{
    for (int i = 0; i < 3; i++) capture_region(&g_input_cache[i], OOBE_INPUT_RECTS[i]);
    capture_region(&g_message_cache, OOBE_MESSAGE_RECT);
}

static void capture_login_dynamic_regions()
{
    capture_region(&g_login_input_cache, LOGIN_INPUT_RECT);
    capture_region(&g_login_message_cache, LOGIN_MESSAGE_RECT);
}

static bool inside_rect(int x, int y, const Rect &rectangle)
{
    return x >= rectangle.x && y >= rectangle.y && x < rectangle.x + rectangle.w &&
           y < rectangle.y + rectangle.h;
}

static int label_width(const char *text, UINT32 size)
{
    XTextMetrics metrics = xtext_metrics(XTEXT_FONT_UI, size, text);
    return metrics.ink_right - metrics.ink_left;
}

static void layout_login_form()
{
    const char *oobe_labels[] = {login_tr("用户名：", "Username:"), login_tr("密码：", "Password:"),
                                 login_tr("确认密码：", "Confirm password:")};
    int oobe_label_width = 144;
    for (const char *label : oobe_labels)
    {
        int width = label_width(label, 14);
        if (width > oobe_label_width) oobe_label_width = width;
    }
    for (Rect &rectangle : OOBE_INPUT_RECTS)
    {
        rectangle.x = 64 + oobe_label_width + 16;
        int available = (int)g_width - rectangle.x - 64;
        rectangle.w = (available < 320 ? available : 320) + 1;
    }
    OOBE_SUBMIT_RECT.x = OOBE_INPUT_RECTS[0].x;
    int submit_width = label_width(login_tr("创建账户", "Create Account"), 13) + 28;
    if (submit_width < 151) submit_width = 151;
    int submit_available = (int)g_width - OOBE_SUBMIT_RECT.x - 64;
    OOBE_SUBMIT_RECT.w = submit_width < submit_available ? submit_width : submit_available;
    int login_label_width = label_width(login_tr("密码：", "Password:"), 16);
    int user_label_width = label_width(login_tr("用户：", "User:"), 16);
    if (login_label_width < user_label_width) login_label_width = user_label_width;
    if (login_label_width < 48) login_label_width = 48;
    LOGIN_INPUT_RECT.x = 64 + login_label_width + 16;
    int available = (int)g_width - LOGIN_INPUT_RECT.x - 112;
    LOGIN_INPUT_RECT.w = (available < 300 ? available : 300) + 1;
    OOBE_MESSAGE_RECT.w = LOGIN_MESSAGE_RECT.w = g_width > 128 ? (int)g_width - 128 : 1;
}

static void refresh_region(const Rect &rectangle)
{
    xapi_RefreshPartWindow(g_handle, rectangle.x, rectangle.y,
                           rectangle.x + rectangle.w, rectangle.y + rectangle.h);
}

static Rect login_submit_rect()
{
    return {LOGIN_INPUT_RECT.x + LOGIN_INPUT_RECT.w + 7,
            LOGIN_INPUT_RECT.y + (LOGIN_INPUT_RECT.h - 24) / 2, 24, 24};
}

static void draw_message(const Rect &rectangle, const char *text, UINT32 color)
{
    xtext_draw_ui_rect(g_handle, rectangle.x, rectangle.y, rectangle.w, rectangle.h, text, 12, color,
                       XTEXT_ALIGN_LEFT, 10);
}

static void draw_input_box(const Rect &rectangle, const char *value, bool password, bool focused)
{
    const int text_size = 12;
    int x = rectangle.x, y = rectangle.y;
    int right = x + rectangle.w - 1, bottom = y + rectangle.h - 1;
    UINT32 border = focused ? ACCENT : LIGHT_LINE;
    xapi_DrawRect(g_handle, x, y, right, bottom, WHITE, true);
    xapi_DrawRect(g_handle, x, y, right, y + 1, border, true);
    xapi_DrawRect(g_handle, x, bottom - 1, right, bottom, border, true);
    xapi_DrawRect(g_handle, x, y, x + 1, bottom, border, true);
    xapi_DrawRect(g_handle, right - 1, y, right, bottom, border, true);

    char text[sizeof(g_password)] = {};
    if (password)
    {
        size_t length = strlen(value);
        if (length >= sizeof(text)) length = sizeof(text) - 1;
        for (size_t i = 0; i < length; ++i) text[i] = '*';
    }
    else copy_cstr(text, sizeof(text), value);

    XTextStyle style = xtext_style(XTEXT_FONT_UI, text_size, XTEXT_ANCHOR_BASELINE);
    XTextMetrics metrics = xtext_metrics(XTEXT_FONT_UI, text_size, text);
    int baseline = y + (rectangle.h - metrics.reference_bottom + metrics.reference_top) / 2 - metrics.reference_top;
    XTextRect clip = {x + 8, y + 2, rectangle.w - 16, rectangle.h - 4};
    INT32 position = 0;
    xapi_GetTextPosition(&style, text, strlen(text), &position);
    int pen_x = clip.x - metrics.ink_left;
    if (pen_x + position > clip.x + clip.width - 2) pen_x = clip.x + clip.width - 2 - position;
    xapi_DrawTextEx(g_handle, pen_x, baseline, text, &style, BLACK, &clip);

    if (focused)
    {
        int cursor_top = baseline - metrics.ascent;
        int cursor_bottom = baseline + metrics.descent;
        if (cursor_top < clip.y) cursor_top = clip.y;
        if (cursor_bottom >= clip.y + clip.height) cursor_bottom = clip.y + clip.height - 1;
        int cursor_x = pen_x + position;
        xapi_DrawRect(g_handle, cursor_x, cursor_top, cursor_x + 1, cursor_bottom, BLACK, true);
    }
}

static void draw_oobe()
{
    g_frame_drawn = true;
    draw_background();
    xtext_draw_ui_rect(g_handle, 64, 32, (int)g_width - 128, 64,
                       login_tr("欢迎使用 XJ380", "Welcome to XJ380"), 36, WHITE, XTEXT_ALIGN_LEFT, 24);
    xtext_draw_ui_rect(g_handle, 64, 96, (int)g_width - 128, 28,
                       login_tr("创建第一个管理员账户", "Create the first administrator account"), 16, WHITE,
                       XTEXT_ALIGN_LEFT, 12);
    xtext_draw_ui_rect(g_handle, 64, OOBE_INPUT_RECTS[0].y, OOBE_INPUT_RECTS[0].x - 80,
                       OOBE_INPUT_RECTS[0].h, login_tr("用户名：", "Username:"), 14, WHITE, XTEXT_ALIGN_LEFT, 10);
    xtext_draw_ui_rect(g_handle, 64, OOBE_INPUT_RECTS[1].y, OOBE_INPUT_RECTS[1].x - 80,
                       OOBE_INPUT_RECTS[1].h, login_tr("密码：", "Password:"), 14, WHITE, XTEXT_ALIGN_LEFT, 10);
    xtext_draw_ui_rect(g_handle, 64, OOBE_INPUT_RECTS[2].y, OOBE_INPUT_RECTS[2].x - 80,
                       OOBE_INPUT_RECTS[2].h, login_tr("确认密码：", "Confirm password:"), 14, WHITE, XTEXT_ALIGN_LEFT, 10);
    capture_oobe_dynamic_regions();

    draw_input_box(OOBE_INPUT_RECTS[0], g_username, false, g_focus == 0);
    draw_input_box(OOBE_INPUT_RECTS[1], g_password, true, g_focus == 1);
    draw_input_box(OOBE_INPUT_RECTS[2], g_confirm, true, g_focus == 2);

    xapi_DrawRect(g_handle, OOBE_SUBMIT_RECT.x, OOBE_SUBMIT_RECT.y,
                   OOBE_SUBMIT_RECT.x + OOBE_SUBMIT_RECT.w - 1,
                   OOBE_SUBMIT_RECT.y + OOBE_SUBMIT_RECT.h - 1, ACCENT, true);
    xtext_draw_ui_rect(g_handle, OOBE_SUBMIT_RECT.x, OOBE_SUBMIT_RECT.y,
                       OOBE_SUBMIT_RECT.w, OOBE_SUBMIT_RECT.h, login_tr("创建账户", "Create Account"),
                       13, WHITE, XTEXT_ALIGN_CENTER, 9);
    draw_message(OOBE_MESSAGE_RECT,
                  g_message[0] != '\0' ? g_message :
                                          login_tr("按制表键切换输入框，按回车键创建账户。",
                                                   "Press Tab to move between fields; Enter creates the account."),
                  g_message[0] != '\0' ? g_message_color : WHITE);
    xapi_RefreshWindow(g_handle);
}

static void draw_login()
{
    g_frame_drawn = true;
    draw_background();
    const char *name = g_user_count > 0 ? g_users[g_selected_user].name : "";
    xtext_draw_ui_rect(g_handle, 64, 32, (int)g_width - 128, 72,
                       login_tr("登录", "Sign in"), 40, WHITE, XTEXT_ALIGN_LEFT, 24);
    xtext_draw_ui_rect(g_handle, 64, 124, LOGIN_INPUT_RECT.x - 80, 29, login_tr("用户：", "User:"), 16, WHITE,
                       XTEXT_ALIGN_LEFT, 12);
    xtext_draw_ui_rect(g_handle, LOGIN_INPUT_RECT.x, 124, (int)g_width - LOGIN_INPUT_RECT.x - 64, 29, name, 16, WHITE,
                       XTEXT_ALIGN_LEFT, 10);
    xtext_draw_ui_rect(g_handle, 64, LOGIN_INPUT_RECT.y, LOGIN_INPUT_RECT.x - 80, LOGIN_INPUT_RECT.h,
                       login_tr("密码：", "Password:"), 16, WHITE, XTEXT_ALIGN_LEFT, 12);
    capture_login_dynamic_regions();

    draw_input_box(LOGIN_INPUT_RECT, g_password, true, true);
    Rect submit = login_submit_rect();
    xapi_DrawPicture(g_handle, submit.x, submit.y, submit.w, submit.h,
                     (char *)"/system/resources/icon/nextstep.png");
    if (g_message[0] != '\0') draw_message(LOGIN_MESSAGE_RECT, g_message, RED);
    xapi_RefreshWindow(g_handle);
}

static void redraw_oobe_dynamic()
{
    if (!g_frame_drawn)
    {
        draw_oobe();
        return;
    }

    for (int i = 0; i < 3; i++) restore_region(&g_input_cache[i]);
    restore_region(&g_message_cache);

    draw_input_box(OOBE_INPUT_RECTS[0], g_username, false, g_focus == 0);
    draw_input_box(OOBE_INPUT_RECTS[1], g_password, true, g_focus == 1);
    draw_input_box(OOBE_INPUT_RECTS[2], g_confirm, true, g_focus == 2);
    draw_message(OOBE_MESSAGE_RECT,
                  g_message[0] != '\0' ? g_message :
                                          login_tr("按制表键切换输入框，按回车键创建账户。",
                                                   "Press Tab to move between fields; Enter creates the account."),
                  g_message[0] != '\0' ? g_message_color : WHITE);

    for (const Rect &rectangle : OOBE_INPUT_RECTS) refresh_region(rectangle);
    refresh_region(OOBE_MESSAGE_RECT);
}

static void redraw_login_dynamic()
{
    if (!g_frame_drawn)
    {
        draw_login();
        return;
    }

    restore_region(&g_login_input_cache);
    restore_region(&g_login_message_cache);
    draw_input_box(LOGIN_INPUT_RECT, g_password, true, true);
    if (g_message[0] != '\0') draw_message(LOGIN_MESSAGE_RECT, g_message, g_message_color);

    refresh_region(LOGIN_INPUT_RECT);
    refresh_region(LOGIN_MESSAGE_RECT);
}

static const char *error_message(INT64 ret, bool create)
{
    if (ret == -11) return login_tr("尝试过于频繁，请稍后重试。", "Too many attempts. Try again later.");
    if (ret == -13) return login_tr("密码错误，请重试。", "Incorrect password. Try again.");
    if (ret == -17) return login_tr("系统中已经存在账户。", "An account already exists on this system.");
    if (ret == -22)
    {
        return create ? login_tr("用户名或密码不符合要求。", "The username or password is invalid.") :
                        login_tr("请输入用户名和密码。", "Enter a username and password.");
    }
    if (ret == -2) return login_tr("没有找到这个用户。", "This user was not found.");
    if (ret == -5) return login_tr("账户数据或安全随机源不可用，请检查系统。", "Account storage or secure randomness is unavailable.");
    return create ? login_tr("创建账户失败。", "Failed to create the account.") :
                    login_tr("登录失败。", "Sign-in failed.");
}

static bool submit_oobe()
{
    if (g_oobe_submitting) return false;

    if (!username_ok(g_username))
    {
        copy_cstr(g_message, sizeof(g_message),
                  login_tr("用户名只能使用英文、数字、空格、下划线和短横线。",
                           "Usernames can only use letters, numbers, spaces, underscores, and hyphens."));
        return false;
    }
    if (g_password[0] == '\0')
    {
        copy_cstr(g_message, sizeof(g_message), login_tr("请输入密码。", "Enter a password."));
        return false;
    }
    if (strcmp(g_password, g_confirm) != 0)
    {
        copy_cstr(g_message, sizeof(g_message), login_tr("两次输入的密码不一致。", "The passwords do not match."));
        return false;
    }

    g_oobe_submitting = true;

    g_message_color = GREEN;
    copy_cstr(g_message, sizeof(g_message), login_tr("正在创建账户...", "Creating account..."));
    redraw_oobe_dynamic();

    INT64 ret = (INT64)xapi_UserCreateFirst(g_username, g_password);
    clear_passwords();
    if (ret == 0) return true;
    g_oobe_submitting = false;
    g_message_color = RED;
    copy_cstr(g_message, sizeof(g_message), error_message(ret, true));
    return false;
}

static bool submit_login()
{
    if (g_user_count == 0)
    {
        copy_cstr(g_message, sizeof(g_message), login_tr("没有可登录的用户。", "No users are available to sign in."));
        return false;
    }
    INT64 ret = (INT64)xapi_UserLogin(g_users[g_selected_user].name, g_password);
    clear_passwords();
    if (ret == 0) return true;
    copy_cstr(g_message, sizeof(g_message), error_message(ret, false));
    return false;
}

static void finish_login()
{
    clear_passwords();
    // The message thread owns both painting and closing. Publish CLOSED only
    // after the kernel has cleared the persistent login sheet, so the main
    // thread cannot exit the process while a drawing syscall is still running.
    __atomic_store_n(&g_login_state, LOGIN_CLOSING, __ATOMIC_RELEASE);
    xapi_CloseWindow(g_handle);
    g_handle = 0;
    __atomic_store_n(&g_login_state, LOGIN_CLOSED, __ATOMIC_RELEASE);
}

static void handle_oobe_key(UINT64 ch)
{
    if (ch == XKEY_TAB)
    {
        g_focus = (g_focus + 1) % 3;
        g_message[0] = '\0';
    }
    else if (ch == '\n' || ch == XKEY_ENTER)
    {
        if (submit_oobe())
        {
            finish_login();
            return;
        }
    }
    else if (ch == '\b' || ch == XKEY_BACKSPACE)
    {
        if (g_focus == 0) backspace_char(g_username);
        else if (g_focus == 1) backspace_char(g_password);
        else backspace_char(g_confirm);
        g_message[0] = '\0';
    }
    else if (ch >= 32 && ch < 127)
    {
        if (g_focus == 0)
        {
            if (username_char_ok((char)ch)) append_char(g_username, sizeof(g_username), (char)ch);
            else
            {
                copy_cstr(g_message, sizeof(g_message),
                          login_tr("用户名只能使用英文、数字、空格、下划线和短横线。",
                                   "Usernames can only use letters, numbers, spaces, underscores, and hyphens."));
            }
        }
        else if (g_focus == 1) append_char(g_password, sizeof(g_password), (char)ch);
        else append_char(g_confirm, sizeof(g_confirm), (char)ch);
        if (g_message[0] != '\0' && g_focus != 0) g_message[0] = '\0';
    }
    redraw_oobe_dynamic();
}

static void handle_login_key(UINT64 ch)
{
    if (ch == '\n' || ch == XKEY_ENTER)
    {
        if (submit_login())
        {
            finish_login();
            return;
        }
    }
    else if (ch == '\b' || ch == XKEY_BACKSPACE)
    {
        backspace_char(g_password);
        g_message[0] = '\0';
    }
    else if (ch >= 32 && ch < 127)
    {
        append_char(g_password, sizeof(g_password), (char)ch);
        g_message[0] = '\0';
    }
    redraw_login_dynamic();
}

static void login_MessagePrcor(UINT64 Type, UINT64 hData, UINT64 lData)
{
    // Queued input may arrive after authentication has already closed the UI.
    if (__atomic_load_n(&g_login_state, __ATOMIC_ACQUIRE) != LOGIN_ACTIVE) return;

    if (Type == MSG_CHAR || Type == MSG_SPCHAR)
    {
        if (g_oobe) handle_oobe_key(lData);
        else handle_login_key(lData);
        return;
    }

    if (Type == MSG_LBUTTON)
    {
        int x = (int)hData;
        int y = (int)lData;
        if (g_oobe)
        {
            if (inside_rect(x, y, OOBE_INPUT_RECTS[0]))
            {
                g_focus = 0;
                redraw_oobe_dynamic();
                return;
            }
            else if (inside_rect(x, y, OOBE_INPUT_RECTS[1]))
            {
                g_focus = 1;
                redraw_oobe_dynamic();
                return;
            }
            else if (inside_rect(x, y, OOBE_INPUT_RECTS[2]))
            {
                g_focus = 2;
                redraw_oobe_dynamic();
                return;
            }
            else if (inside_rect(x, y, OOBE_SUBMIT_RECT))
            {
                if (submit_oobe())
                {
                    finish_login();
                    return;
                }
            }
            redraw_oobe_dynamic();
            return;
        }

        Rect user_row = {64, 124, (int)g_width - 128, 29};
        if (inside_rect(x, y, user_row) && g_user_count > 1)
        {
            g_selected_user = (g_selected_user + 1) % g_user_count;
            memset(g_password, 0, sizeof(g_password));
            g_message[0] = '\0';
            draw_login();
            return;
        }
        if (inside_rect(x, y, login_submit_rect()))
        {
            if (submit_login())
            {
                finish_login();
                return;
            }
            draw_login();
        }
    }
}

static int login_main_impl(int argc, char *argv[], char *envp[])
{
    (void)argc;
    (void)argv;
    (void)envp;

    g_language = xj380_read_language();

    XWINDOW window;
    memset(&window, 0, sizeof(window));
    window.title = login_tr("登录", "Sign in");
    window.sets = XWIN_LOGIN;
    xapi_CreateWindow(&g_handle, &window);
    if (g_handle == 0) return 1;

    xapi_GetWindowSize(g_handle, &g_width, &g_height);
    layout_login_form();

    INT64 oobe = (INT64)xapi_UserOobeRequired();
    g_oobe = oobe == 1;
    if (oobe < 0)
    {
        copy_cstr(g_message, sizeof(g_message),
                  login_tr("无法读取或升级账户数据，请检查磁盘；不会重新创建账户。",
                           "Cannot read or upgrade accounts. Check the disk; existing accounts are preserved."));
    }
    if (g_oobe)
    {
        draw_oobe();
    }
    else
    {
        if (oobe >= 0) g_user_count = xapi_UserList(g_users, 128);
        if ((INT64)g_user_count < 0)
        {
            copy_cstr(g_message, sizeof(g_message), error_message((INT64)g_user_count, false));
            g_user_count = 0;
        }
        draw_login();
    }

    // Finish initialization and the first frame before input can start drawing.
    SetMsgPrcor(g_handle, login_MessagePrcor);

    while (__atomic_load_n(&g_login_state, __ATOMIC_ACQUIRE) != LOGIN_CLOSED)
    {
        xapi_Sleep(30);
    }

    return 0;
}

extern "C" int login_main_cpp(int argc, char *argv[], char *envp[]) asm("_Z4mainiPPcS0_");
extern "C" int login_main_cpp(int argc, char *argv[], char *envp[])
{
    return login_main_impl(argc, argv, envp);
}
