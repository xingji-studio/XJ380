#include <x3api.h>
#include <xlaunch.h>
#include <xpermissions.h>
#include <errno.h>
#include <fcntl.h>
#include <krlibc.h>
#include <unistd.h>
#include <xj380_i18n.h>
#include <ime_utf8.h>

static const char *DEFAULT_DESKTOP_BACKGROUND = "/system/resources/image/background2.png";
static const char *FALLBACK_DESKTOP_BACKGROUND = "/system/resources/image/background3.png";

static HDLE   g_desktop_handle = 0;
static UINT64 g_screen_width    = 0;
static UINT64 g_screen_height   = 0;
static bool   g_needs_redraw    = false;
static bool   g_widgets_dirty   = false;
static bool   g_context_menu_open = false;
static int    g_desktop_language = XJ380_LANGUAGE_ZH_CN;
static char   g_desktop_background_path[256];
static bool   g_desktop_settings_snapshot_valid = false;

static DirNode g_entries[256];
static UINT32  g_entry_count = 0;

static const int ICON_CELL_W = 110;
static const int ICON_CELL_H = 110;
static const int ICON_SIZE   = 74;
static const int ICON_DRAG_THRESHOLD = 5;
static const int MAX_DESKTOP_ICONS = 258;

struct DesktopIconPosition
{
    char name[256];
    int  slot;
};

struct DesktopIconSettings
{
    UINT32 magic;
    UINT32 version;
    UINT32 count;
    DesktopIconPosition positions[MAX_DESKTOP_ICONS];
};

static const UINT32 DESKTOP_ICON_MAGIC = 0x49434f4e;
static const UINT32 DESKTOP_ICON_VERSION = 1;
static const char *SYSTEM_ICON_KEY = ":system:";
static const char *TRASH_ICON_KEY = ":trash:";

static DesktopIconSettings g_icon_settings;
static int  g_icon_slots[MAX_DESKTOP_ICONS];
static int  g_icon_count = 0;
static int  g_drag_icon = -1;
static int  g_drag_start_x = 0;
static int  g_drag_start_y = 0;
static int  g_drag_origin_slot = 0;
static int  g_drag_preview_slot = 0;
static bool g_icon_settings_loaded = false;
static bool g_dragging_icon = false;
static bool g_icon_drag_moved = false;
static int  g_last_click_icon = -1;
static UINT64 g_last_click_ns = 0;
static UINT64 g_double_click_ns = XJ380_MOUSE_DOUBLE_CLICK_DEFAULT_MS * 1000000ULL;

static const UINT32 WIDGET_GLASS       = 0x12324ae8;
static const UINT32 WIDGET_GLASS_SOFT  = 0x1d4c69dd;
static const UINT32 WIDGET_BLUE        = 0x0f6cbfff;
static const UINT32 WIDGET_BLUE_SOFT   = 0x9fd2ffff;
static const UINT32 WIDGET_WHITE       = 0xffffffff;
static const UINT32 WIDGET_TEXT_DIM    = 0xd7e9f7ff;
static const UINT32 WIDGET_TEXT_MUTED  = 0xa9c5ddff;
static const UINT32 WIDGET_SHADOW      = 0x00000055;

enum DesktopWidgetFlags
{
    DESKTOP_WIDGET_CLOCK  = 1 << 0,
    DESKTOP_WIDGET_SYSTEM = 1 << 1,
    DESKTOP_WIDGET_APPS   = 1 << 2,
    DESKTOP_WIDGET_NOTE   = 1 << 3,
};

enum DesktopWidgetCommand
{
    DESKTOP_CMD_TOGGLE_WIDGETS = 9101,
    DESKTOP_CMD_NEXT_WIDGET_LAYOUT,
    DESKTOP_CMD_REFRESH_WIDGETS,
};

struct DesktopWidgetSettings
{
    UINT32 magic;
    UINT32 version;
    UINT32 enabled_flags;
    UINT32 layout;
    char   note[160];
};

static const UINT32 DESKTOP_WIDGET_MAGIC = 0x574a5833; // WJX3
static const UINT32 DESKTOP_WIDGET_VERSION = 1;
static const UINT32 DESKTOP_WIDGET_ALL =
    DESKTOP_WIDGET_CLOCK | DESKTOP_WIDGET_SYSTEM | DESKTOP_WIDGET_APPS | DESKTOP_WIDGET_NOTE;

static DesktopWidgetSettings g_widget_settings;
static int g_widget_area_x1 = 0;
static int g_widget_area_y1 = 0;
static int g_widget_area_x2 = 0;
static int g_widget_area_y2 = 0;
static int g_last_widget_min = -1;
static int g_context_menu_x = 0;
static int g_context_menu_y = 0;

typedef SettingsDataFileFormat DesktopSettings;

static void redraw_desktop();
static const char *desktop_icon_key(int index);
static void set_saved_icon_slot(const char *key, int slot);
static void load_desktop_settings(DesktopSettings *settings);

static void load_mouse_settings()
{
    UINT64 timeout = xj380_read_setting_number("mouse_double_click", XJ380_MOUSE_DOUBLE_CLICK_DEFAULT_MS);
    if (timeout < XJ380_MOUSE_DOUBLE_CLICK_MIN_MS) timeout = XJ380_MOUSE_DOUBLE_CLICK_MIN_MS;
    if (timeout > XJ380_MOUSE_DOUBLE_CLICK_MAX_MS) timeout = XJ380_MOUSE_DOUBLE_CLICK_MAX_MS;
    __atomic_store_n(&g_double_click_ns, timeout * 1000000ULL, __ATOMIC_RELEASE);
}

static void copy_cstr(char *dst, size_t dst_size, const char *src)
{
    if (dst == NULL || dst_size == 0) return;
    memset(dst, 0, dst_size);
    if (src == NULL) return;
    strncpy(dst, src, dst_size - 1);
}

static void update_desktop_settings_snapshot(const DesktopSettings *settings)
{
    if (settings == NULL) return;
    copy_cstr(g_desktop_background_path, sizeof(g_desktop_background_path), settings->BackgroundFilePath);
    g_desktop_language = settings->Language;
    g_desktop_settings_snapshot_valid = true;
}

static void poll_desktop_settings()
{
    DesktopSettings settings;
    load_desktop_settings(&settings);
    if (!g_desktop_settings_snapshot_valid ||
        strcmp(g_desktop_background_path, settings.BackgroundFilePath) != 0 ||
        g_desktop_language != settings.Language)
    {
        g_needs_redraw = true;
    }
}

static void path_join(char *out, size_t out_size, const char *base, const char *name)
{
    if (out == NULL || out_size == 0) return;
    memset(out, 0, out_size);
    if (base == NULL) return;
    strncpy(out, base, out_size - 1);
    size_t used = strlen(out);
    if (used + 1 < out_size && used > 0 && out[used - 1] != '/')
    {
        out[used++] = '/';
        out[used] = '\0';
    }
    if (name != NULL && used + 1 < out_size)
    {
        size_t copy_len = strlen(name);
        if (copy_len > out_size - used - 1) copy_len = out_size - used - 1;
        memcpy(out + used, name, copy_len);
        out[used + copy_len] = '\0';
    }
}

static void set_default_desktop_settings(DesktopSettings *settings)
{
    if (settings == NULL) return;
    memset(settings, 0, sizeof(DesktopSettings));
    strcpy(settings->BackgroundFilePath, DEFAULT_DESKTOP_BACKGROUND);
    settings->ClockHourOffset = 8;
    settings->Language = XJ380_LANGUAGE_ZH_CN;
}

static char *read_desktop_settings_file(const char *path, size_t *length_out)
{
    if (path == NULL || length_out == NULL) return NULL;
    *length_out = 0;

    int fd = open(path, O_RDONLY, 0);
    if (fd < 0) return NULL;

    const size_t capacity = 65535;
    char *buffer = (char *)malloc(capacity + 1);
    if (buffer == NULL)
    {
        close(fd);
        return NULL;
    }

    size_t length = 0;
    while (length < capacity)
    {
        ssize_t got = read(fd, buffer + length, capacity - length);
        if (got <= 0) break;
        length += (size_t)got;
    }
    close(fd);
    buffer[length] = '\0';
    *length_out = length;
    return buffer;
}

static bool load_legacy_desktop_settings(const UserInfo *user, DesktopSettings *settings)
{
    if (user == NULL || settings == NULL || user->name[0] == '\0') return false;

    char path[256];
    snprintf(path, sizeof(path), "/users/%s/settings.dat", user->name);
    // Login handles persistent migration. A display-only fallback must neither
    // request extra permissions nor save/delete settings behind the reader.
    if (xapi_QueryFileAccess(path, XFA_READ) != 0) return false;
    size_t legacy_length = 0;
    char *legacy_buffer = read_desktop_settings_file(path, &legacy_length);
    if (legacy_buffer == NULL)
    {
        return false;
    }

    DesktopSettings legacy;
    memset(&legacy, 0, sizeof(legacy));
    size_t copy_size = legacy_length < sizeof(legacy) ? legacy_length : sizeof(legacy);
    if (copy_size > 0) memcpy(&legacy, legacy_buffer, copy_size);
    free(legacy_buffer);
    legacy.BackgroundFilePath[sizeof(legacy.BackgroundFilePath) - 1] = '\0';
    if (legacy.BackgroundFilePath[0] != '\0')
        copy_cstr(settings->BackgroundFilePath, sizeof(settings->BackgroundFilePath), legacy.BackgroundFilePath);
    if (copy_size >= sizeof(legacy))
    {
        settings->ClockHourOffset = legacy.ClockHourOffset;
        settings->Language = xj380_normalize_language(legacy.Language);
    }
    return true;
}

static void load_desktop_settings(DesktopSettings *settings)
{
    if (settings == NULL) return;
    set_default_desktop_settings(settings);

    UserInfo user;
    memset(&user, 0, sizeof(user));
    xapi_GetCurrentUser(&user);
    if (user.name[0] == '\0') return;

    char path[256];
    memset(path, 0, sizeof(path));
    snprintf(path, sizeof(path), "/users/%s/settings.json", user.name);

    size_t json_length = 0;
    char *json_text = read_desktop_settings_file(path, &json_length);
    if (json_text == NULL || json_length == 0 || json_length > 65535)
    {
        if (json_text != NULL) free(json_text);
        load_legacy_desktop_settings(&user, settings);
        return;
    }

    XJsonDocument document;
    memset(&document, 0, sizeof(document));
    if (xapi_parseJson(json_text, &document) != XAPI_JSON_PARSE_OK || document.root == NULL ||
        document.root->type != XAPI_JSON_VALUE_OBJECT)
    {
        free(json_text);
        xapi_freeJsonDocument(&document);
        load_legacy_desktop_settings(&user, settings);
        return;
    }
    XJsonValue *background = xapi_jsonObjectGet(document.root, "background");
    if (background != NULL && background->type == XAPI_JSON_VALUE_STRING && background->as.stringValue != NULL)
        copy_cstr(settings->BackgroundFilePath, sizeof(settings->BackgroundFilePath), background->as.stringValue);
    XJsonValue *timezone = xapi_jsonObjectGet(document.root, "timezone");
    if (timezone != NULL && timezone->type == XAPI_JSON_VALUE_NUMBER)
        settings->ClockHourOffset = (int)timezone->as.numberValue;
    XJsonValue *language = xapi_jsonObjectGet(document.root, "language");
    if (language != NULL && language->type == XAPI_JSON_VALUE_NUMBER)
        settings->Language = xj380_language_from_number(&language->as.numberValue);
    xapi_freeJsonDocument(&document);
    free(json_text);

    // Persistent legacy cleanup belongs to authenticated login initialization.
}

static void current_user_base_path(char *path, size_t path_size)
{
    UserInfo user;
    memset(&user, 0, sizeof(user));
    xapi_GetCurrentUser(&user);
    if (user.name[0] == '\0')
    {
        copy_cstr(path, path_size, "/users/Root");
        return;
    }

    memset(path, 0, path_size);
    snprintf(path, path_size, "/users/%s", user.name);
}

static void current_widget_settings_path(char *path, size_t path_size)
{
    char base[256];
    current_user_base_path(base, sizeof(base));
    path_join(path, path_size, base, "desktop_widgets.dat");
}

static void current_icon_settings_path(char *path, size_t path_size)
{
    char base[256];
    current_user_base_path(base, sizeof(base));
    path_join(path, path_size, base, "desktop_icons.dat");
}

static void load_icon_settings()
{
    if (g_icon_settings_loaded) return;
    g_icon_settings_loaded = true;
    memset(&g_icon_settings, 0, sizeof(g_icon_settings));
    g_icon_settings.magic = DESKTOP_ICON_MAGIC;
    g_icon_settings.version = DESKTOP_ICON_VERSION;

    char path[256];
    current_icon_settings_path(path, sizeof(path));
    XFILE *file = xapi_OpenFile(path);
    if (file == NULL || file->buffer == NULL)
    {
        if (file != NULL) xapi_CloseFile(file);
        return;
    }

    const size_t header_size = sizeof(g_icon_settings.magic) + sizeof(g_icon_settings.version) +
                               sizeof(g_icon_settings.count);
    if (file->length >= header_size)
    {
        memcpy(&g_icon_settings, file->buffer, header_size);
        size_t settings_size = header_size + (size_t)g_icon_settings.count * sizeof(DesktopIconPosition);
        if (g_icon_settings.magic != DESKTOP_ICON_MAGIC || g_icon_settings.version != DESKTOP_ICON_VERSION ||
            g_icon_settings.count > MAX_DESKTOP_ICONS || file->length < settings_size)
        {
            memset(&g_icon_settings, 0, sizeof(g_icon_settings));
            g_icon_settings.magic = DESKTOP_ICON_MAGIC;
            g_icon_settings.version = DESKTOP_ICON_VERSION;
        }
        else if (g_icon_settings.count > 0)
        {
            memcpy(g_icon_settings.positions, (char *)file->buffer + header_size,
                   (size_t)g_icon_settings.count * sizeof(DesktopIconPosition));
            for (UINT32 i = 0; i < g_icon_settings.count; i++)
                g_icon_settings.positions[i].name[sizeof(g_icon_settings.positions[i].name) - 1] = '\0';
        }
    }
    xapi_CloseFile(file);
}

static void save_icon_layout()
{
    memset(&g_icon_settings, 0, sizeof(g_icon_settings));
    g_icon_settings.magic = DESKTOP_ICON_MAGIC;
    g_icon_settings.version = DESKTOP_ICON_VERSION;
    for (int icon = 0; icon < g_icon_count; icon++)
    {
        set_saved_icon_slot(desktop_icon_key(icon), g_icon_slots[icon]);
    }

    const size_t header_size = sizeof(g_icon_settings.magic) + sizeof(g_icon_settings.version) +
                               sizeof(g_icon_settings.count);
    size_t settings_size = header_size + (size_t)g_icon_settings.count * sizeof(DesktopIconPosition);
    char path[256];
    current_icon_settings_path(path, sizeof(path));
    xapi_DeleteFile(path);
    xapi_WriteFile(path, (char *)&g_icon_settings, settings_size, 0);
}

static void set_default_widget_settings(DesktopWidgetSettings *settings)
{
    if (settings == NULL) return;
    memset(settings, 0, sizeof(DesktopWidgetSettings));
    settings->magic = DESKTOP_WIDGET_MAGIC;
    settings->version = DESKTOP_WIDGET_VERSION;
    settings->enabled_flags = 0;
    settings->layout = 0;
    int language = xj380_read_language();
    strcpy(settings->note,
           (char *)xj380_tr_key_lang(language, "desktop.ui.welcome_to_xj380_right_click_the_desktop_to_change_widget_layout"));
}

static bool save_widget_settings()
{
    char path[256];
    current_widget_settings_path(path, sizeof(path));
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) return false;
    size_t position = 0;
    while (position < sizeof(g_widget_settings))
    {
        ssize_t wrote = write(fd, (char *)&g_widget_settings + position, sizeof(g_widget_settings) - position);
        if (wrote <= 0)
        {
            close(fd);
            return false;
        }
        position += (size_t)wrote;
    }
    return close(fd) == 0;
}

static bool load_widget_settings()
{
    set_default_widget_settings(&g_widget_settings);

    char path[256];
    current_widget_settings_path(path, sizeof(path));
    int fd = open(path, O_RDONLY);
    // A refused read must never trigger creation or overwrite unread data.
    if (fd < 0) return errno == ENOENT;

    DesktopWidgetSettings loaded = {};
    size_t copy_size = 0;
    while (copy_size < sizeof(loaded))
    {
        ssize_t got = read(fd, (char *)&loaded + copy_size, sizeof(loaded) - copy_size);
        if (got < 0)
        {
            close(fd);
            return false;
        }
        if (got == 0) break;
        copy_size += (size_t)got;
    }
    if (close(fd) != 0) return false;

    if (copy_size >= 16 && loaded.magic == DESKTOP_WIDGET_MAGIC)
    {
        loaded.note[sizeof(loaded.note) - 1] = '\0';
        g_widget_settings = loaded;
        g_widget_settings.enabled_flags &= DESKTOP_WIDGET_ALL;
        if (g_widget_settings.layout > 2) {
            g_widget_settings.layout = 0;
        }
    }
    return true;
}

static bool draw_background_image(const char *path)
{
    if (path == NULL || path[0] == '\0') return false;

    UINT32 image_width = 0;
    UINT32 image_height = 0;
    xapi_GetPicSize(&image_width, &image_height, (char *)path);
    if (image_width == 0 || image_height == 0) return false;

    xapi_DrawPicture(g_desktop_handle, 0, 0, (UINT32)g_screen_width, (UINT32)g_screen_height, (char *)path);
    return true;
}

static void draw_background(const char *preferred_path)
{
    if (draw_background_image(preferred_path)) return;
    if (preferred_path == NULL || strcmp(preferred_path, DEFAULT_DESKTOP_BACKGROUND) != 0)
    {
        if (draw_background_image(DEFAULT_DESKTOP_BACKGROUND)) return;
    }
    if (draw_background_image(FALLBACK_DESKTOP_BACKGROUND)) return;

    xapi_DrawRect(g_desktop_handle, 0, 0, (UINT32)g_screen_width - 1, (UINT32)g_screen_height - 1, 0x0f4c9aff, true);
}

static int desktop_rows()
{
    int rows = ((int)g_screen_height - 88) / ICON_CELL_H;
    return rows > 0 ? rows : 1;
}

static int desktop_columns()
{
    int columns = ((int)g_screen_width - 20) / ICON_CELL_W;
    return columns > 0 ? columns : 1;
}

static int desktop_slot_count()
{
    return desktop_rows() * desktop_columns();
}

static int icon_x(int index)
{
    return 20 + ICON_CELL_W * (index / desktop_rows());
}

static int icon_y(int index)
{
    int rows = desktop_rows();
    return 30 + (index - (index / rows) * rows) * ICON_CELL_H;
}

static int icon_image_x(int index)
{
    return icon_x(index) + (ICON_CELL_W - ICON_SIZE) / 2;
}

static void draw_centered_icon_text(const char *text, int index)
{
    const XTextStyle style = {XTEXT_FONT_UI, 11, XTEXT_SIZE_NATIVE, XTEXT_ANCHOR_REFERENCE,
                              XTEXT_REFERENCE_AUTO, 0};
    XTextMetrics metrics = {};
    if (xapi_GetTextMetrics(&style, text, &metrics) < 0) return;
    const int available = ICON_CELL_W - 4;
    char fitted[256];
    if (metrics.ink_right - metrics.ink_left > available)
    {
        size_t length = strlen(text);
        if (length > sizeof(fitted) - 4) length = sizeof(fitted) - 4;
        while (length && ((unsigned char)text[length] & 0xc0) == 0x80) --length;
        memcpy(fitted, text, length);
        while (true)
        {
            memcpy(fitted + length, "...", 4);
            if (xapi_GetTextMetrics(&style, fitted, &metrics) < 0) return;
            if (metrics.ink_right - metrics.ink_left <= available) break;
            if (!length) return;
            length = ime_utf8_previous(fitted, length);
        }
        text = fitted;
    }
    const int text_width = metrics.ink_right - metrics.ink_left;
    int x = icon_x(index) + (ICON_CELL_W - text_width) / 2;
    int y = icon_y(index) + ICON_SIZE + 1;
    // Keep the shadow and label inside their own icon cell, including at the
    // screen edges. The calibrated reference y and icon layout stay unchanged.
    const XTextRect clip = {icon_x(index) + 2, icon_y(index), available, ICON_CELL_H};
    xapi_DrawTextEx(g_desktop_handle, x, y + 1, text, &style, 0x000000ff, &clip);
    xapi_DrawTextEx(g_desktop_handle, x, y, text, &style, 0xffffffff, &clip);
}

static void draw_desktop_icon(const char *label, const char *icon_path, int index)
{
    int x = icon_image_x(index);
    int y = icon_y(index);
    xapi_DrawPicture(g_desktop_handle, x, y, ICON_SIZE, ICON_SIZE, (char *)icon_path);
    draw_centered_icon_text(label, index);
}

static void draw_drag_selection_box()
{
    if (!g_dragging_icon || !g_icon_drag_moved) return;

    int x1 = icon_x(g_drag_preview_slot);
    int y1 = icon_y(g_drag_preview_slot);
    int x2 = x1 + ICON_CELL_W - 1;
    int y2 = y1 + ICON_CELL_H - 1;
    xapi_DrawRect(g_desktop_handle, x1, y1, x2, y2, 0x3a8de833, true);
    xapi_DrawRect(g_desktop_handle, x1, y1, x2, y2, WIDGET_BLUE_SOFT, false);
}

static const char *desktop_icon_key(int index)
{
    if (index == 0) return SYSTEM_ICON_KEY;
    if (index == 1) return TRASH_ICON_KEY;
    if (index >= 2 && index - 2 < (int)g_entry_count) return g_entries[index - 2].filename;
    return NULL;
}

static int saved_icon_slot(const char *key, int fallback)
{
    if (key == NULL) return fallback;
    for (UINT32 i = 0; i < g_icon_settings.count; i++)
    {
        if (strcmp(g_icon_settings.positions[i].name, key) == 0) return g_icon_settings.positions[i].slot;
    }
    return fallback;
}

static void set_saved_icon_slot(const char *key, int slot)
{
    if (key == NULL) return;
    for (UINT32 i = 0; i < g_icon_settings.count; i++)
    {
        if (strcmp(g_icon_settings.positions[i].name, key) == 0)
        {
            g_icon_settings.positions[i].slot = slot;
            return;
        }
    }
    if (g_icon_settings.count >= MAX_DESKTOP_ICONS) return;

    DesktopIconPosition *position = &g_icon_settings.positions[g_icon_settings.count++];
    memset(position, 0, sizeof(*position));
    copy_cstr(position->name, sizeof(position->name), key);
    position->slot = slot;
}

static bool icon_slot_used_before(int icon, int slot)
{
    for (int i = 0; i < icon; i++)
    {
        if (g_icon_slots[i] == slot) return true;
    }
    return false;
}

static void arrange_icon_slots()
{
    int slot_count = desktop_slot_count();
    for (int icon = 0; icon < g_icon_count; icon++)
    {
        int slot = saved_icon_slot(desktop_icon_key(icon), icon);
        if (slot < 0 || slot >= slot_count || icon_slot_used_before(icon, slot))
        {
            slot = 0;
            while (slot < slot_count && icon_slot_used_before(icon, slot)) slot++;
            if (slot >= slot_count) slot = icon % slot_count;
        }
        g_icon_slots[icon] = slot;
    }
}

static int icon_at(int x, int y)
{
    for (int icon = g_icon_count - 1; icon >= 0; icon--)
    {
        int slot = g_icon_slots[icon];
        int bx = icon_x(slot);
        int by = icon_y(slot);
        if (x >= bx && x < bx + ICON_CELL_W && y >= by && y < by + ICON_CELL_H) return icon;
    }
    return -1;
}

static int nearest_icon_slot(int x, int y)
{
    int column = (x - 20) / ICON_CELL_W;
    int row = (y - 30) / ICON_CELL_H;
    if (column < 0) column = 0;
    if (row < 0) row = 0;
    if (column >= desktop_columns()) column = desktop_columns() - 1;
    if (row >= desktop_rows()) row = desktop_rows() - 1;
    return column * desktop_rows() + row;
}

static bool desktop_widgets_visible()
{
    return g_widget_settings.enabled_flags != 0;
}

static bool desktop_widget_enabled(UINT32 flag)
{
    return (g_widget_settings.enabled_flags & flag) != 0;
}

static int desktop_widget_panel_width()
{
    int width = (int)g_screen_width / 4;
    if (width < 260) width = 260;
    if (width > 360) width = 360;
    return width;
}

static int desktop_widget_left()
{
    int panel_w = desktop_widget_panel_width();
    if (g_widget_settings.layout == 1) return 22;
    if (g_widget_settings.layout == 2) return ((int)g_screen_width - panel_w) / 2;
    return (int)g_screen_width - panel_w - 24;
}

static void draw_widget_card(int x, int y, int w, int h, const char *title, const char *icon)
{
    xapi_DrawRect(g_desktop_handle, x + 4, y + 5, x + w + 4, y + h + 5, WIDGET_SHADOW, true);
    xapi_DrawRect(g_desktop_handle, x, y, x + w, y + h, WIDGET_GLASS, true);
    xapi_DrawRect(g_desktop_handle, x, y, x + w, y + 3, WIDGET_BLUE, true);
    xapi_DrawRect(g_desktop_handle, x + 14, y + 16, x + 43, y + 45, WIDGET_GLASS_SOFT, true);
    if (icon != NULL) xapi_DrawFA(g_desktop_handle, x + 22, y + 22, 15, (char *)icon);
    if (title != NULL) xapi_DrawTextTop(g_desktop_handle, x + 54, y + 14, (char *)title, 15, WIDGET_WHITE);
}

static void draw_widget_status_text(int x, int y, const char *name, const char *value)
{
    xapi_DrawTextTop(g_desktop_handle, x, y, (char *)name, 11, WIDGET_TEXT_MUTED);
    xapi_DrawTextTop(g_desktop_handle, x + 82, y, (char *)value, 11, WIDGET_WHITE);
}

static void format_memory_text(char *buffer, size_t size)
{
    if (buffer == NULL || size == 0) return;
    memset(buffer, 0, size);
    UINT64 memory_mib = xapi_GetMemorySize() / 1024;
    if (memory_mib >= 1024)
    {
        snprintf(buffer, size, "%llu GB", memory_mib / 1024);
    }
    else
    {
        snprintf(buffer, size, "%llu MB", memory_mib);
    }
}

static void draw_clock_widget(int x, int y, int w)
{
    TimeType tm;
    memset(&tm, 0, sizeof(tm));
    xapi_GetTimeX(&tm);

    draw_widget_card(x, y, w, 136, (char *)xj380_tr_key_lang(g_desktop_language, "desktop.ui.time"), "user");

    char time_text[24];
    char date_text[64];
    memset(time_text, 0, sizeof(time_text));
    memset(date_text, 0, sizeof(date_text));
    snprintf(time_text, sizeof(time_text), "%02d:%02d", tm.tm_hour % 24, tm.tm_min);
    snprintf(date_text, sizeof(date_text), xj380_tr_key_lang(g_desktop_language, "desktop.date.format"),
             (int)tm.tm_year, (int)tm.tm_mon, (int)tm.tm_mday);

    xapi_DrawTextTop(g_desktop_handle, x + 18, y + 54, time_text, 30, WIDGET_WHITE);
    xapi_DrawTextTop(g_desktop_handle, x + 20, y + 110, date_text, 11, WIDGET_TEXT_DIM);
}

static void draw_system_widget(int x, int y, int w)
{
    draw_widget_card(x, y, w, 132, (char *)xj380_tr_key_lang(g_desktop_language, "desktop.ui.system_status"), "gear");

    char memory_text[64];
    char resolution_text[64];
    char version_text[64];
    memset(memory_text, 0, sizeof(memory_text));
    memset(resolution_text, 0, sizeof(resolution_text));
    memset(version_text, 0, sizeof(version_text));

    format_memory_text(memory_text, sizeof(memory_text));
    snprintf(resolution_text, sizeof(resolution_text), "%llux%llu", g_screen_width, g_screen_height);
    xapi_GetSystemVersion(version_text);

    draw_widget_status_text(x + 20, y + 58, (char *)xj380_tr_key_lang(g_desktop_language, "desktop.ui.system"), version_text);
    draw_widget_status_text(x + 20, y + 82, (char *)xj380_tr_key_lang(g_desktop_language, "desktop.ui.memory"), memory_text);
    draw_widget_status_text(x + 20, y + 106, (char *)xj380_tr_key_lang(g_desktop_language, "desktop.ui.resolution"), resolution_text);
}

struct WidgetAppShortcut
{
    const char *title_zh;
    const char *title_en;
    const char *title_key;
    const char *path;
    const char *icon;
};

static const WidgetAppShortcut g_widget_apps[] = {
    {"文件", "Files", "desktop.shortcut.files", "/apps/system/fmanager/fmanager.elf", "folder-open"},
    {"终端", "Terminal", "desktop.shortcut.terminal", "/apps/system/shell/shell.elf", "file-lines"},
    {"设置", "Settings", "desktop.shortcut.settings", "/apps/system/ctrlmenu/ctrlmenu.elf", "gear"},
    {"文本", "Text", "desktop.shortcut.text", "/apps/builtin/texter/texter.elf", "markdown"},
};

static int widget_app_count()
{
    return (int)(sizeof(g_widget_apps) / sizeof(g_widget_apps[0]));
}

static void widget_app_rect(int widget_x, int widget_y, int index, int *x1, int *y1, int *x2, int *y2)
{
    int col = index % 2;
    int row = index / 2;
    int cell_w = 108;
    int cell_h = 54;
    *x1 = widget_x + 18 + col * (cell_w + 12);
    *y1 = widget_y + 56 + row * (cell_h + 10);
    *x2 = *x1 + cell_w;
    *y2 = *y1 + cell_h;
}

static void draw_apps_widget(int x, int y, int w)
{
    draw_widget_card(x, y, w, 176, (char *)xj380_tr_key_lang(g_desktop_language, "desktop.ui.quick_launch"), "folder-open");

    for (int i = 0; i < widget_app_count(); i++)
    {
        int x1, y1, x2, y2;
        widget_app_rect(x, y, i, &x1, &y1, &x2, &y2);
        xapi_DrawRect(g_desktop_handle, x1, y1, x2, y2, WIDGET_GLASS_SOFT, true);
        xapi_DrawRect(g_desktop_handle, x1, y1, x1 + 3, y2, WIDGET_BLUE_SOFT, true);
        xapi_DrawFA(g_desktop_handle, x1 + 14, y1 + 15, 16, (char *)g_widget_apps[i].icon);
        xapi_DrawTextTop(g_desktop_handle, x1 + 42, y1 + 16,
                      (char *)xj380_tr_key_lang(g_desktop_language, g_widget_apps[i].title_key), 12,
                      WIDGET_WHITE);
    }
}

static void draw_note_line(const char *line, int x, int y)
{
    if (line == NULL || line[0] == '\0') return;
    xapi_DrawTextTop(g_desktop_handle, x, y, (char *)line, 11, WIDGET_TEXT_DIM);
}

static void draw_note_widget(int x, int y, int w)
{
    draw_widget_card(x, y, w, 132, (char *)xj380_tr_key_lang(g_desktop_language, "desktop.ui.notes"), "file-lines");

    char line[96];
    int line_y = y + 56;
    const char *cursor = g_widget_settings.note;
    for (int row = 0; row < 3 && cursor != NULL && *cursor != '\0'; row++)
    {
        int len = 0;
        while (cursor[len] != '\0' && cursor[len] != '\n' && len + 1 < (int)sizeof(line))
        {
            line[len] = cursor[len];
            len++;
        }
        line[len] = '\0';
        draw_note_line(line, x + 20, line_y);
        line_y += 22;
        if (cursor[len] == '\n') cursor += len + 1;
        else cursor += len;
    }
}

static void draw_desktop_widgets()
{
    if (!desktop_widgets_visible())
    {
        g_widget_area_x1 = 0;
        g_widget_area_y1 = 0;
        g_widget_area_x2 = 0;
        g_widget_area_y2 = 0;
        return;
    }

    int x = desktop_widget_left();
    int y = 42;
    int w = desktop_widget_panel_width();
    int start_y = y;

    if (desktop_widget_enabled(DESKTOP_WIDGET_CLOCK))
    {
        draw_clock_widget(x, y, w);
        y += 150;
    }
    if (desktop_widget_enabled(DESKTOP_WIDGET_SYSTEM))
    {
        draw_system_widget(x, y, w);
        y += 146;
    }
    if (desktop_widget_enabled(DESKTOP_WIDGET_APPS))
    {
        draw_apps_widget(x, y, w);
        y += 190;
    }
    if (desktop_widget_enabled(DESKTOP_WIDGET_NOTE))
    {
        draw_note_widget(x, y, w);
        y += 146;
    }

    g_widget_area_x1 = x;
    g_widget_area_y1 = start_y;
    g_widget_area_x2 = x + w + 8;
    g_widget_area_y2 = y;
}

static const int DESKTOP_MENU_W = 188;
static const int DESKTOP_MENU_ITEM_H = 30;
static const int DESKTOP_MENU_COUNT = 3;

static void clamp_context_menu_position()
{
    if (g_context_menu_x + DESKTOP_MENU_W > (int)g_screen_width) {
        g_context_menu_x = (int)g_screen_width - DESKTOP_MENU_W - 2;
    }
    if (g_context_menu_y + DESKTOP_MENU_ITEM_H * DESKTOP_MENU_COUNT > (int)g_screen_height) {
        g_context_menu_y = (int)g_screen_height - DESKTOP_MENU_ITEM_H * DESKTOP_MENU_COUNT - 2;
    }
    if (g_context_menu_x < 0) g_context_menu_x = 0;
    if (g_context_menu_y < 24) g_context_menu_y = 24;
}

static void draw_context_menu()
{
    if (!g_context_menu_open) return;

    clamp_context_menu_position();
    int x = g_context_menu_x;
    int y = g_context_menu_y;
    int h = DESKTOP_MENU_ITEM_H * DESKTOP_MENU_COUNT;

    xapi_DrawRect(g_desktop_handle, x + 4, y + 4, x + DESKTOP_MENU_W + 4, y + h + 4, WIDGET_SHADOW, true);
    xapi_DrawRect(g_desktop_handle, x, y, x + DESKTOP_MENU_W, y + h, 0xf6fbffff, true);
    xapi_DrawRect(g_desktop_handle, x, y, x + DESKTOP_MENU_W, y + 2, WIDGET_BLUE, true);

    const char *labels[DESKTOP_MENU_COUNT] = {
        (char *)xj380_tr_key_lang(g_desktop_language, "desktop.ui.show_hide_widgets"),
        (char *)xj380_tr_key_lang(g_desktop_language, "desktop.ui.move_widgets"),
        (char *)xj380_tr_key_lang(g_desktop_language, "desktop.ui.refresh_desktop"),
    };
    for (int i = 0; i < DESKTOP_MENU_COUNT; i++)
    {
        int item_y = y + i * DESKTOP_MENU_ITEM_H;
        xapi_DrawTextTop(g_desktop_handle, x + 12, item_y + 6, (char *)labels[i], 11, 0x16283aff);
        if (i + 1 < DESKTOP_MENU_COUNT) {
            xapi_DrawRect(g_desktop_handle, x + 8, item_y + DESKTOP_MENU_ITEM_H - 1,
                          x + DESKTOP_MENU_W - 8, item_y + DESKTOP_MENU_ITEM_H - 1,
                          0xd5e3efff, true);
        }
    }
}

static void current_desktop_path(char *path, size_t path_size)
{
    UserInfo user;
    memset(&user, 0, sizeof(user));
    xapi_GetCurrentUser(&user);
    if (user.name[0] == '\0')
    {
        copy_cstr(path, path_size, "/users/Root/desktop");
        return;
    }

    memset(path, 0, path_size);
    snprintf(path, path_size, "/users/%s/desktop", user.name);
}

static void draw_desktop_icons()
{
    char desktop_path[256];
    current_desktop_path(desktop_path, sizeof(desktop_path));
    xapi_Mkdir(desktop_path);

    g_entry_count = 0;
    DirNode *entries = NULL;
    INT32 entry_count = 0;
    xapi_SearchFile(desktop_path, &entry_count, &entries);
    INT32 allocated_count = entry_count;
    if (entry_count <= 0 || entries == NULL) entry_count = 0;
    g_entry_count = (UINT32)entry_count;
    if (g_entry_count > 255) g_entry_count = 255;
    if (g_entry_count != 0 && entries != NULL)
        memcpy(g_entries, entries, sizeof(DirNode) * g_entry_count);
    xapi_SearchFile_freem(entries, allocated_count);

    g_icon_count = (int)g_entry_count + 2;
    arrange_icon_slots();

    if (!(g_dragging_icon && g_icon_drag_moved && g_drag_icon == 0))
        draw_desktop_icon((char *)xj380_tr_key_lang(g_desktop_language, "desktop.ui.system"), "/system/resources/icon/d_system.png", g_icon_slots[0]);
    if (!(g_dragging_icon && g_icon_drag_moved && g_drag_icon == 1))
        draw_desktop_icon((char *)xj380_tr_key_lang(g_desktop_language, "desktop.ui.trash"), "/system/resources/icon/bin.png", g_icon_slots[1]);

    for (UINT32 i = 0; i < g_entry_count; i++)
    {
        int index = (int)i + 2;
        if (g_dragging_icon && g_icon_drag_moved && g_drag_icon == index) continue;
        const char *icon_path = g_entries[i].filetype == 1 ? "/system/resources/icon/folder.png" : "/system/resources/icon/texter.png";
        draw_desktop_icon(g_entries[i].filename, icon_path, g_icon_slots[index]);
    }

    if (g_dragging_icon && g_icon_drag_moved && g_drag_icon >= 0 && g_drag_icon < g_icon_count)
    {
        draw_drag_selection_box();
        const char *label = g_drag_icon == 0 ? (char *)xj380_tr_key_lang(g_desktop_language, "desktop.ui.system") :
                            g_drag_icon == 1 ? (char *)xj380_tr_key_lang(g_desktop_language, "desktop.ui.trash") :
                            g_entries[g_drag_icon - 2].filename;
        const char *icon_path = g_drag_icon == 0 ? "/system/resources/icon/d_system.png" :
                                g_drag_icon == 1 ? "/system/resources/icon/bin.png" :
                                g_entries[g_drag_icon - 2].filetype == 1 ? "/system/resources/icon/folder.png" :
                                                                        "/system/resources/icon/texter.png";
        draw_desktop_icon(label, icon_path, g_drag_preview_slot);
    }
}

static void refresh_widget_area()
{
    g_widgets_dirty = false;
    if (!desktop_widgets_visible())
    {
        redraw_desktop();
        return;
    }

    int old_x1 = g_widget_area_x1;
    int old_y1 = g_widget_area_y1;
    int old_x2 = g_widget_area_x2;
    int old_y2 = g_widget_area_y2;

    DesktopSettings settings;
    load_desktop_settings(&settings);
    update_desktop_settings_snapshot(&settings);
    draw_background(settings.BackgroundFilePath);
    draw_desktop_icons();
    draw_desktop_widgets();

    if (old_x1 <= 0 || old_y1 <= 0 || old_x2 <= old_x1 || old_y2 <= old_y1)
    {
        xapi_RefreshWindow(g_desktop_handle);
        return;
    }

    int x1 = old_x1 < g_widget_area_x1 ? old_x1 : g_widget_area_x1;
    int y1 = old_y1 < g_widget_area_y1 ? old_y1 : g_widget_area_y1;
    int x2 = old_x2 > g_widget_area_x2 ? old_x2 : g_widget_area_x2;
    int y2 = old_y2 > g_widget_area_y2 ? old_y2 : g_widget_area_y2;
    if (x1 < 0) x1 = 0;
    if (y1 < 0) y1 = 0;
    if (x2 > (int)g_screen_width) x2 = (int)g_screen_width;
    if (y2 > (int)g_screen_height) y2 = (int)g_screen_height;
    if (x1 < x2 && y1 < y2) xapi_RefreshPartWindow(g_desktop_handle, x1, y1, x2, y2);
}

static void redraw_desktop()
{
    DesktopSettings settings;
    load_desktop_settings(&settings);
    update_desktop_settings_snapshot(&settings);
    draw_background(settings.BackgroundFilePath);
    draw_desktop_icons();
    draw_desktop_widgets();
    draw_context_menu();
    xapi_RefreshWindow(g_desktop_handle);
}

static void run_with_one_arg(const char *path, const char *arg)
{
    char *argv[2];
    argv[0] = (char *)arg;
    argv[1] = NULL;
    xj380_launch_desktop_entry((char *)path, argv);
}

static void open_desktop_file(const char *path)
{
    const char *dot = strrchr(path, '.');
    if (dot != NULL && (strcmp(dot, ".elf") == 0 || strcmp(dot, ".epf") == 0))
    {
        xj380_launch_desktop_entry((char *)path, NULL);
        return;
    }

    if (dot != NULL)
    {
        if (strcasecmp(dot, ".zip") == 0 || strcasecmp(dot, ".tar") == 0)
        {
            run_with_one_arg("/apps/system/xarchive/xarchive.elf", path);
            return;
        }
        if (strcmp(dot, ".png") == 0 || strcmp(dot, ".jpg") == 0 || strcmp(dot, ".jpeg") == 0 ||
            strcmp(dot, ".bmp") == 0)
        {
            run_with_one_arg("/apps/builtin/picturer/picturer.elf", path);
            return;
        }
        if (strcmp(dot, ".txt") == 0 || strcmp(dot, ".inf") == 0 || strcmp(dot, ".xtb") == 0)
        {
            run_with_one_arg("/apps/builtin/texter/texter.elf", path);
            return;
        }
    }

    run_with_one_arg("/apps/builtin/texter/texter.elf", path);
}

static void open_desktop_icon_at(int x, int y)
{
    char desktop_path[256];
    current_desktop_path(desktop_path, sizeof(desktop_path));

    int icon = icon_at(x, y);
    if (icon < 0) return;
    if (icon < 2)
    {
        if (icon == 0) xj380_launch_desktop_entry("/apps/system/fmanager/fmanager.elf", NULL);
        return;
    }

    UINT32 entry = (UINT32)(icon - 2);
    char run_path[512];
    path_join(run_path, sizeof(run_path), desktop_path, g_entries[entry].filename);
    if (g_entries[entry].filetype == 1) run_with_one_arg("/apps/system/fmanager/fmanager.elf", run_path);
    else open_desktop_file(run_path);
}

static void reset_desktop_double_click()
{
    g_last_click_icon = -1;
    g_last_click_ns = 0;
}

static void open_desktop_icon_on_double_click(int x, int y)
{
    int icon = icon_at(x, y);
    if (icon < 0)
    {
        reset_desktop_double_click();
        return;
    }

    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now) != 0)
    {
        reset_desktop_double_click();
        return;
    }

    UINT64 now_ns = (UINT64)now.tv_sec * 1000000000ULL + (UINT64)now.tv_nsec;
    // The message thread must not read/parse settings between the two clicks.
    UINT64 double_click_ns = __atomic_load_n(&g_double_click_ns, __ATOMIC_ACQUIRE);
    bool is_double_click = icon == g_last_click_icon && now_ns >= g_last_click_ns &&
                           now_ns - g_last_click_ns <= double_click_ns;
    if (is_double_click)
    {
        reset_desktop_double_click();
        open_desktop_icon_at(x, y);
        return;
    }

    g_last_click_icon = icon;
    g_last_click_ns = now_ns;
}

static void begin_icon_drag(int x, int y)
{
    if (g_context_menu_open || y < 24) return;
    int icon = icon_at(x, y);
    if (icon < 0) return;

    g_drag_icon = icon;
    g_drag_start_x = x;
    g_drag_start_y = y;
    g_drag_origin_slot = g_icon_slots[icon];
    g_drag_preview_slot = g_drag_origin_slot;
    g_dragging_icon = true;
    g_icon_drag_moved = false;
}

static void move_icon_drag(int x, int y)
{
    if (!g_dragging_icon) return;
    int dx = x - g_drag_start_x;
    int dy = y - g_drag_start_y;
    if (!g_icon_drag_moved && dx > -ICON_DRAG_THRESHOLD && dx < ICON_DRAG_THRESHOLD &&
        dy > -ICON_DRAG_THRESHOLD && dy < ICON_DRAG_THRESHOLD)
        return;

    g_icon_drag_moved = true;
    int slot = nearest_icon_slot(x, y);
    if (slot != g_drag_preview_slot)
    {
        g_drag_preview_slot = slot;
        g_needs_redraw = true;
    }
}

static bool end_icon_drag(int x, int y)
{
    if (!g_dragging_icon) return false;
    move_icon_drag(x, y);
    bool icon_dragged = g_icon_drag_moved;
    if (icon_dragged)
    {
        int target_slot = g_drag_preview_slot;
        int target_icon = -1;
        for (int icon = 0; icon < g_icon_count; icon++)
        {
            if (icon != g_drag_icon && g_icon_slots[icon] == target_slot)
            {
                target_icon = icon;
                break;
            }
        }

        g_icon_slots[g_drag_icon] = target_slot;
        if (target_icon >= 0) g_icon_slots[target_icon] = g_drag_origin_slot;
        save_icon_layout();
    }

    g_dragging_icon = false;
    g_icon_drag_moved = false;
    g_drag_icon = -1;
    // A click changes no pixels. Reloading the wallpaper here delays the next
    // click; only an actual drag needs its preview/layout repainted.
    if (icon_dragged) g_needs_redraw = true;
    return icon_dragged;
}

static bool open_widget_app_at(int x, int y)
{
    if (!desktop_widget_enabled(DESKTOP_WIDGET_APPS)) return false;

    int widget_x = desktop_widget_left();
    int widget_y = 42;
    int widget_w = desktop_widget_panel_width();
    (void)widget_w;
    if (desktop_widget_enabled(DESKTOP_WIDGET_CLOCK)) widget_y += 150;
    if (desktop_widget_enabled(DESKTOP_WIDGET_SYSTEM)) widget_y += 146;

    for (int i = 0; i < widget_app_count(); i++)
    {
        int x1, y1, x2, y2;
        widget_app_rect(widget_x, widget_y, i, &x1, &y1, &x2, &y2);
        if (x >= x1 && x <= x2 && y >= y1 && y <= y2)
        {
            xj380_launch_desktop_entry((char *)g_widget_apps[i].path, NULL);
            return true;
        }
    }
    return false;
}

static void handle_widget_command(UINT64 command)
{
    DesktopWidgetSettings previous = g_widget_settings;
    if (command == DESKTOP_CMD_TOGGLE_WIDGETS || command == DESKTOP_CMD_NEXT_WIDGET_LAYOUT)
    {
        char path[256];
        current_widget_settings_path(path, sizeof(path));
        // Retry only for an explicit edit, and reload data hidden by an earlier
        // refusal before changing it. Startup defaults remain display-only.
        if (xj380_ensure_file_access(path, XFA_READ | XFA_WRITE | XFA_CREATE) < 0 || !load_widget_settings())
        {
            g_widget_settings = previous;
            xapi_SendAppMessage((char *)xj380_tr_key_lang(g_desktop_language, "desktop.notice.desktop"),
                                (char *)xj380_tr_key_lang(g_desktop_language, "desktop.notice.cannot_access_widget_settings_changes_were_not_saved"));
            return;
        }
    }
    previous = g_widget_settings;
    if (command == DESKTOP_CMD_TOGGLE_WIDGETS)
    {
        if (desktop_widgets_visible())
        {
            g_widget_settings.enabled_flags = 0;
        }
        else
        {
            g_widget_settings.enabled_flags = DESKTOP_WIDGET_ALL;
        }
        if (!save_widget_settings())
        {
            g_widget_settings = previous;
            xapi_SendAppMessage((char *)xj380_tr_key_lang(g_desktop_language, "desktop.notice.desktop"), (char *)xj380_tr_key_lang(g_desktop_language, "desktop.notice.cannot_save_widget_settings"));
        }
        g_needs_redraw = true;
    }
    else if (command == DESKTOP_CMD_NEXT_WIDGET_LAYOUT)
    {
        g_widget_settings.layout = (g_widget_settings.layout + 1) % 3;
        if (!save_widget_settings())
        {
            g_widget_settings = previous;
            xapi_SendAppMessage((char *)xj380_tr_key_lang(g_desktop_language, "desktop.notice.desktop"), (char *)xj380_tr_key_lang(g_desktop_language, "desktop.notice.cannot_save_widget_settings"));
        }
        g_needs_redraw = true;
    }
    else if (command == DESKTOP_CMD_REFRESH_WIDGETS)
    {
        g_needs_redraw = true;
    }
}

static bool handle_context_menu_click(int x, int y)
{
    if (!g_context_menu_open) return false;

    int menu_x = g_context_menu_x;
    int menu_y = g_context_menu_y;
    int menu_h = DESKTOP_MENU_ITEM_H * DESKTOP_MENU_COUNT;
    g_context_menu_open = false;

    if (x >= menu_x && x <= menu_x + DESKTOP_MENU_W && y >= menu_y && y <= menu_y + menu_h)
    {
        int item = (y - menu_y) / DESKTOP_MENU_ITEM_H;
        if (item == 0) handle_widget_command(DESKTOP_CMD_TOGGLE_WIDGETS);
        else if (item == 1) handle_widget_command(DESKTOP_CMD_NEXT_WIDGET_LAYOUT);
        else if (item == 2) handle_widget_command(DESKTOP_CMD_REFRESH_WIDGETS);
        g_needs_redraw = true;
        return true;
    }

    g_needs_redraw = true;
    return true;
}

static void desktop_MessagePrcor(UINT64 Type, UINT64 hData, UINT64 lData)
{
    if (Type == MSG_LBUTTON)
    {
        int x = (int)hData;
        int y = (int)lData;
        bool icon_dragged = end_icon_drag(x, y);
        if (handle_context_menu_click(x, y))
        {
            reset_desktop_double_click();
            return;
        }
        if (icon_dragged)
        {
            reset_desktop_double_click();
            return;
        }
        if (y >= 24 && open_widget_app_at(x, y))
        {
            reset_desktop_double_click();
            return;
        }
        if (y >= 24) open_desktop_icon_on_double_click(x, y);
        else reset_desktop_double_click();
    }
    else if (Type == MSG_RBUTTON)
    {
        reset_desktop_double_click();
        g_context_menu_x = (int)hData;
        g_context_menu_y = (int)lData;
        g_context_menu_open = true;
        g_needs_redraw = true;
    }
    else if (Type == MSG_CRL)
    {
        handle_widget_command(hData);
    }
    else if (Type == MSG_LBUTTON_PRESS)
    {
        begin_icon_drag((int)hData, (int)lData);
    }
    else if (Type == MSG_MOVE)
    {
        move_icon_drag((int)hData, (int)lData);
    }
}

static int desktop_main_impl(int argc, char *argv[], char *envp[])
{
    (void)argc;
    (void)argv;
    (void)envp;

    XWINDOW window;
    memset(&window, 0, sizeof(window));
    window.title = (char *)xj380_tr_key_lang(xj380_read_language(), "desktop.ui.desktop");
    window.sets = XWIN_DESKTOP;
    xapi_CreateWindow(&g_desktop_handle, &window);
    if (g_desktop_handle == 0) return 1;

    xapi_GetWindowSize(g_desktop_handle, &g_screen_width, &g_screen_height);
    load_mouse_settings();
    SetMsgPrcor(g_desktop_handle, desktop_MessagePrcor);
    load_widget_settings();
    load_icon_settings();
    redraw_desktop();

    int settings_poll_ticks = 0;
    while (1)
    {
        if (g_needs_redraw)
        {
            g_needs_redraw = false;
            redraw_desktop();
        }
        TimeType tm;
        memset(&tm, 0, sizeof(tm));
        xapi_GetTimeX(&tm);
        if (desktop_widgets_visible() && tm.tm_min != g_last_widget_min)
        {
            g_last_widget_min = tm.tm_min;
            g_widgets_dirty = true;
        }
        if (g_widgets_dirty)
        {
            refresh_widget_area();
        }
        if (!g_dragging_icon && ++settings_poll_ticks >= 5)
        {
            settings_poll_ticks = 0;
            load_mouse_settings();
        }
        xapi_Sleep(g_dragging_icon ? 16 : 200);
    }

    return 0;
}

extern "C" int desktop_main_cpp(int argc, char *argv[], char *envp[]) asm("_Z4mainiPPcS0_");
extern "C" int desktop_main_cpp(int argc, char *argv[], char *envp[])
{
    return desktop_main_impl(argc, argv, envp);
}
