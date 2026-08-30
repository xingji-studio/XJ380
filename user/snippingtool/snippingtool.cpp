#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <x3api.h>
#include <xj380_i18n.h>

static HDLE     g_window        = 0;
static UINT32   g_screen_width  = 0;
static UINT32   g_screen_height = 0;
static XCOLORA *g_capture       = NULL;
static XCOLORA *g_selection     = NULL;
static bool     g_dragging      = false;
static bool     g_need_redraw   = false;
static int      g_start_x       = 0;
static int      g_start_y       = 0;
static int      g_end_x         = 0;
static int      g_end_y         = 0;

static int min_int(int a, int b)
{ return a < b ? a : b; }
static int max_int(int a, int b)
{ return a > b ? a : b; }

static int clamp_int(int value, int minimum, int maximum)
{
    if (value < minimum) return minimum;
    if (value > maximum) return maximum;
    return value;
}

static void normalize_rect(int *x1, int *y1, int *x2, int *y2)
{
    int left   = min_int(*x1, *x2);
    int top    = min_int(*y1, *y2);
    int right  = max_int(*x1, *x2);
    int bottom = max_int(*y1, *y2);
    *x1        = left;
    *y1        = top;
    *x2        = right;
    *y2        = bottom;
}

static void current_user_desktop_path(char *path, size_t path_size)
{
    UserInfo user;
    memset(&user, 0, sizeof(user));
    xapi_GetCurrentUser(&user);
    if (user.name[0] == '\0')
        snprintf(path, path_size, "/users/Root/desktop");
    else
        snprintf(path, path_size, "/users/%s/desktop", user.name);
}

static bool write_bmp(const char *path, int x1, int y1, int x2, int y2)
{
    int width  = x2 - x1 + 1;
    int height = y2 - y1 + 1;
    if (width <= 0 || height <= 0 || g_capture == NULL) return false;

    UINT32        row_bytes  = (UINT32)(((width * 3) + 3) & ~3);
    UINT32        image_size = row_bytes * (UINT32)height;
    UINT32        file_size  = 54 + image_size;
    unsigned char header[54];
    memset(header, 0, sizeof(header));
    header[0]  = 'B';
    header[1]  = 'M';
    header[2]  = (unsigned char)(file_size & 0xff);
    header[3]  = (unsigned char)((file_size >> 8) & 0xff);
    header[4]  = (unsigned char)((file_size >> 16) & 0xff);
    header[5]  = (unsigned char)((file_size >> 24) & 0xff);
    header[10] = 54;
    header[14] = 40;
    header[18] = (unsigned char)(width & 0xff);
    header[19] = (unsigned char)((width >> 8) & 0xff);
    header[20] = (unsigned char)((width >> 16) & 0xff);
    header[21] = (unsigned char)((width >> 24) & 0xff);
    header[22] = (unsigned char)(height & 0xff);
    header[23] = (unsigned char)((height >> 8) & 0xff);
    header[24] = (unsigned char)((height >> 16) & 0xff);
    header[25] = (unsigned char)((height >> 24) & 0xff);
    header[26] = 1;
    header[28] = 24;
    header[34] = (unsigned char)(image_size & 0xff);
    header[35] = (unsigned char)((image_size >> 8) & 0xff);
    header[36] = (unsigned char)((image_size >> 16) & 0xff);
    header[37] = (unsigned char)((image_size >> 24) & 0xff);

    FILE *file = fopen(path, "wb");
    if (file == NULL) return false;
    bool           success = fwrite(header, 1, sizeof(header), file) == sizeof(header);
    unsigned char *row     = (unsigned char *)calloc(row_bytes, 1);
    if (success && row != NULL)
    {
        for (int out_y = 0; out_y < height; ++out_y)
        {
            memset(row, 0, row_bytes);
            int source_y = y2 - out_y;
            for (int out_x = 0; out_x < width; ++out_x)
            {
                XCOLORA pixel      = g_capture[(UINT64)source_y * g_screen_width + (UINT32)(x1 + out_x)];
                row[out_x * 3 + 0] = pixel.Blue;
                row[out_x * 3 + 1] = pixel.Green;
                row[out_x * 3 + 2] = pixel.Red;
            }
            if (fwrite(row, 1, row_bytes, file) != row_bytes)
            {
                success = false;
                break;
            }
        }
    }
    else
    {
        success = false;
    }
    if (row != NULL) free(row);
    fclose(file);
    return success;
}

static bool path_exists(const char *path)
{
    struct stat file_info;
    return stat(path, &file_info) == 0;
}

static bool make_capture_path(char *path, size_t path_size, const char *desktop, const TimeType *tm)
{
    for (UINT32 suffix = 0; suffix < 10000; ++suffix)
    {
        int length;
        if (suffix == 0)
        {
            length = snprintf(path, path_size, "%s/screenshot-%04d%02d%02d-%02d%02d%02d.bmp", desktop, tm->tm_year,
                              tm->tm_mon, tm->tm_mday, tm->tm_hour, tm->tm_min, tm->tm_sec);
        }
        else
        {
            length = snprintf(path, path_size, "%s/screenshot-%04d%02d%02d-%02d%02d%02d-%u.bmp", desktop, tm->tm_year,
                              tm->tm_mon, tm->tm_mday, tm->tm_hour, tm->tm_min, tm->tm_sec, suffix + 1);
        }
        if (length < 0 || (size_t)length >= path_size) return false;
        if (!path_exists(path)) return true;
    }
    return false;
}

static void send_capture_notification(bool success, const char *path)
{
    XApiNotificationRequest notification;
    memset(&notification, 0, sizeof(notification));
    notification.title =
        xj380_tr(success ? "截图已保存" : "截图保存失败", success ? "Screenshot saved" : "Screenshot failed");
    notification.text =
        (char *)(success ? path : xj380_tr("无法写入桌面目录。", "Could not write to the desktop folder."));
    notification.builtin_icon = success ? XNOTIFY_ICON_SUCCESS : XNOTIFY_ICON_ERROR;
    xapi_SendNotification(&notification);
}

static void finish_capture()
{
    int x1 = g_start_x;
    int y1 = g_start_y;
    int x2 = g_end_x;
    int y2 = g_end_y;
    normalize_rect(&x1, &y1, &x2, &y2);
    x1 = clamp_int(x1, 0, (int)g_screen_width - 1);
    y1 = clamp_int(y1, 0, (int)g_screen_height - 1);
    x2 = clamp_int(x2, 0, (int)g_screen_width - 1);
    y2 = clamp_int(y2, 0, (int)g_screen_height - 1);
    if (x2 - x1 < 2 || y2 - y1 < 2)
    {
        xapi_CloseWindow(g_window);
        exit(0);
    }

    char desktop[256];
    char path[320];
    current_user_desktop_path(desktop, sizeof(desktop));
    xapi_Mkdir(desktop);
    TimeType tm;
    memset(&tm, 0, sizeof(tm));
    xapi_GetTimeX(&tm);
    bool has_path = make_capture_path(path, sizeof(path), desktop, &tm);
    bool success  = has_path && write_bmp(path, x1, y1, x2, y2);
    xapi_CloseWindow(g_window);
    send_capture_notification(success, has_path ? path : "");
    exit(0);
}

static void draw_selection(int x1, int y1, int x2, int y2)
{
    UINT32 width  = (UINT32)(x2 - x1 + 1);
    UINT32 height = (UINT32)(y2 - y1 + 1);
    for (UINT32 y = 0; y < height; ++y)
    {
        const XCOLORA *source = g_capture + (UINT64)(y1 + (int)y) * g_screen_width + (UINT32)x1;
        XCOLORA       *target = g_selection + (UINT64)y * width;
        memcpy(target, source, (size_t)width * sizeof(XCOLORA));
        for (UINT32 x = 0; x < width; ++x)
            target[x].Alpha = 0xff;
    }
    xapi_WriteBufferA(g_window, (UINT32)x1, (UINT32)y1, width, height, g_selection);
}

static void draw_size_label(int x1, int y1, int x2, int y2)
{
    char label[48];
    snprintf(label, sizeof(label), "%d x %d", x2 - x1 + 1, y2 - y1 + 1);
    int box_width  = (int)xapi_CalcTextWidth(label, 10) + 16;
    int box_height = 24;
    int label_x    = x2 + 12;
    int label_y    = y2 + 12;
    if (label_x + box_width >= (int)g_screen_width) label_x = x2 - box_width - 12;
    if (label_y + box_height >= (int)g_screen_height) label_y = y1 - box_height - 12;
    label_x = clamp_int(label_x, 4, max_int(4, (int)g_screen_width - box_width - 4));
    label_y = clamp_int(label_y, 4, max_int(4, (int)g_screen_height - box_height - 4));

    xapi_DrawRect(g_window, (UINT32)label_x, (UINT32)label_y, (UINT32)(label_x + box_width),
                  (UINT32)(label_y + box_height), 0x172033ee, true);
    xapi_DrawRect(g_window, (UINT32)label_x, (UINT32)label_y, (UINT32)(label_x + box_width),
                  (UINT32)(label_y + box_height), 0x91a4b7ff, false);
    xapi_DrawSWText(g_window, (UINT32)(label_x + 8), (UINT32)(label_y + 5), label, 0xffffffff);
}

static void draw_overlay()
{
    xapi_DrawRect(g_window, 0, 0, g_screen_width - 1, g_screen_height - 1, 0x17203388, true);
    if (g_dragging || g_end_x != g_start_x || g_end_y != g_start_y)
    {
        int x1 = g_start_x;
        int y1 = g_start_y;
        int x2 = g_end_x;
        int y2 = g_end_y;
        normalize_rect(&x1, &y1, &x2, &y2);
        x1 = clamp_int(x1, 0, (int)g_screen_width - 1);
        y1 = clamp_int(y1, 0, (int)g_screen_height - 1);
        x2 = clamp_int(x2, 0, (int)g_screen_width - 1);
        y2 = clamp_int(y2, 0, (int)g_screen_height - 1);
        draw_selection(x1, y1, x2, y2);
        xapi_DrawRect(g_window, x1, y1, x2, y2, 0xffffffff, false);
        if (x2 - x1 >= 3 && y2 - y1 >= 3) xapi_DrawRect(g_window, x1 + 1, y1 + 1, x2 - 1, y2 - 1, 0x55b8ffff, false);
        draw_size_label(x1, y1, x2, y2);
    }
    xapi_RefreshWindow(g_window);
}

static void snippingtool_MessagePrcor(UINT64 type, UINT64 hData, UINT64 lData)
{
    if (type == MSG_LBUTTON_PRESS)
    {
        g_start_x     = (int)hData;
        g_start_y     = (int)lData;
        g_end_x       = g_start_x;
        g_end_y       = g_start_y;
        g_dragging    = true;
        g_need_redraw = true;
    }
    else if (type == MSG_MOVE && g_dragging)
    {
        g_end_x       = (int)hData;
        g_end_y       = (int)lData;
        g_need_redraw = true;
    }
    else if (type == MSG_LBUTTON && g_dragging)
    {
        g_end_x    = (int)hData;
        g_end_y    = (int)lData;
        g_dragging = false;
        finish_capture();
    }
    else if (type == MSG_KEYDOWN && lData == XKEY_ESC)
    {
        xapi_CloseWindow(g_window);
        exit(0);
    }
}

static int snippingtool_main_impl(int argc, char *argv[], char *envp[])
{
    (void)argc;
    (void)argv;
    (void)envp;

    UINT32 width  = 0;
    UINT32 height = 0;
    if (xapi_CaptureScreen(NULL, 0, &width, &height) != 0 || width == 0 || height == 0) return 1;
    UINT64 pixel_count = (UINT64)width * height;
    g_capture          = (XCOLORA *)malloc(pixel_count * sizeof(XCOLORA));
    g_selection        = (XCOLORA *)malloc(pixel_count * sizeof(XCOLORA));
    if (g_capture == NULL || g_selection == NULL || xapi_CaptureScreen(g_capture, pixel_count, &width, &height) != 0)
    {
        if (g_capture != NULL) free(g_capture);
        if (g_selection != NULL) free(g_selection);
        return 1;
    }
    g_screen_width  = width;
    g_screen_height = height;

    XWINDOW window;
    memset(&window, 0, sizeof(window));
    window.title = xj380_tr("截图工具", "Snipping Tool");
    window.sets  = XWIN_FULL_SCR;
    xapi_CreateWindow(&g_window, &window);
    if (g_window == 0)
    {
        free(g_capture);
        free(g_selection);
        return 1;
    }
    SetMsgPrcor(g_window, snippingtool_MessagePrcor);
    draw_overlay();

    while (true)
    {
        if (g_need_redraw)
        {
            g_need_redraw = false;
            draw_overlay();
        }
        xapi_Sleep(10);
    }
    return 0;
}

extern "C" int snippingtool_main_cpp(int argc, char *argv[], char *envp[]) asm("_Z4mainiPPcS0_");
extern "C" int snippingtool_main_cpp(int argc, char *argv[], char *envp[])
{ return snippingtool_main_impl(argc, argv, envp); }
