#include <graphics/permissions.h>
#include <graphics/ime.h>
#include <graphics/text_layout.h>
#include <user/permissions.h>
#include <user/settings.h>
#include <fs/vfs/vfs.h>
#include <ime_utf8.h>
#include <proto.hpp>
#include <ps2/mouse.h>
#include <stdio.h>
#include <xapi_json.h>

SHEET *permission_ct_sheet_img;
static uint64_t displayed_token;
static int panel_x, panel_y, panel_w, button_y, button_height;
static bool armed;
static int pressed_button;
extern mouse_dec ms_dec;
extern SHEET *mouse_ct_sheet_img;
static int dialog_language;
static int text_size = 14, row_height = 30;

static const char *tr(const char *zh, const char *en)
{
    return dialog_language == XJ380_LANGUAGE_EN_US ? en : zh;
}

static int read_language()
{
    // The approving user's preference belongs to the session, not to an old
    // application's owner. Copy its name under the permission lock; all VFS,
    // allocation and parsing happen after that short snapshot has completed.
    char username[64], path[128];
    if (!permissions_session_name(username, sizeof(username)) || strchr(username, '/') ||
        strchr(username, '\\') || !strcmp(username, ".") || !strcmp(username, ".."))
        return XJ380_LANGUAGE_ZH_CN;
    snprintf(path, sizeof(path), "/users/%s/settings.json", username);
    vfs_node_t node = vfs_open(path);
    if (!node) return XJ380_LANGUAGE_ZH_CN;
    size_t size = node->size;
    if (!size || size > 65535 || (node->type & (file_dir | file_block | file_stream | file_pipe | file_socket)))
    {
        vfs_close(node);
        return XJ380_LANGUAGE_ZH_CN;
    }
    char *json = (char *)malloc(size + 1);
    size_t got = json ? vfs_read(node, json, 0, size) : 0;
    vfs_close(node);
    if (!json) return XJ380_LANGUAGE_ZH_CN;
    json[size] = 0;
    bool valid = got == size && strlen(json) == size;
    // The shared JSON parser is recursive. Bound nesting before parsing a
    // user-writable preference file on the graphics worker's kernel stack.
    int depth = 0;
    bool quoted = false, escaped = false;
    for (size_t i = 0; valid && i < size; ++i)
    {
        char c = json[i];
        if (quoted)
        {
            if (escaped) escaped = false;
            else if (c == '\\') escaped = true;
            else if (c == '"') quoted = false;
        }
        else if (c == '"') quoted = true;
        else if (c == '{' || c == '[') valid = ++depth <= 24;
        else if (c == '}' || c == ']') valid = --depth >= 0;
    }
    int language = XJ380_LANGUAGE_ZH_CN;
    xapi_JsonDocument document = {};
    if (valid && !depth && !quoted && xapi_parseJson(json, &document) == XAPI_JSON_PARSE_OK &&
        document.root && document.root->type == XAPI_JSON_VALUE_OBJECT)
    {
        xapi_JsonValue *value = xapi_jsonObjectGet(document.root, "language");
        if (value && value->type == XAPI_JSON_VALUE_NUMBER && value->as.numberValue == XJ380_LANGUAGE_EN_US)
            language = XJ380_LANGUAGE_EN_US;
    }
    xapi_freeJsonDocument(&document);
    free(json);
    return language;
}

bool graphics_permissions_active()
{
    return __atomic_load_n(&displayed_token, __ATOMIC_ACQUIRE) != 0;
}

static const char *type_name(UserType type)
{
    static const char *zh[] = {"超级用户", "系统", "管理员", "访客", "自定义"};
    static const char *en[] = {"Root", "System", "Admin", "Visitor", "Custom"};
    if (type < XUT_Root || type > XUT_Custom) return tr("无效", "Invalid");
    return dialog_language == XJ380_LANGUAGE_EN_US ? en[type] : zh[type];
}

static void sanitize(char *out, size_t capacity, const char *value)
{
    // Keep metadata from inserting control characters into the trusted prompt.
    size_t length = strlen(value), used = 0;
    for (size_t i = 0; i < length;)
    {
        size_t n = ime_utf8_scalar_bytes(value + i, length - i);
        if (!n || (unsigned char)value[i] < 32 || value[i] == 0x7f)
        {
            if (used + 1 >= capacity) break;
            out[used++] = '?';
            ++i;
        }
        else
        {
            if (used + n >= capacity) break;
            memcpy(out + used, value + i, n);
            used += n;
            i += n;
        }
    }
    out[used] = 0;
}

static size_t fitting_prefix(const char *value, int width, int size)
{
    uint16_t boundaries[512];
    size_t count = 1, bytes = 0;
    boundaries[0] = 0;
    while (value[bytes] && count < 512)
    {
        bytes += ime_utf8_scalar_bytes(value + bytes, strlen(value + bytes));
        boundaries[count++] = (uint16_t)bytes;
    }
    char candidate[512];
    size_t low = 0, high = count;
    while (low + 1 < high)
    {
        size_t middle = (low + high) / 2;
        memcpy(candidate, value, boundaries[middle]);
        candidate[boundaries[middle]] = 0;
        if (text_advance(candidate, size) <= width) low = middle;
        else high = middle;
    }
    return boundaries[low];
}

static void text(int x, int y, const char *value, int width = 0, bool center = false, bool tail = false,
                 int size = 0, int height = 0)
{
    char safe[512], fitted[512];
    sanitize(safe, sizeof(safe), value);
    if (!size) size = text_size;
    if (!height) height = row_height;
    if (!width) width = panel_x + panel_w - 20 - x;
    if (text_advance(safe, size) > width)
    {
        if (tail)
        {
            const char *suffix = safe;
            do
            {
                suffix += ime_utf8_scalar_bytes(suffix, strlen(suffix));
                snprintf(fitted, sizeof(fitted), "...%s", suffix);
            } while (*suffix && text_advance(fitted, size) > width);
        }
        else
        {
            size_t bytes = fitting_prefix(safe, width - text_advance("...", size), size);
            memcpy(fitted, safe, bytes);
            memcpy(fitted + bytes, "...", 4);
        }
    }
    else strcpy(fitted, safe);
    text_draw_in_rect(permission_ct_sheet_img, fitted, {235, 240, 248, 255},
                      x, y, width, height, size, false, center);
}

static void path_text(int y, const char *label, const char *path)
{
    char value[512], safe[512], first[512];
    snprintf(value, sizeof(value), "%s %s", label, path);
    sanitize(safe, sizeof(safe), value);
    int width = panel_w - 40;
    size_t bytes = fitting_prefix(safe, width, text_size);
    memcpy(first, safe, bytes);
    first[bytes] = 0;
    text(panel_x + 20, y, first);
    if (safe[bytes]) text(panel_x + 20, y + row_height, safe + bytes, width, false, true);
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
    graphics_input_reset();
    size_t bytes = (size_t)sht_img->scrx * sht_img->scry * sizeof(SHEET_BUFFER);
    memset(permission_ct_sheet_img->buffer, 0, bytes);
    if (pending)
    {
        dialog_language = read_language();
        // Grow content bands and hit regions with the larger UI font. Retain
        // a readable compact layout for the minimum 480x440 display.
        bool regular = sht_img->scrx >= 640 && sht_img->scry >= 650;
        bool medium = !regular && sht_img->scrx >= 640 && sht_img->scry >= 570;
        text_size = regular ? 14 : medium ? 12 : 10;
        row_height = regular ? 30 : medium ? 26 : 20;
        button_height = regular ? 46 : medium ? 42 : 34;
        int metadata_top = regular ? 64 : medium ? 54 : 44;
        int permission_top = metadata_top + 8 * row_height + 10;
        int button_top = permission_top + 7 * row_height + (regular ? 20 : medium ? 16 : 12);
        int panel_height = button_top + button_height + 20;
        panel_w = sht_img->scrx > 992 ? 960 : sht_img->scrx - 32;
        panel_x = (sht_img->scrx - panel_w) / 2;
        panel_y = (sht_img->scry - panel_height) / 2;
        button_y = panel_y + button_top;
        draw_rect(sht_img, permission_ct_sheet_img, 0, 0, sht_img->scrx - 1, sht_img->scry - 1,
                  {8, 12, 24, 180});
        draw_rect(sht_img, permission_ct_sheet_img, panel_x, panel_y, panel_x + panel_w, panel_y + panel_height,
                  {28, 36, 54, 255});
        text(panel_x + 20, panel_y + 12, tr("XJ380 - 权限申请", "XJ380 - Permission approval"),
             0, false, false, text_size + 4, row_height + 8);
        char line[512];
        snprintf(line, sizeof(line), tr("程序：%s", "Program: %s"), prompt.name);
        text(panel_x + 20, panel_y + metadata_top, line);
        snprintf(line, sizeof(line), "PID: %llu   PPID: %llu   TID: %llu",
                 (unsigned long long)prompt.pid, (unsigned long long)prompt.ppid, (unsigned long long)prompt.tid);
        text(panel_x + 20, panel_y + metadata_top + row_height, line);
        snprintf(line, sizeof(line), tr("所属用户：%s", "Owner: %s"), prompt.user);
        text(panel_x + 20, panel_y + metadata_top + 2 * row_height, line);
        snprintf(line, sizeof(line), tr("当前类别：%s   目标类别：%s", "Current: %s   Target: %s"),
                 type_name(prompt.current_type), type_name(prompt.target_type));
        text(panel_x + 20, panel_y + metadata_top + 3 * row_height, line);
        path_text(panel_y + metadata_top + 4 * row_height, tr("可执行文件：", "Executable:"), prompt.path);
        if (prompt.resource[0])
            path_text(panel_y + metadata_top + 6 * row_height,
                      tr("请求的文件或目录：", "Requested file / directory:"), prompt.resource);
        if (prompt.special_id)
        {
            const char *description = prompt.special_id == XSPT_ReadPicture ?
                tr("列出和读取你的相册", "List and read your pictures") :
                prompt.special_id == XSPT_WritePicture ? tr("创建和写入你的相册", "Create and write your pictures") :
                tr("删除你的相册内容", "Delete your pictures");
            snprintf(line, sizeof(line), tr("特殊权限 #%llu：%s", "Special permission #%llu: %s"),
                     (unsigned long long)prompt.special_id, description);
            text(panel_x + 20, panel_y + permission_top, line);
            int explanation_y = panel_y + permission_top + row_height + 20;
            text(panel_x + 20, explanation_y,
                 tr("此选择将按用户和可执行文件保存。", "Your choice is remembered for this user and executable."));
            text(panel_x + 20, explanation_y + row_height + 4,
                 tr("批准和拒绝均会用于今后的启动。", "Approval and denial both apply to future launches."));
            text(panel_x + 20, explanation_y + 2 * (row_height + 4),
                 tr("不包含其他用户的相册。", "Other users' albums are never included."));
            text(panel_x + 20, explanation_y + 3 * (row_height + 4),
                 tr("普通文件权限不能覆盖此决定。", "Ordinary file grants cannot override this decision."));
        }
        else
        {
            static const char *zh[] = {"R  读取程序目录", "W  写入程序目录", "CS 修改自己的设置",
                "NV 访问其他目录", "SV 浏览系统目录", "SR 读取系统文件", "SW 写入系统文件"};
            static const char *en[] = {"R  Read program directory", "W  Write program directory",
                "CS Modify own settings", "NV Access other directories", "SV List system directories",
                "SR Read system files", "SW Write system files"};
            for (unsigned i = 0; i < 7; ++i)
            {
                uint8_t bit = XPERM_R >> i;
                snprintf(line, sizeof(line), "%s  [%c -> %c] %s", tr(zh[i], en[i]),
                         prompt.current & bit ? 'Y' : 'N', (prompt.current | prompt.asking) & bit ? 'Y' : 'N',
                         prompt.asking & bit ? tr("正在申请", "REQUESTING") : "");
                text(panel_x + 20, panel_y + permission_top + i * row_height, line);
            }
        }
        draw_rect(sht_img, permission_ct_sheet_img, panel_x + 20, button_y, panel_x + panel_w / 2 - 10,
                  button_y + button_height, {45, 112, 76, 255});
        draw_rect(sht_img, permission_ct_sheet_img, panel_x + panel_w / 2 + 10, button_y,
                  panel_x + panel_w - 20, button_y + button_height, {132, 57, 64, 255});
        text(panel_x + 20, button_y, tr("批准", "Approve"), panel_w / 2 - 30,
             true, false, text_size, button_height);
        text(panel_x + panel_w / 2 + 10, button_y, tr("拒绝", "Deny"), panel_w / 2 - 30,
             true, false, text_size, button_height);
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
    int button = y >= button_y && y <= button_y + button_height ?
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
