#include <x3api.h>
#include <libsys.h>
#include <krlibc.h>
#include "cm_proto.h"
#include "../../kernel/build_settings.h"


int cindex = 1;

bool dont_refresh = false;
bool about_memory_show_mb = false;
static int g_ctrlmenu_language = XJ380_LANGUAGE_ZH_CN;

static XCOLORA *ctrlmenu_background_cache = NULL;
static UINT64   ctrlmenu_background_width = 0;
static UINT64   ctrlmenu_background_height = 0;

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

static void draw_background_region(UINT64 refresh_x1, UINT64 refresh_y1, UINT64 refresh_x2, UINT64 refresh_y2);

static char *cm_tr(const char *zh_cn, const char *en_us)
{
    return xj380_tr_lang(g_ctrlmenu_language, zh_cn, en_us);
}

void init_ctrlmenu_background_cache()
{
    if (win_width == 0 || win_height == 0) return;
    if (ctrlmenu_background_cache != NULL && ctrlmenu_background_width == win_width &&
        ctrlmenu_background_height == win_height)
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

    if (!xapi_LoadPicture(ctrlmenu_background_cache, (UINT32)win_width, (UINT32)win_height,
                          (char *)"/system/resources/image/background3.png"))
    {
        free(ctrlmenu_background_cache);
        ctrlmenu_background_cache = NULL;
        ctrlmenu_background_width = 0;
        ctrlmenu_background_height = 0;
        return;
    }

    ctrlmenu_background_width = win_width;
    ctrlmenu_background_height = win_height;
}

static int ctrlmenu_read_text_file(const char *path, char *buffer, size_t size)
{
    if (path == NULL || buffer == NULL || size == 0) return -1;

    int fd = (int)enter_syscall(SYS_OPEN, (uint64_t)path, 0, 0, 0, 0, 0);
    if (fd < 0) return -1;

    int got = read(fd, buffer, size - 1);
    close(fd);
    if (got < 0) return -1;

    buffer[got] = '\0';
    return got;
}

static void ctrlmenu_draw_network_status()
{
    static char nm_status_path[] = "/run/NetworkManager/status";
    char        status_text[512];
    memset(status_text, 0, sizeof(status_text));

    xapi_DrawText(handle, win_width / 10 * 3 + 24, 128, "NetworkManager", 16, 0xffffffff);
    xapi_DrawText(handle, win_width / 10 * 3 + 24, 156, "/run/NetworkManager/status", 11, 0xffc8f7ff);

    int got = ctrlmenu_read_text_file(nm_status_path, status_text, sizeof(status_text));
    if (got <= 0)
    {
        xapi_DrawText(handle, win_width / 10 * 3 + 24, 196,
                      cm_tr("网络运行态不可用。", "Network runtime status is unavailable."), 11, 0xffffffff);
        return;
    }

    int   y          = 196;
    char *cursor     = status_text;
    char  line[160];
    while (*cursor != '\0' && y < (int)win_height - 24)
    {
        size_t len = 0;
        while (cursor[len] != '\0' && cursor[len] != '\n' && len + 1 < sizeof(line))
        {
            line[len] = cursor[len];
            len++;
        }
        line[len] = '\0';

        if (cursor[len] == '\n') cursor += len + 1;
        else cursor += len;

        if (line[0] == '\0') continue;

        uint32_t color = 0xffffffff;
        char     draw_line[160];
        memset(draw_line, 0, sizeof(draw_line));

        if (line[0] == '[')
        {
            color = 0x00a2e8ff;
            size_t line_len = strlen(line);
            if (line_len >= 2 && line[line_len - 1] == ']')
            {
                strncpy(draw_line, line + 1, MIN(line_len - 2, sizeof(draw_line) - 1));
            }
            else
            {
                strncpy(draw_line, line, sizeof(draw_line) - 1);
            }
        }
        else
        {
            strncpy(draw_line, line, sizeof(draw_line) - 1);
        }

        xapi_DrawText(handle, win_width / 10 * 3 + 24, y, draw_line, 11, color);
        y += 24;
    }
}

static const UINT32 CTRLMENU_BLUE        = 0x00a2e8ff;
static const UINT32 CTRLMENU_PANEL       = 0x12324af2;
static const UINT32 CTRLMENU_PANEL_SOFT  = 0x1d4c69ee;
static const UINT32 CTRLMENU_CARD        = 0x173c58e8;
static const UINT32 CTRLMENU_CARD_ACTIVE = 0x00a2e8ff;
static const UINT32 CTRLMENU_WHITE       = 0xffffffff;
static const UINT32 CTRLMENU_TEXT_DIM    = 0xffc8f7ff;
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
     (char *)"Browse disks, user folders and system files", (char *)"/apps/system/fmanager.elf",
     (char *)"folder-open", CM_APP_FAVORITE | CM_APP_SYSTEM, 0},
    {(char *)"终端", (char *)"Terminal", (char *)"打开原生命令行 Shell", (char *)"Open the native command shell",
     (char *)"/apps/system/shell.elf", (char *)"file-lines",
     CM_APP_FAVORITE | CM_APP_SYSTEM | CM_APP_DEV, 0},
    {(char *)"任务管理器", (char *)"Task Manager", (char *)"查看进程、窗口和系统任务",
     (char *)"View processes, windows and system tasks", (char *)"/apps/system/taskmgr.elf", (char *)"gear",
     CM_APP_FAVORITE | CM_APP_SYSTEM, 0},
    {(char *)"控制面板", (char *)"Control Panel", (char *)"账户、外观、网络、时间与设备",
     (char *)"Accounts, appearance, network, time and devices", NULL, (char *)"gear",
     CM_APP_FAVORITE | CM_APP_SYSTEM, 1},
    {(char *)"关于 XJ380", (char *)"About XJ380", (char *)"查看系统版本和版权信息",
     (char *)"View system version and copyright", (char *)"/apps/system/xjver.elf", (char *)"user",
     CM_APP_FAVORITE | CM_APP_SYSTEM, 0},
    {(char *)"计算器", (char *)"Calculator", (char *)"基础计算工具", (char *)"Basic calculator",
     (char *)"/apps/builtin/calc.elf", (char *)"file",
     CM_APP_FAVORITE, 0},
    {(char *)"文本编辑器", (char *)"Text Editor", (char *)"编辑文本和配置文件",
     (char *)"Edit text and configuration files", (char *)"/apps/builtin/texter.elf", (char *)"markdown",
     CM_APP_FAVORITE | CM_APP_CREATE | CM_APP_DEV, 0},
    {(char *)"图片查看器", (char *)"Image Viewer", (char *)"查看图片文件", (char *)"View image files",
     (char *)"/apps/builtin/picturer.elf", (char *)"file-image",
     CM_APP_CREATE | CM_APP_MEDIA, 0},
    {(char *)"浏览器", (char *)"Browser", (char *)"浏览网页和 HTTP 内容",
     (char *)"Browse web pages and HTTP content", (char *)"/apps/builtin/browser.elf", (char *)"file",
     CM_APP_NETWORK, 0},
    {(char *)"Nut", (char *)"Nut", (char *)"脚本和自动化运行环境", (char *)"Script and automation runtime",
     (char *)"/apps/builtin/nut.elf", (char *)"file-lines",
     CM_APP_DEV, 0},
    {(char *)"兼容终端", (char *)"Compat Terminal", (char *)"Linux 兼容层终端",
     (char *)"Linux compatibility terminal", (char *)"/apps/busyterm.elf", (char *)"file-lines",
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
    xapi_DrawRect(handle, x1, y1, x2, y2, fill, true);
    xapi_DrawRect(handle, x1, y1, x2, y1 + 2, CTRLMENU_BLUE, true);
}

static void ctrlmenu_draw_app_icon(int x, int y, char *icon)
{
    xapi_DrawRect(handle, x, y, x + 39, y + 39, CTRLMENU_PANEL_SOFT, true);
    xapi_DrawFA(handle, x + 10, y + 9, 19, icon);
}

static void ctrlmenu_draw_app_card(const CtrlmenuAppEntry *app, int x1, int y1, int x2, int y2)
{
    ctrlmenu_draw_card(x1, y1, x2, y2, CTRLMENU_CARD);
    ctrlmenu_draw_app_icon(x1 + 14, y1 + 18, app->icon);
    xapi_DrawText(handle, x1 + 66, y1 + 14, ctrlmenu_app_title(app), 16, CTRLMENU_WHITE);
    xapi_DrawText(handle, x1 + 66, y1 + 46, ctrlmenu_app_desc(app), 11, CTRLMENU_TEXT_DIM);
}

static void ctrlmenu_draw_status_row(int x, int y, char *name, char *value)
{
    xapi_DrawText(handle, x, y, name, 11, CTRLMENU_TEXT_MUTED);
    xapi_DrawText(handle, x + 92, y, value, 11, CTRLMENU_WHITE);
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

    if (app->path != NULL) xapi_Run(app->path);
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

void draw_background()
{
    draw_background_region(0, 0, win_width, win_height);
}

void draw_background_body()
{
    draw_background_region(0, 121, win_width, win_height);
}

void draw_background_time()
{
    draw_background_region(900, 18, win_width - 8, 68);
}

static void draw_background_region(UINT64 refresh_x1, UINT64 refresh_y1, UINT64 refresh_x2, UINT64 refresh_y2)
{
    if (dont_refresh) return;
    g_ctrlmenu_language = read_settings_language();

    xapi_DrawRect(handle, 0, 0, win_width - 1, win_height - 1, 0x4d4d4dea, true);
    if (ctrlmenu_background_cache != NULL && ctrlmenu_background_width == win_width &&
        ctrlmenu_background_height == win_height)
    {
        xapi_WriteBufferA(handle, 0, 0, (UINT32)win_width, (UINT32)win_height, ctrlmenu_background_cache);
    }
    else
    {
        xapi_DrawPicture(handle, 0, 0, win_width, win_height, "/system/resources/image/background3.png");
    }
    xapi_DrawText(handle, 30, 18, cm_tr("控制中心", "Control Center"), 40, 0xffffffff);
    xapi_DrawRect(handle, 0, 116, win_width - 1, 120, 0x00a2e8ff, true);

    if (cindex == 1) 
    {
        xapi_DrawRect(handle, 280, 60, 386, 120, 0x00a2e8ff, true);
        draw_mainpage();
    }
    else if (cindex == 2) 
    {
        xapi_DrawRect(handle, 386, 60, 544, 120, 0x00a2e8ff, true);
        draw_app_showcase();
    }
    else if (cindex == 3)
    {
        xapi_DrawRect(handle, 544, 60, 670, 120, 0x00a2e8ff, true);
        draw_setting();
    }

    xapi_DrawText(handle, 312, 64, cm_tr("主页", "Home"), 16, 0xffffffff);
    xapi_DrawText(handle, 412, 64, cm_tr("应用陈列柜", "Apps"), 16, 0xffffffff);
    xapi_DrawText(handle, 576, 64, cm_tr("控制台", "Panel"), 16, 0xffffffff);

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
    xapi_DrawText(handle, 940, 44, time_str_buffer, 16, 0xffffffff);

    xapi_RefreshPartWindow(handle, refresh_x1, refresh_y1, refresh_x2, refresh_y2);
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
    xapi_DrawText(handle, user_x1 + 76, user_y1 + 24, cm_tr("当前账户", "Current Account"), 11, CTRLMENU_TEXT_DIM);
    xapi_DrawText(handle, user_x1 + 76, user_y1 + 54, user_info.name, 18, CTRLMENU_WHITE);

    int system_x1 = 368;
    int system_y1 = 140;
    int system_x2 = (int)win_width - 24;
    int system_y2 = 260;
    ctrlmenu_draw_card(system_x1, system_y1, system_x2, system_y2, CTRLMENU_PANEL);
    xapi_DrawText(handle, system_x1 + 18, system_y1 + 16, cm_tr("XJ380 操作系统", "XJ380 Operating System"),
                  18, CTRLMENU_WHITE);
    xapi_DrawText(handle, system_x1 + 18, system_y1 + 48, OS_VERSION, 11, CTRLMENU_TEXT_DIM);
    ctrlmenu_draw_status_row(system_x1 + 18, system_y1 + 80, cm_tr("系统版本", "System Version"), system_version);
    ctrlmenu_draw_status_row(system_x1 + 310, system_y1 + 80, cm_tr("内核版本", "Kernel Version"), (char *)KN_VERSION);

    xapi_DrawText(handle, 24, 282, cm_tr("常用入口", "Quick Access"), 16, CTRLMENU_WHITE);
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
        xapi_DrawText(handle, info_x1 + 16, info_y + 14, cm_tr("系统状态", "System Status"), 16, CTRLMENU_WHITE);
        ctrlmenu_draw_status_row(info_x1 + 16, info_y + 48, cm_tr("运行内存", "Memory"), memory_size);
        ctrlmenu_draw_status_row(info_x1 + 260, info_y + 48, cm_tr("分辨率", "Resolution"), resolution);
        ctrlmenu_draw_status_row(info_x1 + 504, info_y + 48, cm_tr("当前时间", "Current Time"), datetime);
    }

    xapi_DrawRect(handle, 8, win_height - 38, win_width - 8, win_height - 8, 0x00a2e8ff, true);
    xapi_DrawText(handle, 16, win_height - 38, cm_tr("→ 返回桌面", "-> Back to Desktop"), 16, 0xffffffff);
}

void draw_app_showcase()
{
    xapi_DrawText(handle, 24, 136, cm_tr("应用陈列柜", "App Showcase"), 24, CTRLMENU_WHITE);
    xapi_DrawText(handle, 24, 176, cm_tr("选择分类或直接启动应用", "Choose a category or launch an app directly"),
                  11, CTRLMENU_TEXT_DIM);

    int category_x1 = 24;
    int category_x2 = 188;
    int category_y  = 220;
    for (int i = 0; i < ctrlmenu_category_count(); i++)
    {
        int y1 = category_y + i * 42;
        int y2 = y1 + 30;
        UINT32 color = (i == g_app_showcase_category) ? CTRLMENU_CARD_ACTIVE : CTRLMENU_CARD;
        xapi_DrawRect(handle, category_x1, y1, category_x2, y2, color, true);
        xapi_DrawText(handle, category_x1 + 14, y1 + 5, ctrlmenu_category_title(&g_ctrlmenu_categories[i]), 11,
                      CTRLMENU_WHITE);
    }

    int panel_x1 = 208;
    int panel_y1 = 136;
    int panel_x2 = (int)win_width - 24;
    int panel_y2 = (int)win_height - 24;
    ctrlmenu_draw_card(panel_x1, panel_y1, panel_x2, panel_y2, CTRLMENU_PANEL);
    xapi_DrawText(handle, panel_x1 + 16, panel_y1 + 14,
                  ctrlmenu_category_title(&g_ctrlmenu_categories[g_app_showcase_category]), 18, CTRLMENU_WHITE);
    xapi_DrawText(handle, panel_x1 + 16, panel_y1 + 48,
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

void draw_setting()
{
    xapi_DrawRect(handle, win_width / 10 * 3 + 8, 128, win_width / 10 * 3 + 12, win_height - 8, 0x00a2e8ff, true);

    xapi_DrawRect(handle, 8, 128, win_width / 10 * 3, 158, 0x00a2e8ff, true);
    xapi_DrawText(handle, 16, 128, cm_tr("系统", "System"), 16, 0xffffffff);

    xapi_DrawRect(handle, 8, 166, win_width / 10 * 3, 196, 0x00a2e8ff, true);
    xapi_DrawText(handle, 16, 166, cm_tr("网络", "Network"), 16, 0xffffffff);

    xapi_DrawRect(handle, 8, 204, win_width / 10 * 3, 234, 0x00a2e8ff, true);
    xapi_DrawText(handle, 16, 204, cm_tr("外观", "Appearance"), 16, 0xffffffff);

    xapi_DrawRect(handle, 8, 242, win_width / 10 * 3, 272, 0x00a2e8ff, true);
    xapi_DrawText(handle, 16, 242, cm_tr("应用", "Apps"), 16, 0xffffffff);

    xapi_DrawRect(handle, 8, 280, win_width / 10 * 3, 310, 0x00a2e8ff, true);
    xapi_DrawText(handle, 16, 280, cm_tr("时间与位置", "Time & Region"), 16, 0xffffffff);

    xapi_DrawRect(handle, 8, 318, win_width / 10 * 3, 348, 0x00a2e8ff, true);
    xapi_DrawText(handle, 16, 318, cm_tr("设备", "Devices"), 16, 0xffffffff);

    xapi_DrawRect(handle, 8, 356, win_width / 10 * 3, 386, 0x00a2e8ff, true);
    xapi_DrawText(handle, 16, 356, cm_tr("语言", "Language"), 16, 0xffffffff);

    if (setting_cindex == 1)
    {
        xapi_DrawRect(handle, win_width / 10 * 3, 128, win_width / 10 * 3 + 8, 158, 0x00a2e8ff, true);

        char system_version[64];
        xapi_GetSystemVersion(system_version);
        char cpu_model[64];
        xapi_GetCpuModel(cpu_model);
        uint64_t memory_kib = xapi_GetMemorySize();
        char memory_size[64];
        memset(memory_size, 0, sizeof(memory_size));
        if (about_memory_show_mb)
        {
            strcat(memory_size, xcr_int2char(memory_kib / 1024));
            strcat(memory_size, " MB");
        }
        else
        {
            strcat(memory_size, xcr_int2char(memory_kib / 1024 / 1024));
            strcat(memory_size, " GB");
        }
        char fenbianlv[64];
        memset(fenbianlv, 0, sizeof(fenbianlv));
        strcat(fenbianlv, xcr_int2char(win_width));
        strcat(fenbianlv, "x");
        strcat(fenbianlv, xcr_int2char(win_height));

        xapi_DrawPicture(handle, win_width / 10 * 3 + 8, 129, 302, 170, "/system/xj380_2.png");

        xapi_DrawText(handle, win_width / 10 * 3 + 302, 128, cm_tr("XJ380 操作系统", "XJ380 Operating System"),
                      16, 0xffffffff);
        xapi_DrawText(handle, win_width / 10 * 3 + 302, 158, OS_VERSION, 11, 0xffffffff);

        xapi_DrawText(handle, win_width / 10 * 3 + 302, 218, cm_tr("处理器", "Processor"), 11, 0xffffffff);
        xapi_DrawText(handle, win_width / 10 * 3 + 402, 218, cpu_model, 11, 0xffffffff);

        xapi_DrawText(handle, win_width / 10 * 3 + 302, 248, cm_tr("运行内存", "Memory"), 11, 0xffffffff);
        xapi_DrawText(handle, win_width / 10 * 3 + 402, 248, memory_size, 11, 0xffc8f7ff);

        xapi_DrawText(handle, win_width / 10 * 3 + 302, 278, cm_tr("内核版本", "Kernel Version"), 11, 0xffffffff);
        xapi_DrawText(handle, win_width / 10 * 3 + 402, 278, KN_VERSION, 11, 0xffffffff);

        xapi_DrawText(handle, win_width / 10 * 3 + 302, 308, cm_tr("系统版本", "System Version"), 11, 0xffffffff);
        xapi_DrawText(handle, win_width / 10 * 3 + 402, 308, system_version, 11, 0xffffffff);

        xapi_DrawText(handle, win_width / 10 * 3 + 302, 338, cm_tr("系统类型", "System Type"), 11, 0xffffffff);
        xapi_DrawText(handle, win_width / 10 * 3 + 402, 338,
                      cm_tr("x64 操作系统，基于 x86_64 处理器",
                            "x64 operating system, based on x86_64 processors"),
                      11, 0xffffffff);

        xapi_DrawText(handle, win_width / 10 * 3 + 302, 368, cm_tr("分辨率", "Resolution"), 11, 0xffffffff);
        xapi_DrawText(handle, win_width / 10 * 3 + 402, 368, fenbianlv, 11, 0xffffffff);
    }
    else if (setting_cindex == 2)
    {
        xapi_DrawRect(handle, win_width / 10 * 3, 166, win_width / 10 * 3 + 8, 196, 0x00a2e8ff, true);
        ctrlmenu_draw_network_status();
    }
    else if (setting_cindex == 3)
    {
        xapi_DrawRect(handle, win_width / 10 * 3, 204, win_width / 10 * 3 + 8, 234, 0x00a2e8ff, true);

        xapi_DrawText(handle, win_width / 10 * 3 + 24, 128, cm_tr("外观", "Appearance"), 16, 0xffffffff);

        xapi_DrawText(handle, win_width / 10 * 3 + 24, 168, cm_tr("壁纸", "Wallpaper"), 11, 0xffffffff);
        xapi_DrawText(handle, win_width / 10 * 3 + 124, 168, get_background_file_path(), 11, 0xffffffff);
        xapi_Button(handle, 3000, win_width - 100, 168, cm_tr("更改", "Change"));
    }
    else if (setting_cindex == 4)
    {
        xapi_DrawRect(handle, win_width / 10 * 3, 242, win_width / 10 * 3 + 8, 272, 0x00a2e8ff, true);
        draw_setting_apps();
    }
    else if (setting_cindex == 5)
    {
        xapi_DrawRect(handle, win_width / 10 * 3, 280, win_width / 10 * 3 + 8, 310, 0x00a2e8ff, true);
        
        char current_time_title[256];
        TimeType tm;
        xapi_GetTimeX(&tm);
        if (g_ctrlmenu_language == XJ380_LANGUAGE_EN_US)
        {
            sprintf(current_time_title, "Current time: %04d-%02u-%02u %02u:%02u", tm.tm_year, tm.tm_mon,
                    tm.tm_mday, tm.tm_hour, tm.tm_min);
        }
        else
        {
            sprintf(current_time_title, "当前时间：%d 年 %d 月 %d 日 %02u : %02u", tm.tm_year, tm.tm_mon,
                    tm.tm_mday, tm.tm_hour, tm.tm_min);
        }
        xapi_DrawText(handle, win_width / 10 * 3 + 24, 128, current_time_title, 16, 0xffffffff);
        xapi_DrawText(handle, win_width / 10 * 3 + 24, 158, cm_tr("当前偏移：", "Current offset:"), 11, 0xffffffff);
        xapi_DrawText(handle, win_width / 10 * 3 + 85, 158, xcr_int2char(read_settings_time_offset()), 11, 0xffffffff);
        xapi_Button(handle, 2001, win_width / 10 * 3 + 400, 132, cm_tr("调整 (+1)", "Adjust (+1)"));
        xapi_Button(handle, 2002, win_width / 10 * 3 + 490, 132, cm_tr("调整 (-1)", "Adjust (-1)"));
    }
    else if (setting_cindex == 6)
    {
        xapi_DrawRect(handle, win_width / 10 * 3, 318, win_width / 10 * 3 + 8, 348, 0x00a2e8ff, true);

        // 长度：win_width / 10 * 3 + 20 ~ win_width / 3
        // xapi_DrawRect(handle,   win_width / 10 * 3 + 20 + ((win_width - (win_width / 10 * 3 + 20)) / 3) * 0, 128, 
        //                         win_width / 10 * 3 + 20 + ((win_width - (win_width / 10 * 3 + 20)) / 3) * 1 - 8, 234, 
        //                         0x00a2e8ff, true);
        // xapi_DrawRect(handle,   win_width / 10 * 3 + 20 + ((win_width - (win_width / 10 * 3 + 20)) / 3) * 1, 128, 
        //                         win_width / 10 * 3 + 20 + ((win_width - (win_width / 10 * 3 + 20)) / 3) * 2 - 8, 234, 
        //                         0x00a2e8ff, true);
        // xapi_DrawRect(handle,   win_width / 10 * 3 + 20 + ((win_width - (win_width / 10 * 3 + 20)) / 3) * 2, 128, 
        //                         win_width / 10 * 3 + 20 + ((win_width - (win_width / 10 * 3 + 20)) / 3) * 3 - 8, 234, 
        //                         0x00a2e8ff, true);

        xapi_DrawText(handle, win_width / 10 * 3 + 24, 128, cm_tr("鼠标", "Mouse"), 16, 0xffffffff);

        xapi_DrawText(handle, win_width / 10 * 3 + 24, 168, cm_tr("滚轮反转", "Reverse scroll"), 11, 0xffffffff);
        xapi_PutSwitch(handle, win_width - 100, 168, 0, 4000);
    }
    else if (setting_cindex == 7)
    {
        xapi_DrawRect(handle, win_width / 10 * 3, 356, win_width / 10 * 3 + 8, 386, 0x00a2e8ff, true);

        int language = read_settings_language();
        xapi_DrawText(handle, win_width / 10 * 3 + 24, 128, cm_tr("语言", "Language"), 16, 0xffffffff);
        xapi_DrawText(handle, win_width / 10 * 3 + 24, 168, cm_tr("系统显示语言", "Display language"), 11,
                      0xffffffff);
        xapi_DrawText(handle, win_width / 10 * 3 + 24, 206,
                      language == XJ380_LANGUAGE_EN_US ? (char *)"Current: English" : (char *)"当前：中文",
                      11, 0xffc8f7ff);

        UINT32 zh_color = language == XJ380_LANGUAGE_ZH_CN ? 0x00a2e8ff : 0x173c58e8;
        UINT32 en_color = language == XJ380_LANGUAGE_EN_US ? 0x00a2e8ff : 0x173c58e8;
        xapi_DrawRect(handle, win_width / 10 * 3 + 224, 163, win_width / 10 * 3 + 302, 194, zh_color, true);
        xapi_DrawRect(handle, win_width / 10 * 3 + 314, 163, win_width / 10 * 3 + 408, 194, en_color, true);
        xapi_Button(handle, 5000, win_width / 10 * 3 + 232, 168, "中文");
        xapi_Button(handle, 5001, win_width / 10 * 3 + 322, 168, "English");
    }
}

char setting_apps_change_char_buffer[256];

void draw_setting_apps()
{
    UserInfo usif;
    xapi_GetCurrentUser(&usif);
    char runfile_path[256];
    memset((void *)runfile_path, 0, 256);
    strcat(runfile_path, "/users/");
    strcat(runfile_path, usif.name);
    strcat(runfile_path, "/runfile.dat");
    XFILE *f = xapi_OpenFile(runfile_path);
    if (!f) return;
    RunfileSettings_Format *rff = (RunfileSettings_Format *)f->buffer;
    xapi_DrawText(handle, win_width / 10 * 3 + 24, 128, cm_tr("默认应用", "Default Apps"), 16, 0xffffffff);

    for (int i = 0; rff->items[i].exname[0] != '\0'; i++)
    {
        char temp_exname[11] = ".";
        strcat(temp_exname, rff->items[i].exname);
        xapi_DrawText(handle, win_width / 10 * 3 + 24 , 168 + i * 32, temp_exname, 11, 0xffffffff);
        xapi_DrawText(handle, win_width / 10 * 3 + 124, 168 + i * 32, rff->items[i].describe, 11, 0xffffffff);
        xapi_DrawText(handle, win_width / 10 * 3 + 274, 168 + i * 32, rff->items[i].runpath, 11, 0xffffffff);
        xapi_Button(handle, i, win_width - 100, 168 + i * 32, cm_tr("更改", "Change"));
    }

    xapi_CloseFile(f);
}

char *charbox_buf = NULL;
int charbox_input_complete = 0;
static UINT64 charbox_input_id = 0;

int change_setting_apps_id = -1;

void create_input_box(char *buf)
{
    dont_refresh = true;
    xapi_DrawRect(handle, win_width / 2 - 300, win_height / 2 - 50, win_width / 2 + 300, win_height / 2 + 50, 0x007accff, true);
    xapi_DrawText(handle, win_width / 2 - 300 + 8, win_height / 2 - 50 + 4,
                  cm_tr("输入新的值：", "Enter a new value:"), 11, 0xffffffff);
    xapi_Button(handle, 114514, win_width / 2 + 300 - 58, win_height / 2 + 50 - 32, cm_tr("取消", "Cancel"));
    xapi_Button(handle, 114515, win_width / 2 + 300 - 116, win_height / 2 + 50 - 32, cm_tr("确定", "OK"));
    charbox_input_id = xapi_PutTextInputBox(handle, win_width / 2 - 300 + 8, win_height / 2 - 12, 584, buf);
    xapi_RefreshPartWindow(handle, win_width / 2 - 300, win_height / 2 - 50, win_width / 2 + 300, win_height / 2 + 50);

    charbox_buf = buf;
}

void delete_input_box(bool save)
{
    if (save && charbox_buf != NULL && charbox_input_id != 0)
    {
        xapi_GetTextInputBox(charbox_input_id, charbox_buf);
    }
    if (charbox_input_id != 0)
    {
        xapi_DeleteTextInputBox(charbox_input_id);
        charbox_input_id = 0;
    }
    charbox_input_complete = save ? 1 : -1;
    charbox_buf = NULL;
    dont_refresh = false;
    draw_background_body();
}

bool waiting_change_setting_apps = false;

void change_setting_apps(int id)
{
    memset(setting_apps_change_char_buffer, 0, sizeof(setting_apps_change_char_buffer));
    UserInfo usif;
    xapi_GetCurrentUser(&usif);
    char runfile_path[256];
    memset((void *)runfile_path, 0, 256);
    strcat(runfile_path, "/users/");
    strcat(runfile_path, usif.name);
    strcat(runfile_path, "/runfile.dat");
    XFILE *f = xapi_OpenFile(runfile_path);
    if (f)
    {
        RunfileSettings_Format *rff = (RunfileSettings_Format *)f->buffer;
        strcpy(setting_apps_change_char_buffer, rff->items[id].runpath);
        xapi_CloseFile(f);
    }
    create_input_box(setting_apps_change_char_buffer);
    change_setting_apps_id = id;
    waiting_change_setting_apps = true;
}

static void make_settings_path(char *path, size_t path_size)
{
    if (path == NULL || path_size == 0) return;

    UserInfo usif;
    xapi_GetCurrentUser(&usif);

    memset(path, 0, path_size);
    snprintf(path, path_size, "/users/%s/settings.dat", usif.name);
}

static void default_settings_data(SettingsDataFileFormat *settings)
{
    if (settings == NULL) return;
    memset(settings, 0, sizeof(SettingsDataFileFormat));
    strcpy(settings->BackgroundFilePath, "/system/resources/image/background2.png");
    settings->ClockHourOffset = 8;
    settings->Language = XJ380_LANGUAGE_ZH_CN;
}

static bool load_settings_data(SettingsDataFileFormat *settings)
{
    if (settings == NULL) return false;
    default_settings_data(settings);

    char path[256];
    make_settings_path(path, sizeof(path));
    XFILE *f = xapi_OpenFile(path);
    if (!f || f->buffer == NULL)
    {
        if (f) xapi_CloseFile(f);
        return false;
    }

    SettingsDataFileFormat loaded;
    default_settings_data(&loaded);
    size_t copy_size = f->length < sizeof(loaded) ? (size_t)f->length : sizeof(loaded);
    if (copy_size > 0) memcpy(&loaded, f->buffer, copy_size);
    xapi_CloseFile(f);

    loaded.BackgroundFilePath[sizeof(loaded.BackgroundFilePath) - 1] = '\0';
    if (loaded.BackgroundFilePath[0] != '\0')
    {
        strcpy(settings->BackgroundFilePath, loaded.BackgroundFilePath);
    }
    settings->ClockHourOffset = loaded.ClockHourOffset;
    settings->Language = copy_size >= sizeof(SettingsDataFileFormat) ?
                         xj380_normalize_language(loaded.Language) : XJ380_LANGUAGE_ZH_CN;
    return true;
}

static void save_settings_data(const SettingsDataFileFormat *settings)
{
    if (settings == NULL) return;

    char path[256];
    make_settings_path(path, sizeof(path));
    xapi_CreateFile(path);
    xapi_WriteFile(path, (char *)settings, sizeof(SettingsDataFileFormat), 0);
}

bool waiting_change_setting_background = false;

void change_setting_background()
{
    memset(setting_apps_change_char_buffer, 0, sizeof(setting_apps_change_char_buffer));
    char *background = get_background_file_path();
    if (background != NULL)
    {
        strcpy(setting_apps_change_char_buffer, background);
    }
    create_input_box(setting_apps_change_char_buffer);
    waiting_change_setting_background = true;
}

void change_settings_background_path(const char *path)
{
    if (path == NULL) return;

    SettingsDataFileFormat settings;
    load_settings_data(&settings);
    memset(settings.BackgroundFilePath, 0, sizeof(settings.BackgroundFilePath));
    strncpy(settings.BackgroundFilePath, path, sizeof(settings.BackgroundFilePath) - 1);
    settings.BackgroundFilePath[sizeof(settings.BackgroundFilePath) - 1] = '\0';
    save_settings_data(&settings);
}

int read_settings_time_offset()
{
    SettingsDataFileFormat settings;
    load_settings_data(&settings);
    return settings.ClockHourOffset;
}

void change_clock_hour_offset(int value)
{
    SettingsDataFileFormat settings;
    load_settings_data(&settings);
    settings.ClockHourOffset += value;
    save_settings_data(&settings);

    xapi_FlushTime();
    draw_background_body();
}

int read_settings_language()
{
    SettingsDataFileFormat settings;
    load_settings_data(&settings);
    return settings.Language;
}

void change_settings_language(int language)
{
    SettingsDataFileFormat settings;
    load_settings_data(&settings);
    settings.Language = xj380_normalize_language(language);
    save_settings_data(&settings);
    g_ctrlmenu_language = settings.Language;
    draw_background();
}

char background_file_path[256];

char *get_background_file_path()
{
    SettingsDataFileFormat settings;
    load_settings_data(&settings);
    strcpy(background_file_path, settings.BackgroundFilePath);
    return background_file_path;
}
