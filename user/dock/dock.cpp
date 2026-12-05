#include <xtext_layout.h>
#include <x3api.h>
#include <xlaunch.h>
#include <xapi_json.h>
#include <xj380_i18n.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include "battery_status.h"

static HDLE            g_handle = 0;
static UINT64          g_width  = 0;
static UINT64          g_height = 0;
static XapiSystemStats g_previous_stats;
static bool            g_have_stats_baseline = false;
static bool            g_stats_available     = false;
static bool            g_cpu_percent_valid   = false;
static UINT32          g_cpu_percent         = 0;
static UINT32          g_memory_percent      = 0;
static UINT32          g_network_state       = 0;
static bool            g_show_hardware_usage = true;

static DockBatteryStatus g_battery;

static const UINT32 DOCK_GLASS         = 0xffffff7d;
static const UINT32 BLACK              = 0x000000ff;
static const UINT32 CLEAR              = 0x00000000;
static const UINT32 USAGE_BACKGROUND   = 0xeaeaeaff;
static const UINT32 USAGE_GREEN        = 0x4caf50ff;
static const UINT32 USAGE_ORANGE       = 0xff9800ff;
static const UINT32 USAGE_RED          = 0xf44336ff;
static const int    USAGE_BAR_WIDTH    = 10;
static const int    USAGE_BAR_HEIGHT   = 16;
static const int    NETWORK_ICON_SIZE  = 16;
static const int    STATUS_GAP         = 10;
static const int    CLOCK_TEXT_INSET   = 4;
static const int    BATTERY_ICON_WIDTH = 24;
static const int    BATTERY_BODY_WIDTH = 22;
static const int    BATTERY_HEIGHT     = 12;

enum DockTopbarAction
{
    DOCK_TOPBAR_FILES,
    DOCK_TOPBAR_SETTINGS,
    DOCK_TOPBAR_TERMINAL,
    DOCK_TOPBAR_TASKS,
    DOCK_TOPBAR_ABOUT,
};

enum DockNetworkState
{
    DOCK_NETWORK_UNKNOWN,
    DOCK_NETWORK_OFFLINE,
    DOCK_NETWORK_CONNECTING,
    DOCK_NETWORK_ONLINE,
};

struct DockTopbarItem
{
    const char      *label_zh;
    const char      *label_en;
    const char      *label_key;
    DockTopbarAction action;
};

static const DockTopbarItem g_topbar_items[] = {
    {"文件", "Files", "dock.topbar.files", DOCK_TOPBAR_FILES   },
    {"设置", "Settings", "dock.topbar.settings", DOCK_TOPBAR_SETTINGS},
    {"终端", "Terminal", "dock.topbar.terminal", DOCK_TOPBAR_TERMINAL},
    {"进程", "Tasks", "dock.topbar.tasks", DOCK_TOPBAR_TASKS   },
    {"关于", "About", "dock.topbar.about", DOCK_TOPBAR_ABOUT   },
};

static void clear_dock_layer_buffer()
{
    if (g_width == 0 || g_height == 0) return;

    UINT64   pixel_count = g_width * g_height;
    XCOLORA *pixels      = (XCOLORA *)calloc(pixel_count, sizeof(XCOLORA));
    if (pixels != NULL)
    {
        xapi_WriteBufferA(g_handle, 0, 0, (UINT32)g_width, (UINT32)g_height, pixels);
        free(pixels);
        return;
    }

    xapi_DrawRect(g_handle, 0, 0, (UINT32)g_width - 1, (UINT32)g_height - 1, CLEAR, true);
}

static void run_with_one_arg(const char *path, const char *arg)
{
    char *argv[2];
    argv[0] = (char *)arg;
    argv[1] = NULL;
    xj380_launch_desktop_entry((char *)path, argv);
}

static int topbar_x1()
{ return (int)(g_width * 3 / 16); }

static int topbar_x2()
{ return (int)(g_width * 13 / 16); }

static int clock_x1()
{ return topbar_x2() - 44; }

static int clock_x2()
{ return topbar_x2(); }

static int system_stats_x2()
{ return clock_x1() + CLOCK_TEXT_INSET - STATUS_GAP; }

static int hardware_stats_width()
{ return USAGE_BAR_WIDTH * 2 + NETWORK_ICON_SIZE + STATUS_GAP * 2; }

static int battery_x1()
{
    return system_stats_x2() - BATTERY_ICON_WIDTH -
           (g_show_hardware_usage ? hardware_stats_width() + STATUS_GAP : 0);
}

static int system_stats_width()
{
    int width = g_show_hardware_usage ? hardware_stats_width() : 0;
    if (g_battery.present) width += BATTERY_ICON_WIDTH + (width ? STATUS_GAP : 0);
    return width;
}

static int system_stats_x1()
{
    int preferred = system_stats_x2() - system_stats_width();
    int minimum   = topbar_x1() + 32;
    return preferred > minimum ? preferred : minimum;
}

static bool read_hardware_usage_setting(bool *enabled)
{
    if (enabled == NULL) return false;

    UserInfo user;
    memset(&user, 0, sizeof(user));
    xapi_GetCurrentUser(&user);
    if (user.name[0] == '\0')
    {
        *enabled = true;
        return true;
    }

    char path[256];
    memset(path, 0, sizeof(path));
    snprintf(path, sizeof(path), "/users/%s/settings.json", user.name);

    // XFILE is a mutable snapshot: CloseFile writes it back. Polling a setting
    // must instead use a read-only descriptor, without rewriting the JSON.
    int fd = open(path, O_RDONLY);
    if (fd < 0)
    {
        *enabled = true;
        return true;
    }
    struct stat info = {};
    if (fstat(fd, &info) < 0 || info.st_size <= 0 || info.st_size > 65535)
    {
        close(fd);
        return false;
    }

    size_t length = (size_t)info.st_size;
    char *json_text = (char *)malloc(length + 1);
    if (json_text == NULL)
    {
        close(fd);
        return false;
    }
    size_t received = 0;
    while (received < length)
    {
        ssize_t count = read(fd, json_text + received, length - received);
        if (count <= 0) break;
        received += (size_t)count;
    }
    close(fd);
    if (received != length) { free(json_text); return false; }
    json_text[length] = '\0';

    bool valid = false;
    XJsonDocument document;
    memset(&document, 0, sizeof(document));
    if (xapi_parseJson(json_text, &document) == XAPI_JSON_PARSE_OK && document.root != NULL &&
        document.root->type == XAPI_JSON_VALUE_OBJECT)
    {
        XJsonValue *value = xapi_jsonObjectGet(document.root, "show_hardware_usage");
        if (value == NULL)
        {
            *enabled = true;
            valid = true;
        }
        else if (value->type == XAPI_JSON_VALUE_BOOL)
        {
            *enabled = value->as.boolValue != 0;
            valid = true;
        }
    }
    xapi_freeJsonDocument(&document);
    free(json_text);
    return valid;
}

static bool update_hardware_usage_setting()
{
    bool enabled = g_show_hardware_usage;
    if (!read_hardware_usage_setting(&enabled) || enabled == g_show_hardware_usage) return false;

    g_show_hardware_usage = enabled;
    g_have_stats_baseline  = false;
    g_cpu_percent_valid    = false;
    return true;
}

static UINT32 clamp_percent(UINT64 value)
{ return value > 100 ? 100 : (UINT32)value; }

static UINT32 read_network_state()
{
    char status[1024];
    int  fd = open("/run/NetworkManager/status", O_RDONLY);
    if (fd < 0) return DOCK_NETWORK_UNKNOWN;
    ssize_t read_size = read(fd, status, sizeof(status) - 1);
    close(fd);
    if (read_size <= 0) return DOCK_NETWORK_UNKNOWN;
    status[read_size] = '\0';

    char *connectivity = strstr(status, "[connectivity]");
    if (connectivity != NULL)
    {
        char *state = strstr(connectivity, "state=");
        if (state != NULL)
        {
            state += 6;
            if (strncmp(state, "full", 4) == 0) return DOCK_NETWORK_ONLINE;
            if (strncmp(state, "none", 4) == 0) return DOCK_NETWORK_OFFLINE;
        }
    }

    char *device = strstr(status, "[device]");
    if (device != NULL)
    {
        char *state = strstr(device, "state=");
        if (state != NULL)
        {
            state += 6;
            if (strncmp(state, "connected", 9) == 0) return DOCK_NETWORK_ONLINE;
            if (strncmp(state, "configuring", 11) == 0 || strncmp(state, "starting", 8) == 0)
                return DOCK_NETWORK_CONNECTING;
            if (strncmp(state, "disconnected", 12) == 0) return DOCK_NETWORK_OFFLINE;
        }
    }
    return DOCK_NETWORK_UNKNOWN;
}

static void sample_network_status()
{ g_network_state = read_network_state(); }

static bool sample_battery_status()
{
    DockBatteryStatus next = g_battery;
    next.valid = false;
    char content[512];
    int fd = open("/proc/power_supply", O_RDONLY);
    if (fd >= 0)
    {
        ssize_t length = read(fd, content, sizeof(content) - 1);
        close(fd);
        if (length > 0)
        {
            content[length] = '\0';
            dock_parse_battery_status(content, &next);
        }
    }
    bool layout_changed = next.present != g_battery.present;
    g_battery = next;
    return layout_changed;
}

static void sample_system_stats()
{
    XapiSystemStats stats;
    memset(&stats, 0, sizeof(stats));
    if (xapi_GetSystemStats(&stats) != 0 || stats.memory_total_bytes == 0)
    {
        g_stats_available   = false;
        g_cpu_percent_valid = false;
        return;
    }

    g_cpu_percent_valid = false;
    if (g_have_stats_baseline && stats.cpu_total_ticks >= g_previous_stats.cpu_total_ticks &&
        stats.cpu_busy_ticks >= g_previous_stats.cpu_busy_ticks)
    {
        UINT64 total_delta = stats.cpu_total_ticks - g_previous_stats.cpu_total_ticks;
        UINT64 busy_delta  = stats.cpu_busy_ticks - g_previous_stats.cpu_busy_ticks;
        if (total_delta != 0)
        {
            g_cpu_percent       = clamp_percent((busy_delta * 100 + total_delta / 2) / total_delta);
            g_cpu_percent_valid = true;
        }
    }

    UINT64 used_bytes =
        stats.memory_total_bytes > stats.memory_free_bytes ? stats.memory_total_bytes - stats.memory_free_bytes : 0;
    g_memory_percent      = clamp_percent((used_bytes * 100 + stats.memory_total_bytes / 2) / stats.memory_total_bytes);
    g_previous_stats      = stats;
    g_have_stats_baseline = true;
    g_stats_available     = true;
}

static UINT32 usage_bar_color(UINT32 percent)
{
    if (percent < 80) return USAGE_GREEN;
    if (percent <= 90) return USAGE_ORANGE;
    return USAGE_RED;
}

static void draw_usage_bar(int x, UINT32 percent, bool valid)
{
    int y = (24 - USAGE_BAR_HEIGHT) / 2;
    xapi_DrawRect(g_handle, x, y, x + USAGE_BAR_WIDTH - 1, y + USAGE_BAR_HEIGHT - 1, USAGE_BACKGROUND, true);
    if (!valid) return;

    // Leave a one-pixel gray frame and fill the interior from the bottom.
    int fill_height = (int)((clamp_percent(percent) * (USAGE_BAR_HEIGHT - 2) + 50) / 100);
    if (fill_height == 0) return;
    xapi_DrawRect(g_handle, x + 1, y + USAGE_BAR_HEIGHT - 1 - fill_height, x + USAGE_BAR_WIDTH - 2,
                  y + USAGE_BAR_HEIGHT - 2, usage_bar_color(percent), true);
}

static void draw_battery(int x)
{
    int y = (24 - BATTERY_HEIGHT) / 2;
    DockBatteryLevel level = dock_battery_level(g_battery);
    UINT32 color = level == DOCK_BATTERY_GREEN ? USAGE_GREEN :
                   level == DOCK_BATTERY_ORANGE ? USAGE_ORANGE : USAGE_RED;
    UINT32 frame = !g_battery.valid ? 0x888888ff : g_battery.percent == 0 ? USAGE_RED : BLACK;
    xapi_DrawRect(g_handle, x, y, x + BATTERY_BODY_WIDTH - 1, y + BATTERY_HEIGHT - 1, frame, true);
    xapi_DrawRect(g_handle, x + 1, y + 1, x + BATTERY_BODY_WIDTH - 2, y + BATTERY_HEIGHT - 2,
                  USAGE_BACKGROUND, true);
    xapi_DrawRect(g_handle, x + BATTERY_BODY_WIDTH, y + 4, x + BATTERY_ICON_WIDTH - 1, y + 7, frame, true);
    if (!g_battery.valid)
    {
        xtext_draw_ui_row(g_handle, x + 8, y - 1, BATTERY_HEIGHT + 2, (char *)"?", 8, BLACK);
        return;
    }
    int fill = (int)((g_battery.percent * (BATTERY_BODY_WIDTH - 2) + 50) / 100);
    if (g_battery.percent && !fill) fill = 1;
    if (fill)
        xapi_DrawRect(g_handle, x + 1, y + 1, x + fill, y + BATTERY_HEIGHT - 2, color, true);
}

static void draw_system_stats()
{
    int x1 = system_stats_x1();
    int x2 = system_stats_x2();
    if (x2 <= x1) return;
    xapi_DrawRect(g_handle, x1, 0, x2 - 1, 23, DOCK_GLASS, true);

    // Anchor every item to the clock so changing samples never shifts the group.
    int network_x = x2 - NETWORK_ICON_SIZE;
    int memory_x  = network_x - STATUS_GAP - USAGE_BAR_WIDTH;
    int cpu_x     = memory_x - STATUS_GAP - USAGE_BAR_WIDTH;
    if (cpu_x >= x1) draw_usage_bar(cpu_x, g_cpu_percent, g_stats_available && g_cpu_percent_valid);
    if (memory_x >= x1) draw_usage_bar(memory_x, g_memory_percent, g_stats_available);
    if (network_x >= x1)
    {
        const char *path = g_network_state == DOCK_NETWORK_ONLINE ? "/system/resources/icon/net_full.png"
                                                                : "/system/resources/icon/net_blank.png";
        xapi_DrawPicture(g_handle, network_x, (24 - NETWORK_ICON_SIZE) / 2, NETWORK_ICON_SIZE, NETWORK_ICON_SIZE,
                         (char *)path);
    }
}

static void draw_bottom_dock()
{
    int bar_w = (int)(g_width * 3 / 4);
    int bar_y = (int)g_height - 48;
    xapi_DrawRect(g_handle, 0, bar_y, bar_w - 1, (UINT32)g_height - 1, DOCK_GLASS, true);

    for (int y = 0; y <= 47; y++)
    {
        for (int x = 0; x <= y; x++)
        {
            xapi_DrawPoint(g_handle, (UINT32)(bar_w + x), (UINT32)(bar_y + y), DOCK_GLASS);
        }
    }

    xapi_DrawPicture(g_handle, 24, (UINT32)g_height - 24 - 63, 84, 64, (char *)"/system/resources/xj380.png");
}

static void draw_topbar()
{
    int language = xj380_read_language();
    int x1       = topbar_x1();
    int x2       = topbar_x2();
    xapi_DrawRect(g_handle, x1, 0, x2 - 1, 23, DOCK_GLASS, true);
    xapi_DrawPicture(g_handle, x1 + 8, 4, 16, 16, (char *)"/system/resources/xingji.png");

    int cursor = x1 + 32;
    for (int i = 0; i < (int)(sizeof(g_topbar_items) / sizeof(g_topbar_items[0])); i++)
    {
        char *label   = (char *)xj380_tr_key_lang(language, g_topbar_items[i].label_key);
        int   label_w = (int)xapi_CalcTextWidth(label, 10);
        if (label_w < 25) label_w = 25;
        if (cursor + label_w >= system_stats_x1() - 8) break;
        xtext_draw_ui_row(g_handle, cursor, 0, 24, label, 10, BLACK);
        cursor += label_w + 12;
    }
}

static void draw_time()
{
    TimeType tm;
    memset(&tm, 0, sizeof(tm));
    xapi_GetTimeX(&tm);

    int  x1 = clock_x1();
    int  x2 = clock_x2();
    char text[16];
    memset(text, 0, sizeof(text));
    snprintf(text, sizeof(text), "%02d:%02d", tm.tm_hour % 24, tm.tm_min);
    xapi_DrawRect(g_handle, x1, 0, x2 - 3, 23, DOCK_GLASS, true);
    xtext_draw_ui_row(g_handle, x1 + CLOCK_TEXT_INSET, 0, 24, text, 10, BLACK);
}

static void draw_topbar_status()
{
    int x1 = system_stats_x1();
    int x2 = topbar_x2();
    if (x2 <= x1) return;

    xapi_DrawRect(g_handle, x1, 0, x2 - 1, 23, DOCK_GLASS, true);
    if (g_show_hardware_usage) draw_system_stats();
    if (g_battery.present && battery_x1() >= x1) draw_battery(battery_x1());
    draw_time();
}

static void redraw_dock_after_layer_clear()
{
    draw_bottom_dock();
    draw_topbar();
    draw_topbar_status();
    xapi_RefreshWindow(g_handle);
}

static void refresh_topbar_only()
{
    int x1 = topbar_x1();
    int x2 = topbar_x2();
    xapi_DrawRect(g_handle, x1, 0, x2 - 1, 23, DOCK_GLASS, true);
    draw_topbar();
    draw_topbar_status();
    xapi_RefreshPartWindow(g_handle, x1, 0, x2, 24);
}

static void show_logo_menu()
{
    int language = xj380_read_language();
    int x1       = topbar_x1();
    xapi_DrawRect(g_handle, x1, 28, x1 + 99, 93, DOCK_GLASS, true);
    xtext_draw_ui_row(g_handle, x1 + 8, 28, 22, (char *)xj380_tr_key_lang(language, "dock.ui.restart"), 10, BLACK);
    xtext_draw_ui_row(g_handle, x1 + 8, 50, 22, (char *)xj380_tr_key_lang(language, "dock.ui.shut_down"), 10, BLACK);
    xtext_draw_ui_row(g_handle, x1 + 8, 72, 22, (char *)xj380_tr_key_lang(language, "dock.ui.refresh"), 10, BLACK);
    xapi_RefreshPartWindow(g_handle, x1, 28, x1 + 100, 94);
}

static void run_topbar_action(DockTopbarAction action)
{
    if (action == DOCK_TOPBAR_FILES) { xj380_launch_desktop_entry((char *)"/apps/system/fmanager/fmanager.elf", NULL); }
    else if (action == DOCK_TOPBAR_SETTINGS)
    {
        run_with_one_arg("/apps/system/ctrlmenu/ctrlmenu.elf", "shortdock-open-settings");
    }
    else if (action == DOCK_TOPBAR_TERMINAL) { xj380_launch_desktop_entry((char *)"/apps/system/shell/shell.elf", NULL); }
    else if (action == DOCK_TOPBAR_TASKS) { xj380_launch_desktop_entry((char *)"/apps/system/taskmgr/taskmgr.elf", NULL); }
    else if (action == DOCK_TOPBAR_ABOUT) { xj380_launch_desktop_entry((char *)"/apps/system/xjver/xjver.elf", NULL); }
}

static void handle_topbar_click(int x, int y)
{
    (void)y;

    int language = xj380_read_language();
    int x1       = topbar_x1();
    if (x > x1 && x < x1 + 32)
    {
        show_logo_menu();
        return;
    }

    if (x >= clock_x1() && x < clock_x2())
    {
        xj380_launch_desktop_entry((char *)"/apps/system/calendar/calendar.elf", NULL);
        return;
    }

    if (g_show_hardware_usage && x >= system_stats_x1() &&
        x >= system_stats_x2() - hardware_stats_width() && x < system_stats_x2())
    {
        xj380_launch_desktop_entry((char *)"/apps/system/netcfg/netcfg.elf", NULL);
        return;
    }

    int cursor = x1 + 32;
    for (int i = 0; i < (int)(sizeof(g_topbar_items) / sizeof(g_topbar_items[0])); i++)
    {
        char *label   = (char *)xj380_tr_key_lang(language, g_topbar_items[i].label_key);
        int   label_w = (int)xapi_CalcTextWidth(label, 10);
        if (label_w < 25) label_w = 25;
        if (cursor + label_w >= system_stats_x1() - 8) break;
        int next = cursor + label_w + 12;
        if (x > cursor && x < next)
        {
            run_topbar_action(g_topbar_items[i].action);
            return;
        }
        cursor = next;
    }
}

static void handle_bottom_dock_click(int x, int y)
{
    if (x > 24 && x < 24 + 84 && y > (int)g_height - 24 - 63) { xj380_launch_desktop_entry((char *)"/apps/system/ctrlmenu/ctrlmenu.elf", NULL); }
}

static void dock_MessagePrcor(UINT64 Type, UINT64 hData, UINT64 lData)
{
    if (Type == MSG_LBUTTON)
    {
        int x = (int)hData;
        int y = (int)lData;
        if (y < 24)
            handle_topbar_click(x, y);
        else
            handle_bottom_dock_click(x, y);
    }
    else if (Type == MSG_CRL)
    {
        if (hData == 1)
        {
            clear_dock_layer_buffer();
            redraw_dock_after_layer_clear();
        }
        else
            refresh_topbar_only();
    }
}

static int dock_main_impl(int argc, char *argv[], char *envp[])
{
    (void)argc;
    (void)argv;
    (void)envp;

    XWINDOW window;
    memset(&window, 0, sizeof(window));
    window.title = (char *)xj380_tr_key_lang(xj380_read_language(), "dock.ui.dock");
    window.sets  = XWIN_DOCK;
    xapi_CreateWindow(&g_handle, &window);
    if (g_handle == 0) return 1;

    xapi_GetWindowSize(g_handle, &g_width, &g_height);
    SetMsgPrcor(g_handle, dock_MessagePrcor);
    clear_dock_layer_buffer();
    update_hardware_usage_setting();
    sample_battery_status();
    if (g_show_hardware_usage)
    {
        sample_system_stats();
        sample_network_status();
    }
    redraw_dock_after_layer_clear();

    int last_min   = -1;
    int stats_tick = 0;
    while (1)
    {
        TimeType tm;
        memset(&tm, 0, sizeof(tm));
        xapi_GetTimeX(&tm);
        if (tm.tm_min != last_min)
        {
            last_min = tm.tm_min;
            draw_time();
            xapi_RefreshPartWindow(g_handle, clock_x1(), 0, clock_x2(), 24);
        }
        xapi_Sleep(500);
        stats_tick++;
        if (stats_tick >= 2)
        {
            bool display_changed = update_hardware_usage_setting();
            bool battery_layout_changed = sample_battery_status();
            if (g_show_hardware_usage)
            {
                sample_system_stats();
                sample_network_status();
            }
            if (display_changed || battery_layout_changed)
                refresh_topbar_only();
            else if (g_show_hardware_usage || g_battery.present)
            {
                draw_topbar_status();
                xapi_RefreshPartWindow(g_handle, system_stats_x1(), 0, topbar_x2(), 24);
            }
            stats_tick = 0;
        }
    }

    return 0;
}

extern "C" int dock_main_cpp(int argc, char *argv[], char *envp[]) asm("_Z4mainiPPcS0_");
extern "C" int dock_main_cpp(int argc, char *argv[], char *envp[])
{ return dock_main_impl(argc, argv, envp); }
