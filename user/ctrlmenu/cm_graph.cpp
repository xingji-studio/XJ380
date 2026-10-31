#include <x3api.h>
#include <xlaunch.h>
#include <xapi_json.h>
#include <fcntl.h>
#include <libsys.h>
#include <krlibc.h>
#include <unistd.h>
#include "cm_proto.h"
#include "../../kernel/build_settings.h"


int cindex = 1;

bool dont_refresh = false;
bool about_memory_show_mb = false;
static int g_ctrlmenu_language = XJ380_LANGUAGE_ZH_CN;

static XCOLORA *ctrlmenu_background_cache = NULL;
static UINT64   ctrlmenu_background_width = 0;
static UINT64   ctrlmenu_background_height = 0;
static char     ctrlmenu_background_path[256];
static unsigned pending_damage = CM_FULL;
static HDLE drawing_surface;
static XPaintControl frame_controls[XPAINT_MAX_CONTROLS];
static unsigned frame_control_count;
static bool frame_controls_valid;
static XCOLORA *background_region_cache;
static size_t background_region_capacity;

HDLE ctrlmenu_draw_handle() { return drawing_surface; }

void ctrlmenu_invalidate(unsigned damage) { pending_damage |= damage; }

void ctrlmenu_reset_controls() { frame_control_count = 0; frame_controls_valid = true; }

XPaintControl *ctrlmenu_control(unsigned type, UINT64 key, int x, int y, const char *text)
{
    if (frame_control_count == XPAINT_MAX_CONTROLS) { frame_controls_valid = false; return NULL; }
    XPaintControl *item = &frame_controls[frame_control_count++];
    memset(item, 0, sizeof(*item));
    item->type = type; item->key = key; item->x = x; item->y = y;
    if (text) strncpy(item->text, text, sizeof(item->text) - 1);
    return item;
}

UINT64 ctrlmenu_control_id(UINT64 key)
{
    for (unsigned i = 0; i < frame_control_count; ++i)
        if (frame_controls[i].key == key) return frame_controls[i].native_id;
    return 0;
}
static const char *CTRLMENU_CONFIG_BACKGROUND = "/system/resources/image/background3.png";
static const char *CTRLMENU_FALLBACK_BACKGROUND = "/system/resources/image/background3.png";

static const char *wdaystr_table_zh[7] = {
    "星期日",
    "星期一",
    "星期二",
    "星期三",
    "星期四",
    "星期五",
    "星期六",
};

static const char *wdaystr_table_en[7] = {
    "Sunday",
    "Monday",
    "Tuesday",
    "Wednesday",
    "Thursday",
    "Friday",
    "Saturday",
};

void init_ctrlmenu_background_cache();

static bool restore_background(int x1, int y1, int x2, int y2)
{
    init_ctrlmenu_background_cache();
    if (!ctrlmenu_background_cache) return false;
    int width = x2 - x1, height = y2 - y1;
    if (width <= 0 || height <= 0) return false;
    XCOLORA *pixels = ctrlmenu_background_cache + (size_t)y1 * win_width;
    if (width != (int)win_width || x1 != 0)
    {
        size_t count = (size_t)width * height;
        if (count > background_region_capacity)
        {
            XCOLORA *replacement = (XCOLORA *)malloc(count * sizeof(XCOLORA));
            if (!replacement) return false;
            free(background_region_cache);
            background_region_cache = replacement;
            background_region_capacity = count;
        }
        pixels = background_region_cache;
        for (int y = 0; y < height; ++y)
            memcpy(pixels + (size_t)y * width,
                   ctrlmenu_background_cache + (size_t)(y1 + y) * win_width + x1, width * sizeof(XCOLORA));
    }
    xapi_WriteBufferA(drawing_surface, x1, y1, width, height, pixels);
    return true;
}

static char *cm_tr(const char *zh_cn, const char *en_us)
{
    return xj380_tr_lang(g_ctrlmenu_language, zh_cn, en_us);
}

void init_ctrlmenu_background_cache()
{
    if (win_width == 0 || win_height == 0) return;

    char requested_path[sizeof(ctrlmenu_background_path)];
    memset(requested_path, 0, sizeof(requested_path));
    strncpy(requested_path, get_ctrlmenu_background_file_path(), sizeof(requested_path) - 1);

    if (ctrlmenu_background_cache != NULL && ctrlmenu_background_width == win_width &&
        ctrlmenu_background_height == win_height && strcmp(ctrlmenu_background_path, requested_path) == 0)
        return;

    if (ctrlmenu_background_cache != NULL)
    {
        free(ctrlmenu_background_cache);
        ctrlmenu_background_cache = NULL;
    }

    size_t pixel_count = (size_t)win_width * (size_t)win_height;
    if (pixel_count == 0 || pixel_count > (size_t)-1 / sizeof(XCOLORA)) return;

    ctrlmenu_background_cache = (XCOLORA *)malloc(pixel_count * sizeof(XCOLORA));
    if (ctrlmenu_background_cache == NULL) return;

    bool loaded = xapi_LoadPicture(ctrlmenu_background_cache, (UINT32)win_width, (UINT32)win_height,
                                   (char *)requested_path);
    if (!loaded && strcmp(requested_path, CTRLMENU_CONFIG_BACKGROUND) != 0)
    {
        loaded = xapi_LoadPicture(ctrlmenu_background_cache, (UINT32)win_width, (UINT32)win_height,
                                  (char *)CTRLMENU_CONFIG_BACKGROUND);
    }
    if (!loaded)
    {
        loaded = xapi_LoadPicture(ctrlmenu_background_cache, (UINT32)win_width, (UINT32)win_height,
                                  (char *)CTRLMENU_FALLBACK_BACKGROUND);
    }

    if (!loaded)
    {
        free(ctrlmenu_background_cache);
        ctrlmenu_background_cache = NULL;
        ctrlmenu_background_width = 0;
        ctrlmenu_background_height = 0;
        ctrlmenu_background_path[0] = '\0';
        return;
    }

    ctrlmenu_background_width = win_width;
    ctrlmenu_background_height = win_height;
    strncpy(ctrlmenu_background_path, requested_path, sizeof(ctrlmenu_background_path) - 1);
    ctrlmenu_background_path[sizeof(ctrlmenu_background_path) - 1] = '\0';
}

static const UINT32 CTRLMENU_BLUE        = 0x00a2e8ff;
static const UINT32 CTRLMENU_PANEL       = 0x12324af2;
static const UINT32 CTRLMENU_PANEL_SOFT  = 0x1d4c69ee;
static const UINT32 CTRLMENU_CARD        = 0x173c58e8;
static const UINT32 CTRLMENU_CARD_ACTIVE = 0x00a2e8ff;
static const UINT32 CTRLMENU_WHITE       = 0xffffffff;
static const UINT32 CTRLMENU_TEXT_DIM    = 0xc8f7ffff;
static const UINT32 CTRLMENU_TEXT_MUTED  = 0xb8d8e8ff;

enum CtrlmenuAppCategory
{
    CM_APP_FAVORITE = 1 << 0,
    CM_APP_SYSTEM   = 1 << 1,
    CM_APP_CREATE   = 1 << 2,
    CM_APP_NETWORK  = 1 << 3,
    CM_APP_DEV      = 1 << 4,
    CM_APP_MEDIA    = 1 << 5,
};

struct CtrlmenuAppEntry
{
    char   *title_zh;
    char   *title_en;
    char   *desc_zh;
    char   *desc_en;
    char   *path;
    char   *icon;
    UINT32  categories;
    int     setting_page;
};

struct CtrlmenuAppCategoryEntry
{
    char  *title_zh;
    char  *title_en;
    UINT32 category;
};

static CtrlmenuAppEntry g_ctrlmenu_apps[] = {
    {(char *)"文件管理器", (char *)"File Manager", (char *)"浏览磁盘、用户目录和系统文件",
     (char *)"Browse disks, user folders and system files", (char *)"/apps/system/fmanager/fmanager.elf",
     (char *)"folder-open", CM_APP_FAVORITE | CM_APP_SYSTEM, 0},
    {(char *)"终端", (char *)"Terminal", (char *)"打开原生命令行 Shell", (char *)"Open the native command shell",
     (char *)"/apps/system/shell/shell.elf", (char *)"file-lines",
     CM_APP_FAVORITE | CM_APP_SYSTEM | CM_APP_DEV, 0},
    {(char *)"任务管理器", (char *)"Task Manager", (char *)"查看进程、窗口和系统任务",
     (char *)"View processes, windows and system tasks", (char *)"/apps/system/taskmgr/taskmgr.elf", (char *)"gear",
     CM_APP_FAVORITE | CM_APP_SYSTEM, 0},
    {(char *)"控制面板", (char *)"Control Panel", (char *)"账户、外观、网络、时间与设备",
     (char *)"Accounts, appearance, network, time and devices", NULL, (char *)"gear",
     CM_APP_FAVORITE | CM_APP_SYSTEM, 1},
    {(char *)"关于 XJ380", (char *)"About XJ380", (char *)"查看系统版本和版权信息",
     (char *)"View system version and copyright", (char *)"/apps/system/xjver/xjver.elf", (char *)"user",
     CM_APP_FAVORITE | CM_APP_SYSTEM, 0},
    {(char *)"计算器", (char *)"Calculator", (char *)"基础计算工具", (char *)"Basic calculator",
     (char *)"/apps/builtin/calc/calc.elf", (char *)"file",
     CM_APP_FAVORITE, 0},
    {(char *)"权限测试", (char *)"Permission Demo", (char *)"测试权限申请、拒绝与文件读写",
     (char *)"Test permissions, consent and file access", (char *)"/apps/permission-demo/permission-demo.elf",
     (char *)"gear", CM_APP_DEV, 0},
    {(char *)"文本编辑器", (char *)"Text Editor", (char *)"编辑文本和配置文件",
     (char *)"Edit text and configuration files", (char *)"/apps/builtin/texter/texter.elf", (char *)"markdown",
     CM_APP_FAVORITE | CM_APP_CREATE | CM_APP_DEV, 0},
    {(char *)"图片查看器", (char *)"Image Viewer", (char *)"查看图片文件", (char *)"View image files",
     (char *)"/apps/builtin/picturer/picturer.elf", (char *)"file-image",
     CM_APP_CREATE | CM_APP_MEDIA, 0},
    {(char *)"相册", (char *)"Gallery", (char *)"浏览、搜索和管理照片", (char *)"Browse, search and manage photos",
     (char *)"/apps/builtin/gallery/gallery.elf", (char *)"file-image",
     CM_APP_CREATE | CM_APP_MEDIA, 0},
    {(char *)"浏览器", (char *)"Browser", (char *)"浏览网页和 HTTP 内容",
     (char *)"Browse web pages and HTTP content", (char *)"/apps/builtin/browser/browser.elf", (char *)"file",
     CM_APP_NETWORK, 0},
    {(char *)"Nut", (char *)"Nut", (char *)"脚本和自动化运行环境", (char *)"Script and automation runtime",
     (char *)"/apps/builtin/nut/nut.elf", (char *)"file-lines",
     CM_APP_DEV, 0},
    {(char *)"兼容终端", (char *)"Compat Terminal", (char *)"Linux 兼容层终端",
     (char *)"Linux compatibility terminal", (char *)"/apps/busyterm/busyterm.elf", (char *)"file-lines",
     CM_APP_DEV, 0},
};

static CtrlmenuAppCategoryEntry g_ctrlmenu_categories[] = {
    {(char *)"全部", (char *)"All", 0},
    {(char *)"常用", (char *)"Favorites", CM_APP_FAVORITE},
    {(char *)"系统", (char *)"System", CM_APP_SYSTEM},
    {(char *)"创作", (char *)"Create", CM_APP_CREATE},
    {(char *)"网络", (char *)"Network", CM_APP_NETWORK},
    {(char *)"开发", (char *)"Development", CM_APP_DEV},
    {(char *)"媒体", (char *)"Media", CM_APP_MEDIA},
};

static int g_app_showcase_category = 0;
static char   *g_last_launch_path = NULL;
static UINT64  g_last_launch_time = 0;

static int ctrlmenu_app_count()
{
    return (int)(sizeof(g_ctrlmenu_apps) / sizeof(g_ctrlmenu_apps[0]));
}

static int ctrlmenu_category_count()
{
    return (int)(sizeof(g_ctrlmenu_categories) / sizeof(g_ctrlmenu_categories[0]));
}

static char *ctrlmenu_app_title(const CtrlmenuAppEntry *app)
{
    return xj380_tr_lang(g_ctrlmenu_language, app->title_zh, app->title_en);
}

static char *ctrlmenu_app_desc(const CtrlmenuAppEntry *app)
{
    return xj380_tr_lang(g_ctrlmenu_language, app->desc_zh, app->desc_en);
}

static char *ctrlmenu_category_title(const CtrlmenuAppCategoryEntry *category)
{
    return xj380_tr_lang(g_ctrlmenu_language, category->title_zh, category->title_en);
}

static bool ctrlmenu_point_in_rect(int x, int y, int x1, int y1, int x2, int y2)
{
    return x >= x1 && x <= x2 && y >= y1 && y <= y2;
}

static void ctrlmenu_draw_card(int x1, int y1, int x2, int y2, UINT32 fill)
{
    xapi_DrawRect(ctrlmenu_draw_handle(), x1, y1, x2, y2, fill, true);
    xapi_DrawRect(ctrlmenu_draw_handle(), x1, y1, x2, y1 + 2, CTRLMENU_BLUE, true);
}

static void ctrlmenu_draw_app_icon(int x, int y, char *icon)
{
    xapi_DrawRect(ctrlmenu_draw_handle(), x, y, x + 39, y + 39, CTRLMENU_PANEL_SOFT, true);
    xapi_DrawFA(ctrlmenu_draw_handle(), x + 10, y + 9, 19, icon);
}

static void ctrlmenu_draw_app_card(const CtrlmenuAppEntry *app, int x1, int y1, int x2, int y2)
{
    ctrlmenu_draw_card(x1, y1, x2, y2, CTRLMENU_CARD);
    ctrlmenu_draw_app_icon(x1 + 14, y1 + 18, app->icon);
    xapi_DrawText(ctrlmenu_draw_handle(), x1 + 66, y1 + 14, ctrlmenu_app_title(app), 16, CTRLMENU_WHITE);
    xapi_DrawText(ctrlmenu_draw_handle(), x1 + 66, y1 + 46, ctrlmenu_app_desc(app), 11, CTRLMENU_TEXT_DIM);
}

static void ctrlmenu_draw_status_row(int x, int y, char *name, char *value)
{
    xapi_DrawText(ctrlmenu_draw_handle(), x, y, name, 11, CTRLMENU_TEXT_MUTED);
    xapi_DrawText(ctrlmenu_draw_handle(), x + 92, y, value, 11, CTRLMENU_WHITE);
}

static void ctrlmenu_format_memory(char *buffer, size_t size)
{
    if (buffer == NULL || size == 0) return;
    memset(buffer, 0, size);

    UINT64 memory_mib = xapi_GetMemorySize() / 1024;
    if (memory_mib >= 1024)
    {
        strcat(buffer, xcr_int2char(memory_mib / 1024));
        strcat(buffer, " GB");
    }
    else
    {
        strcat(buffer, xcr_int2char(memory_mib));
        strcat(buffer, " MB");
    }
}

static void ctrlmenu_format_resolution(char *buffer, size_t size)
{
    if (buffer == NULL || size == 0) return;
    memset(buffer, 0, size);
    strcat(buffer, xcr_int2char(win_width));
    strcat(buffer, " x ");
    strcat(buffer, xcr_int2char(win_height));
}

static void ctrlmenu_format_datetime(char *buffer, size_t size)
{
    if (buffer == NULL || size == 0) return;
    memset(buffer, 0, size);

    TimeType tm;
    xapi_GetTimeX(&tm);
    sprintf(buffer, "%d-%02u-%02u %02u:%02u", tm.tm_year, tm.tm_mon, tm.tm_mday, tm.tm_hour, tm.tm_min);
}

static void ctrlmenu_launch_app(const CtrlmenuAppEntry *app)
{
    if (app == NULL) return;

    UINT64 now = xapi_GetTimeNano();
    char *launch_key = app->path != NULL ? app->path : app->title_zh;
    if (g_last_launch_path == launch_key && now >= g_last_launch_time &&
        now - g_last_launch_time < 300000000ULL)
    {
        return;
    }
    g_last_launch_path = launch_key;
    g_last_launch_time = now;

    if (app->setting_page > 0)
    {
        cindex = 3;
        setting_cindex = app->setting_page;
        draw_background();
        return;
    }

    if (app->path != NULL) xj380_launch_desktop_entry(app->path, NULL);
}

static void ctrlmenu_home_app_rect(int index, int *x1, int *y1, int *x2, int *y2)
{
    int left   = 24;
    int right  = (int)win_width - 24;
    int top    = (win_height < 700) ? 300 : 312;
    int gap    = (win_height < 700) ? 10 : 16;
    int height = (win_height < 700) ? 72 : 82;
    int cols   = (win_width >= 1120) ? 3 : 2;
    int width  = (right - left - gap * (cols - 1)) / cols;

    *x1 = left + (index % cols) * (width + gap);
    *y1 = top + (index / cols) * (height + gap);
    *x2 = *x1 + width;
    *y2 = *y1 + height;
}

static bool ctrlmenu_app_visible_in_showcase(const CtrlmenuAppEntry *app)
{
    UINT32 category = g_ctrlmenu_categories[g_app_showcase_category].category;
    return category == 0 || (app->categories & category) != 0;
}

static void ctrlmenu_showcase_app_rect(int visible_index, int *x1, int *y1, int *x2, int *y2)
{
    int left   = 224;
    int right  = (int)win_width - 24;
    int top    = 202;
    int gap    = (win_height < 700) ? 8 : 14;
    int height = (win_height < 700) ? 62 : 86;
    int cols   = (right - left >= 900) ? 3 : 2;
    int width  = (right - left - gap * (cols - 1)) / cols;

    *x1 = left + (visible_index % cols) * (width + gap);
    *y1 = top + (visible_index / cols) * (height + gap);
    *x2 = *x1 + width;
    *y2 = *y1 + height;
}

void draw_background() { ctrlmenu_invalidate(CM_FULL); }

void draw_background_body() { ctrlmenu_invalidate(CM_BODY); }

void draw_background_time() { ctrlmenu_invalidate(CM_CLOCK); }

static void paint_header()
{
    xapi_DrawText(drawing_surface, 30, 18, cm_tr("控制中心", "Control Center"), 40, 0xffffffff);
    xapi_DrawRect(drawing_surface, 0, 116, win_width - 1, 120, 0x00a2e8ff, true);
    if (cindex == 1) xapi_DrawRect(drawing_surface, 280, 60, 386, 120, 0x00a2e8ff, true);
    else if (cindex == 2) xapi_DrawRect(drawing_surface, 386, 60, 544, 120, 0x00a2e8ff, true);
    else xapi_DrawRect(drawing_surface, 544, 60, 670, 120, 0x00a2e8ff, true);
    xapi_DrawText(drawing_surface, 312, 64, cm_tr("主页", "Home"), 16, 0xffffffff);
    xapi_DrawText(drawing_surface, 412, 64, cm_tr("应用陈列柜", "Apps"), 16, 0xffffffff);
    xapi_DrawText(drawing_surface, 576, 64, cm_tr("控制台", "Panel"), 16, 0xffffffff);
}

static void paint_clock()
{
    char time_str_buffer[64];
    memset(time_str_buffer, 0, 64);

    TimeType tm;
    xapi_GetTimeX(&tm);

    int wday_index = tm.tm_wday > 0 ? tm.tm_wday - 1 : 0;
    if (wday_index < 0 || wday_index > 6) wday_index = 0;
    if (g_ctrlmenu_language == XJ380_LANGUAGE_EN_US)
    {
        sprintf(time_str_buffer, "%04d-%02u-%02u %s %02u:%02u", tm.tm_year, tm.tm_mon, tm.tm_mday,
                wdaystr_table_en[wday_index], tm.tm_hour, tm.tm_min);
    }
    else
    {
        sprintf(time_str_buffer, "%d 年 %d 月 %d 日 %s %02u:%02u", tm.tm_year, tm.tm_mon, tm.tm_mday,
                wdaystr_table_zh[wday_index], tm.tm_hour, tm.tm_min);
    }
    xapi_DrawText(ctrlmenu_draw_handle(), 940, 44, time_str_buffer, 16, 0xffffffff);

}

void draw_mainpage()
{
    UserInfo user_info;
    memset(&user_info, 0, sizeof(user_info));
    xapi_GetCurrentUser(&user_info);

    char system_version[64];
    char memory_size[64];
    char resolution[64];
    char datetime[64];
    memset(system_version, 0, sizeof(system_version));
    xapi_GetSystemVersion(system_version);
    ctrlmenu_format_memory(memory_size, sizeof(memory_size));
    ctrlmenu_format_resolution(resolution, sizeof(resolution));
    ctrlmenu_format_datetime(datetime, sizeof(datetime));

    int user_x1 = 24;
    int user_y1 = 140;
    int user_x2 = 344;
    int user_y2 = 260;
    ctrlmenu_draw_card(user_x1, user_y1, user_x2, user_y2, CTRLMENU_PANEL);
    ctrlmenu_draw_app_icon(user_x1 + 18, user_y1 + 32, (char *)"user");
    xapi_DrawText(ctrlmenu_draw_handle(), user_x1 + 76, user_y1 + 24, cm_tr("当前账户", "Current Account"), 11, CTRLMENU_TEXT_DIM);
    xapi_DrawText(ctrlmenu_draw_handle(), user_x1 + 76, user_y1 + 54, user_info.name, 18, CTRLMENU_WHITE);

    int system_x1 = 368;
    int system_y1 = 140;
    int system_x2 = (int)win_width - 24;
    int system_y2 = 260;
    ctrlmenu_draw_card(system_x1, system_y1, system_x2, system_y2, CTRLMENU_PANEL);
    xapi_DrawText(ctrlmenu_draw_handle(), system_x1 + 18, system_y1 + 16, cm_tr("XJ380 操作系统", "XJ380 Operating System"),
                  18, CTRLMENU_WHITE);
    xapi_DrawText(ctrlmenu_draw_handle(), system_x1 + 18, system_y1 + 48, OS_VERSION, 11, CTRLMENU_TEXT_DIM);
    ctrlmenu_draw_status_row(system_x1 + 18, system_y1 + 80, cm_tr("系统版本", "System Version"), system_version);
    ctrlmenu_draw_status_row(system_x1 + 310, system_y1 + 80, cm_tr("内核版本", "Kernel Version"), (char *)KN_VERSION);

    xapi_DrawText(ctrlmenu_draw_handle(), 24, 282, cm_tr("常用入口", "Quick Access"), 16, CTRLMENU_WHITE);
    int home_apps[] = {0, 1, 2, 3, 4, 5};
    for (int i = 0; i < (int)(sizeof(home_apps) / sizeof(home_apps[0])); i++)
    {
        int x1, y1, x2, y2;
        ctrlmenu_home_app_rect(i, &x1, &y1, &x2, &y2);
        if (y2 < (int)win_height - 44) ctrlmenu_draw_app_card(&g_ctrlmenu_apps[home_apps[i]], x1, y1, x2, y2);
    }

    int info_y = (win_width >= 1120) ? 508 : 606;
    int info_x1 = 24;
    int info_x2 = (int)win_width - 24;
    if (info_y + 86 < (int)win_height - 50)
    {
        ctrlmenu_draw_card(info_x1, info_y, info_x2, info_y + 86, CTRLMENU_PANEL);
        xapi_DrawText(ctrlmenu_draw_handle(), info_x1 + 16, info_y + 14, cm_tr("系统状态", "System Status"), 16, CTRLMENU_WHITE);
        ctrlmenu_draw_status_row(info_x1 + 16, info_y + 48, cm_tr("运行内存", "Memory"), memory_size);
        ctrlmenu_draw_status_row(info_x1 + 260, info_y + 48, cm_tr("分辨率", "Resolution"), resolution);
        ctrlmenu_draw_status_row(info_x1 + 504, info_y + 48, cm_tr("当前时间", "Current Time"), datetime);
    }

    xapi_DrawRect(ctrlmenu_draw_handle(), 8, win_height - 38, win_width - 8, win_height - 8, 0x00a2e8ff, true);
    xapi_DrawText(ctrlmenu_draw_handle(), 16, win_height - 38, cm_tr("→ 返回桌面", "-> Back to Desktop"), 16, 0xffffffff);
}

void draw_app_showcase()
{
    xapi_DrawText(ctrlmenu_draw_handle(), 24, 136, cm_tr("应用陈列柜", "App Showcase"), 24, CTRLMENU_WHITE);
    xapi_DrawText(ctrlmenu_draw_handle(), 24, 176, cm_tr("选择分类或直接启动应用", "Choose a category or launch an app directly"),
                  11, CTRLMENU_TEXT_DIM);

    int category_x1 = 24;
    int category_x2 = 188;
    int category_y  = 220;
    for (int i = 0; i < ctrlmenu_category_count(); i++)
    {
        int y1 = category_y + i * 42;
        int y2 = y1 + 30;
        UINT32 color = (i == g_app_showcase_category) ? CTRLMENU_CARD_ACTIVE : CTRLMENU_CARD;
        xapi_DrawRect(ctrlmenu_draw_handle(), category_x1, y1, category_x2, y2, color, true);
        xapi_DrawText(ctrlmenu_draw_handle(), category_x1 + 14, y1 + 5, ctrlmenu_category_title(&g_ctrlmenu_categories[i]), 11,
                      CTRLMENU_WHITE);
    }

    int panel_x1 = 208;
    int panel_y1 = 136;
    int panel_x2 = (int)win_width - 24;
    int panel_y2 = (int)win_height - 24;
    ctrlmenu_draw_card(panel_x1, panel_y1, panel_x2, panel_y2, CTRLMENU_PANEL);
    xapi_DrawText(ctrlmenu_draw_handle(), panel_x1 + 16, panel_y1 + 14,
                  ctrlmenu_category_title(&g_ctrlmenu_categories[g_app_showcase_category]), 18, CTRLMENU_WHITE);
    xapi_DrawText(ctrlmenu_draw_handle(), panel_x1 + 16, panel_y1 + 48,
                  cm_tr("点击卡片启动应用；控制面板会在当前控制中心内打开。",
                        "Click a card to launch an app; Control Panel opens here."),
                  11, CTRLMENU_TEXT_DIM);

    int visible_index = 0;
    for (int i = 0; i < ctrlmenu_app_count(); i++)
    {
        if (!ctrlmenu_app_visible_in_showcase(&g_ctrlmenu_apps[i])) continue;

        int x1, y1, x2, y2;
        ctrlmenu_showcase_app_rect(visible_index, &x1, &y1, &x2, &y2);
        if (y2 < (int)win_height - 30)
        {
            ctrlmenu_draw_app_card(&g_ctrlmenu_apps[i], x1, y1, x2, y2);
        }
        visible_index++;
    }
}

bool ctrlmenu_handle_mainpage_click(int x, int y)
{
    if (x > 8 && y > (int)win_height - 38 && x < (int)win_width - 8 && y < (int)win_height - 8)
    {
        exit_cm = true;
        xapi_CloseWindow(handle);
        return true;
    }

    int home_apps[] = {0, 1, 2, 3, 4, 5};
    for (int i = 0; i < (int)(sizeof(home_apps) / sizeof(home_apps[0])); i++)
    {
        int x1, y1, x2, y2;
        ctrlmenu_home_app_rect(i, &x1, &y1, &x2, &y2);
        if (y2 < (int)win_height - 44 && ctrlmenu_point_in_rect(x, y, x1, y1, x2, y2))
        {
            ctrlmenu_launch_app(&g_ctrlmenu_apps[home_apps[i]]);
            return true;
        }
    }

    return false;
}

bool ctrlmenu_handle_app_showcase_click(int x, int y)
{
    int category_x1 = 24;
    int category_x2 = 188;
    int category_y  = 220;
    for (int i = 0; i < ctrlmenu_category_count(); i++)
    {
        int y1 = category_y + i * 42;
        int y2 = y1 + 30;
        if (ctrlmenu_point_in_rect(x, y, category_x1, y1, category_x2, y2))
        {
            g_app_showcase_category = i;
            draw_background_body();
            return true;
        }
    }

    int visible_index = 0;
    for (int i = 0; i < ctrlmenu_app_count(); i++)
    {
        if (!ctrlmenu_app_visible_in_showcase(&g_ctrlmenu_apps[i])) continue;

        int x1, y1, x2, y2;
        ctrlmenu_showcase_app_rect(visible_index, &x1, &y1, &x2, &y2);
        if (y2 < (int)win_height - 30 && ctrlmenu_point_in_rect(x, y, x1, y1, x2, y2))
        {
            ctrlmenu_launch_app(&g_ctrlmenu_apps[i]);
            return true;
        }
        visible_index++;
    }

    return false;
}

int setting_cindex = 1;

enum CtrlmenuInputTarget
{
    CM_INPUT_NONE,
    CM_INPUT_DEFAULT_APP,
    CM_INPUT_BACKGROUND,
    CM_INPUT_CTRL_BACKGROUND,
};

static char                charbox_buffer[256];
static UINT64              charbox_input_id       = 0;
static CtrlmenuInputTarget charbox_target         = CM_INPUT_NONE;
static int                 charbox_default_app_id = -1;

static bool save_default_app_path(int id, const char *path)
{
    if (id < 0 || id >= 1024 || path == NULL) return false;

    UserInfo user;
    xapi_GetCurrentUser(&user);
    char runfile_path[256];
    snprintf(runfile_path, sizeof(runfile_path), "/users/%s/runfile.dat", user.name);
    XFILE *file = xapi_OpenFile(runfile_path);
    if (file == NULL || file->buffer == NULL || file->length < sizeof(RunfileSettings_Format))
    {
        if (file != NULL) xapi_CloseFile(file);
        return false;
    }

    RunfileSettings_Format *settings = (RunfileSettings_Format *)file->buffer;
    strncpy(settings->items[id].runpath, path, sizeof(settings->items[id].runpath) - 1);
    settings->items[id].runpath[sizeof(settings->items[id].runpath) - 1] = '\0';
    xapi_CloseFile(file);
    return true;
}

static bool create_input_box(const char *initial_value, CtrlmenuInputTarget target,
                             int default_app_id)
{
    if (dont_refresh || target == CM_INPUT_NONE) return false;

    memset(charbox_buffer, 0, sizeof(charbox_buffer));
    if (initial_value != NULL)
    {
        strncpy(charbox_buffer, initial_value, sizeof(charbox_buffer) - 1);
    }

    dont_refresh = true;
    charbox_target = target;
    charbox_default_app_id = default_app_id;
    draw_background_body();
    return true;
}

void delete_input_box(bool save)
{
    if (!dont_refresh) return;

    if (save) xapi_GetTextInputBox(charbox_input_id, charbox_buffer);
    charbox_input_id = 0;

    CtrlmenuInputTarget target         = charbox_target;
    int                 default_app_id = charbox_default_app_id;
    charbox_target                     = CM_INPUT_NONE;
    charbox_default_app_id = -1;

    if (save)
    {
        if (target == CM_INPUT_DEFAULT_APP) save_default_app_path(default_app_id, charbox_buffer);
        else if (target == CM_INPUT_BACKGROUND) set_background_file_path(charbox_buffer);
        else if (target == CM_INPUT_CTRL_BACKGROUND) set_ctrlmenu_background_file_path(charbox_buffer);
    }

    dont_refresh = false;
    draw_background_body();
}

enum CmJsonSettingType
{
    CM_JSON_STRING,
    CM_JSON_NUMBER,
    CM_JSON_BOOL,
};

struct CmJsonSetting
{
    char               key[64];
    CmJsonSettingType  type;
    char               string_value[512];
    double             number_value;
    bool               bool_value;
};

static const char *CM_SETTINGS_JSON_SUFFIX = "/settings.json";
static const char *CM_LEGACY_SETTINGS_SUFFIX = "/settings.dat";
static const int   CM_MAX_JSON_SETTINGS = 128;
static CmJsonSetting g_json_settings[CM_MAX_JSON_SETTINGS];
static int            g_json_setting_count = 0;
static bool           g_json_settings_loaded = false;

static void make_settings_path(char *path, size_t path_size)
{
    if (path == NULL || path_size == 0) return;

    UserInfo usif;
    memset(&usif, 0, sizeof(usif));
    xapi_GetCurrentUser(&usif);

    memset(path, 0, path_size);
    snprintf(path, path_size, "/users/%s%s", usif.name, CM_SETTINGS_JSON_SUFFIX);
}

static int cm_json_find_setting(const char *name)
{
    if (name == NULL) return -1;
    for (int i = 0; i < g_json_setting_count; i++)
    {
        if (strcmp(g_json_settings[i].key, name) == 0) return i;
    }
    return -1;
}

static void cm_json_set_default(CmJsonSetting *setting, const char *name)
{
    if (setting == NULL || name == NULL) return;
    memset(setting, 0, sizeof(*setting));
    strncpy(setting->key, name, sizeof(setting->key) - 1);
    if (strcmp(name, "background") == 0)
    {
        setting->type = CM_JSON_STRING;
        strcpy(setting->string_value, "/system/resources/image/background2.png");
    }
    else if (strcmp(name, "ctrlmenu_background") == 0)
    {
        setting->type = CM_JSON_STRING;
        strcpy(setting->string_value, "/system/resources/image/background3.png");
    }
    else if (strcmp(name, "timezone") == 0)
    {
        setting->type = CM_JSON_NUMBER;
        setting->number_value = 8;
    }
    else if (strcmp(name, "language") == 0)
    {
        setting->type = CM_JSON_NUMBER;
        setting->number_value = XJ380_LANGUAGE_ZH_CN;
    }
    else if (strcmp(name, "show_hardware_usage") == 0)
    {
        setting->type = CM_JSON_BOOL;
        setting->bool_value = true;
    }
    else if (strcmp(name, "keyboard_layout") == 0)
    {
        setting->type = CM_JSON_NUMBER;
        setting->number_value = 0;
    }
    else if (strcmp(name, "keyboard_repeat_rate") == 0)
    {
        setting->type = CM_JSON_NUMBER;
        setting->number_value = 40;
    }
    else if (strcmp(name, "keyboard_repeat_delay") == 0)
    {
        setting->type = CM_JSON_NUMBER;
        setting->number_value = 500;
    }
    else if (strcmp(name, "keyboard_long_press") == 0)
    {
        setting->type = CM_JSON_NUMBER;
        setting->number_value = 500;
    }
    else if (strcmp(name, "mouse_pointer_speed") == 0)
    {
        setting->type = CM_JSON_NUMBER;
        setting->number_value = 100;
    }
    else if (strcmp(name, "mouse_double_click") == 0)
    {
        setting->type = CM_JSON_NUMBER;
        setting->number_value = XJ380_MOUSE_DOUBLE_CLICK_DEFAULT_MS;
    }
    else
    {
        setting->type = CM_JSON_BOOL;
        setting->bool_value = false;
    }
}

static int cm_json_add_setting(const char *name)
{
    if (name == NULL || *name == '\0' || g_json_setting_count >= CM_MAX_JSON_SETTINGS) return -1;
    int index = g_json_setting_count++;
    cm_json_set_default(&g_json_settings[index], name);
    return index;
}

static bool cm_json_save();

static char *cm_read_file(const char *path, size_t *length_out)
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

static bool cm_json_load()
{
    if (g_json_settings_loaded) return true;
    g_json_settings_loaded = true;
    g_json_setting_count = 0;

    char path[256];
    make_settings_path(path, sizeof(path));
    size_t text_length = 0;
    char *text = cm_read_file(path, &text_length);
    if (!text && errno != ENOENT)
    {
        // Never turn an unread settings file into writable defaults. A later
        // grant must reload it before changing any key.
        g_json_settings_loaded = false;
        return false;
    }

    bool json_needs_save = false;
    if (text != NULL)
    {
        xapi_JsonDocument document;
        memset(&document, 0, sizeof(document));
        if (xapi_parseJson(text, &document) == XAPI_JSON_PARSE_OK && document.root != NULL &&
            document.root->type == XAPI_JSON_VALUE_OBJECT)
        {
            for (xapi_JsonObjectEntry *entry = document.root->as.objectValue; entry != NULL; entry = entry->next)
            {
                if (entry->key == NULL || entry->value == NULL || cm_json_find_setting(entry->key) >= 0) continue;
                int index = cm_json_add_setting(entry->key);
                if (index < 0) break;
                CmJsonSetting *setting = &g_json_settings[index];
                xapi_JsonValue *value = entry->value;
                if (value->type == XAPI_JSON_VALUE_STRING && value->as.stringValue != NULL)
                {
                    setting->type = CM_JSON_STRING;
                    strncpy(setting->string_value, value->as.stringValue, sizeof(setting->string_value) - 1);
                }
                else if (value->type == XAPI_JSON_VALUE_NUMBER)
                {
                    setting->type = CM_JSON_NUMBER;
                    setting->number_value = value->as.numberValue;
                }
                else if (value->type == XAPI_JSON_VALUE_BOOL)
                {
                    setting->type = CM_JSON_BOOL;
                    setting->bool_value = value->as.boolValue != 0;
                }
            }
        }
        xapi_freeJsonDocument(&document);
        free(text);
    }

    // Import the legacy binary settings once. JSON values always win; the
    // binary file only supplies keys that are absent from the JSON object.
    char legacy_path[256];
    UserInfo user;
    memset(&user, 0, sizeof(user));
    xapi_GetCurrentUser(&user);
    memset(legacy_path, 0, sizeof(legacy_path));
    snprintf(legacy_path, sizeof(legacy_path), "/users/%s%s", user.name, CM_LEGACY_SETTINGS_SUFFIX);
    bool legacy_valid = false;
    char legacy_background_value[256];
    memset(legacy_background_value, 0, sizeof(legacy_background_value));
    size_t legacy_length = 0;
    char *legacy_buffer = cm_read_file(legacy_path, &legacy_length);
    if (legacy_buffer != NULL)
    {
        if (legacy_length >= sizeof(SettingsDataFileFormat))
        {
            legacy_valid = true;
            SettingsDataFileFormat *old = (SettingsDataFileFormat *)legacy_buffer;
            memcpy(legacy_background_value, old->BackgroundFilePath, sizeof(old->BackgroundFilePath));
            legacy_background_value[sizeof(legacy_background_value) - 1] = '\0';
            int index = cm_json_find_setting("background");
            if (index < 0)
            {
                index = cm_json_add_setting("background");
                if (index >= 0)
                {
                    g_json_settings[index].type = CM_JSON_STRING;
                    memset(g_json_settings[index].string_value, 0,
                           sizeof(g_json_settings[index].string_value));
                    strncpy(g_json_settings[index].string_value, legacy_background_value,
                            sizeof(g_json_settings[index].string_value) - 1);
                    json_needs_save = true;
                }
            }

            index = cm_json_find_setting("timezone");
            if (index < 0)
            {
                index = cm_json_add_setting("timezone");
                if (index >= 0)
                {
                    g_json_settings[index].type = CM_JSON_NUMBER;
                    g_json_settings[index].number_value = old->ClockHourOffset;
                    json_needs_save = true;
                }
            }

            index = cm_json_find_setting("language");
            if (index < 0)
            {
                index = cm_json_add_setting("language");
                if (index >= 0)
                {
                    g_json_settings[index].type = CM_JSON_NUMBER;
                    g_json_settings[index].number_value = xj380_normalize_language(old->Language);
                    json_needs_save = true;
                }
            }
        }
        free(legacy_buffer);
    }

    if (legacy_valid && (!json_needs_save || cm_json_save())) xapi_DeleteFile(legacy_path);
    return true;
}

static void cm_json_escape_string(const char *value, char *buffer, size_t size)
{
    size_t position = 0;
    if (size == 0) return;
    buffer[0] = '\0';
    for (const char *p = value != NULL ? value : ""; *p != '\0' && position + 1 < size; p++)
    {
        const char *escaped = NULL;
        char one[2] = {*p, '\0'};
        switch (*p)
        {
        case '\\': escaped = "\\\\"; break;
        case '"': escaped = "\\\""; break;
        case '\n': escaped = "\\n"; break;
        case '\r': escaped = "\\r"; break;
        case '\t': escaped = "\\t"; break;
        default: escaped = one; break;
        }
        size_t length = strlen(escaped);
        if (position + length >= size) break;
        memcpy(buffer + position, escaped, length);
        position += length;
        buffer[position] = '\0';
    }
}

static bool cm_json_append(char *buffer, size_t capacity, size_t *position, const char *value)
{
    if (buffer == NULL || position == NULL || value == NULL || *position >= capacity) return false;
    size_t length = strlen(value);
    if (length >= capacity - *position) return false;
    memcpy(buffer + *position, value, length);
    *position += length;
    buffer[*position] = '\0';
    return true;
}

static bool cm_json_save()
{
    char path[256];
    make_settings_path(path, sizeof(path));

    size_t capacity = 2;
    for (int i = 0; i < g_json_setting_count; i++)
    {
        size_t key_length = strlen(g_json_settings[i].key);
        size_t value_length = g_json_settings[i].type == CM_JSON_STRING ? strlen(g_json_settings[i].string_value) : 32;
        capacity += key_length * 2 + value_length * 2 + 16;
    }
    char *text = (char *)malloc(capacity);
    if (text == NULL) return false;

    size_t position = 0;
    text[0] = '\0';
    if (!cm_json_append(text, capacity, &position, "{"))
    {
        free(text);
        return false;
    }
    for (int i = 0; i < g_json_setting_count; i++)
    {
        CmJsonSetting *setting = &g_json_settings[i];
        char escaped[1024];
        if (i != 0 && !cm_json_append(text, capacity, &position, ","))
        {
            free(text);
            return false;
        }
        cm_json_escape_string(setting->key, escaped, sizeof(escaped));
        if (!cm_json_append(text, capacity, &position, "\"") ||
            !cm_json_append(text, capacity, &position, escaped) ||
            !cm_json_append(text, capacity, &position, "\":"))
        {
            free(text);
            return false;
        }
        if (setting->type == CM_JSON_STRING)
        {
            cm_json_escape_string(setting->string_value, escaped, sizeof(escaped));
            if (!cm_json_append(text, capacity, &position, "\"") ||
                !cm_json_append(text, capacity, &position, escaped) ||
                !cm_json_append(text, capacity, &position, "\""))
            {
                free(text);
                return false;
            }
        }
        else if (setting->type == CM_JSON_NUMBER)
        {
            char number[32];
            int_to_string((int)setting->number_value, number, sizeof(number));
            if (!cm_json_append(text, capacity, &position, number))
            {
                free(text);
                return false;
            }
        }
        else
        {
            if (!cm_json_append(text, capacity, &position, setting->bool_value ? "true" : "false"))
            {
                free(text);
                return false;
            }
        }
    }
    if (!cm_json_append(text, capacity, &position, "}"))
    {
        free(text);
        return false;
    }

    if (xj380_ensure_file_access(path, XFA_WRITE | XFA_CREATE) < 0) return false;
    int fd = open(path, O_CREAT | O_TRUNC | O_WRONLY, 0644);
    if (fd < 0)
    {
        free(text);
        return false;
    }

    size_t written_total = 0;
    while (written_total < position)
    {
        ssize_t written = write(fd, text + written_total, position - written_total);
        if (written <= 0)
        {
            close(fd);
            free(text);
            return false;
        }
        written_total += (size_t)written;
    }
    bool success = fsync(fd) == 0;
    if (close(fd) != 0) success = false;
    free(text);
    return success;
}

static bool cm_prepare_settings_write()
{
    char path[256];
    make_settings_path(path, sizeof(path));
    if (xj380_ensure_file_access(path, XFA_READ | XFA_WRITE | XFA_CREATE) < 0)
    {
        xapi_SendAppMessage("设置 / Settings", "未获得设置权限，修改未保存 / Settings access denied; changes were not saved");
        return false;
    }
    return cm_json_load();
}

static void cm_settings_save_failed()
{
    xapi_SendAppMessage("设置 / Settings", "设置保存失败，原值已保留 / Save failed; the previous value was kept");
}

static int cm_json_ensure_setting(const char *name)
{
    if (!cm_json_load()) return -1;
    int index = cm_json_find_setting(name);
    if (index >= 0) return index;
    index = cm_json_add_setting(name);
    if (index >= 0) cm_json_save();
    return index;
}

bool read_settings_dynamic_value(const char *name, char *buffer, size_t size)
{
    if (name == NULL || buffer == NULL || size == 0) return false;
    buffer[0] = '\0';
    int index = cm_json_ensure_setting(name);
    if (index < 0) return false;
    CmJsonSetting *setting = &g_json_settings[index];
    if (setting->type == CM_JSON_STRING) strncpy(buffer, setting->string_value, size - 1);
    else if (setting->type == CM_JSON_NUMBER) int_to_string((int)setting->number_value, buffer, (int)size);
    else strcpy(buffer, setting->bool_value ? "1" : "0");
    buffer[size - 1] = '\0';
    return true;
}

bool read_settings_bool(const char *name, bool default_value)
{
    char value[64];
    if (!read_settings_dynamic_value(name, value, sizeof(value))) return default_value;
    return strcmp(value, "1") == 0 || strcmp(value, "true") == 0 || strcmp(value, "on") == 0;
}

void change_settings_bool(const char *name, bool value)
{
    if (!cm_prepare_settings_write()) return;
    int index = cm_json_ensure_setting(name);
    if (index < 0) return;
    CmJsonSetting previous = g_json_settings[index];
    g_json_settings[index].type = CM_JSON_BOOL;
    g_json_settings[index].bool_value = value;
    if (!cm_json_save()) { g_json_settings[index] = previous; cm_settings_save_failed(); }
}

static void cm_json_set_string(const char *name, const char *value)
{
    if (!cm_prepare_settings_write()) return;
    int index = cm_json_ensure_setting(name);
    if (index < 0) return;
    CmJsonSetting previous = g_json_settings[index];
    g_json_settings[index].type = CM_JSON_STRING;
    memset(g_json_settings[index].string_value, 0, sizeof(g_json_settings[index].string_value));
    strncpy(g_json_settings[index].string_value, value != NULL ? value : "",
            sizeof(g_json_settings[index].string_value) - 1);
    if (!cm_json_save()) { g_json_settings[index] = previous; cm_settings_save_failed(); }
}

static double cm_json_get_number(const char *name, double default_value)
{
    int index = cm_json_ensure_setting(name);
    if (index < 0) return default_value;
    CmJsonSetting *setting = &g_json_settings[index];
    if (setting->type == CM_JSON_NUMBER) return setting->number_value;
    if (setting->type == CM_JSON_BOOL) return setting->bool_value ? 1 : 0;
    return atoi(setting->string_value);
}

static bool cm_json_set_number(const char *name, double value)
{
    if (!cm_prepare_settings_write()) return false;
    int index = cm_json_ensure_setting(name);
    if (index < 0) return false;
    CmJsonSetting previous = g_json_settings[index];
    g_json_settings[index].type = CM_JSON_NUMBER;
    g_json_settings[index].number_value = value;
    if (cm_json_save()) return true;
    g_json_settings[index] = previous;
    cm_settings_save_failed();
    return false;
}

void change_settings_number(const char *name, int value)
{
    cm_json_set_number(name, value);
}

void change_setting_apps(int id)
{
    if (id < 0 || id >= 1024 || charbox_input_id != 0) return;

    char current_path[256];
    memset(current_path, 0, sizeof(current_path));
    UserInfo user;
    xapi_GetCurrentUser(&user);
    char runfile_path[256];
    snprintf(runfile_path, sizeof(runfile_path), "/users/%s/runfile.dat", user.name);
    XFILE *file = xapi_OpenFile(runfile_path);
    if (file != NULL && file->buffer != NULL && file->length >= sizeof(RunfileSettings_Format))
    {
        RunfileSettings_Format *settings = (RunfileSettings_Format *)file->buffer;
        strncpy(current_path, settings->items[id].runpath, sizeof(current_path) - 1);
    }
    if (file != NULL) xapi_CloseFile(file);

    create_input_box(current_path, CM_INPUT_DEFAULT_APP, id);
}

void change_setting_background()
{
    if (charbox_input_id != 0) return;

    char *background = get_background_file_path();
    create_input_box(background, CM_INPUT_BACKGROUND, -1);
}

void change_setting_ctrlmenu_background()
{
    if (charbox_input_id != 0) return;

    char *background = get_ctrlmenu_background_file_path();
    create_input_box(background, CM_INPUT_CTRL_BACKGROUND, -1);
}

void change_settings_background_path(const char *path)
{
    if (path == NULL) return;
    cm_json_set_string("background", path);
}

void change_settings_ctrlmenu_background_path(const char *path)
{
    if (path == NULL) return;
    cm_json_set_string("ctrlmenu_background", path);
}

int read_settings_time_offset()
{
    return (int)cm_json_get_number("timezone", 8);
}

void change_clock_offset_minutes(int value)
{
    int offset = (int)cm_json_get_number("timezone_minutes", 8 * 60);
    offset += value;
    while (offset < -12 * 60) offset += 24 * 60;
    while (offset >= 14 * 60) offset -= 24 * 60;
    cm_json_set_number("timezone_minutes", offset);
    cm_json_set_number("timezone", offset / 60);
    xapi_FlushTime();
    draw_background_body();
}

void change_clock_hour_offset(int value)
{
    int offset = (int)cm_json_get_number("timezone", 8);
    offset = (offset + value) % 24;
    if (offset < 0) offset += 24;
    cm_json_set_number("timezone", offset);

    xapi_FlushTime();
    draw_background_body();
}

int read_settings_language()
{
    return xj380_normalize_language((int)cm_json_get_number("language", XJ380_LANGUAGE_ZH_CN));
}

void change_settings_language(int language)
{
    int normalized = xj380_normalize_language(language);
    if (!cm_json_set_number("language", normalized)) return;
    g_ctrlmenu_language = normalized;
    draw_background();
}

char background_file_path[256];

void set_background_file_path(const char *path)
{
    if (path == NULL) return;
    change_settings_background_path(path);
    draw_background_body();
}

void set_ctrlmenu_background_file_path(const char *path)
{
    if (path == NULL) return;
    change_settings_ctrlmenu_background_path(path);
    draw_background_body();
}

char *get_background_file_path()
{
    if (!read_settings_dynamic_value("background", background_file_path, sizeof(background_file_path)))
        strcpy(background_file_path, "/system/resources/image/background2.png");
    return background_file_path;
}

char ctrlmenu_background_file_path[256];

char *get_ctrlmenu_background_file_path()
{
    if (!read_settings_dynamic_value("ctrlmenu_background", ctrlmenu_background_file_path,
                                     sizeof(ctrlmenu_background_file_path)))
        strcpy(ctrlmenu_background_file_path, CTRLMENU_CONFIG_BACKGROUND);
    return ctrlmenu_background_file_path;
}

static void paint_input_dialog()
{
    ctrlmenu_reset_controls(); // Underlying controls must not receive modal input.
    int x = (int)win_width / 2 - 300, y = (int)win_height / 2 - 50;
    xapi_DrawRect(drawing_surface, x, y, x + 600, y + 100, 0x007accff, true);
    xapi_DrawText(drawing_surface, x + 8, y + 4, cm_tr("输入新的值：", "Enter a new value:"), 11, 0xffffffff);
    ctrlmenu_control(XPAINT_BUTTON, 114514, x + 542, y + 68, cm_tr("取消", "Cancel"));
    ctrlmenu_control(XPAINT_BUTTON, 114515, x + 484, y + 68, cm_tr("确定", "OK"));
    XPaintControl *input = ctrlmenu_control(XPAINT_TEXT_INPUT, 1400000, x + 8, y + 38, charbox_buffer);
    if (input) { input->width = 584; input->flags = XPAINT_CONTROL_FOCUS; }
}

void ctrlmenu_render_pending()
{
    if (!pending_damage) return;
    unsigned damage = pending_damage;
    pending_damage = 0;
    // The fixed header has no clock area on narrow displays. Consume that
    // invalidation without repeatedly retrying an empty/out-of-bounds frame.
    if (win_width <= 948 || win_height <= 68) damage &= ~CM_CLOCK;
    if (!damage) return;
    INT64 surface = xapi_BeginPaint(handle, win_width, win_height);
    if (surface <= 0) { pending_damage |= damage; return; }
    drawing_surface = (HDLE)surface;
    bool content = damage & (CM_FULL | CM_BODY | CM_CONTENT);
    bool full = damage & CM_FULL;
    int x1 = 0, y1 = full ? 0 : 121, x2 = (int)win_width, y2 = (int)win_height;
    if (!content) { x1 = 900; y1 = 18; x2 -= 8; y2 = 68; }
    else if (!(damage & (CM_FULL | CM_BODY)) && cindex == 3) x1 = (int)(win_width / 10 * 3) + 16;
    bool okay = restore_background(x1, y1, x2, y2);
    g_ctrlmenu_language = read_settings_language();
    about_memory_show_mb = read_settings_bool("memory_mb", about_memory_show_mb);
    if (full) paint_header();
    if (full || !content) paint_clock();
    if (content)
    {
        ctrlmenu_settings_sync_inputs();
        ctrlmenu_reset_controls();
        if (cindex == 1) draw_mainpage();
        else if (cindex == 2) draw_app_showcase();
        else
        {
            ctrlmenu_settings_prepare_data(damage & (CM_FULL | CM_BODY));
            draw_setting(x1 == 0);
        }
        if (dont_refresh) paint_input_dialog();
        okay = okay && frame_controls_valid &&
               xapi_PaintControls(handle, drawing_surface, frame_controls, frame_control_count) == 0;
    }
    xapi_RefreshPartWindow(drawing_surface, x1, y1, x2, y2);
    if (content && (damage & CM_CLOCK) && !full)
    {
        okay = restore_background(900, 18, (int)win_width - 8, 68) && okay;
        paint_clock();
        xapi_RefreshPartWindow(drawing_surface, 900, 18, win_width - 8, 68);
    }
    if (!okay) xapi_CancelPaint(handle, drawing_surface);
    else okay = xapi_EndPaint(handle, drawing_surface) == 0;
    drawing_surface = 0;
    if (!okay) pending_damage |= damage;
    else if (content)
    {
        ctrlmenu_settings_controls_committed();
        charbox_input_id = dont_refresh ? ctrlmenu_control_id(1400000) : 0;
    }
}
