#include "./image/stbi.h"
#include "./image/stbir.h"
#include <ahci/ahci.h>
#include <cpu/regio.h>
#include <device.h>
#include <efi/boot.h>
#include <efi/efi.h>
#include <efi/fbc.h>
#include <font.h>
#include <fs/fatfs/fatfs.h>
#include <fs/partition.h>
#include <fs/vfs/devfs.h>
#include <fs/vfs/sys.h>
#include <fs/vfs/vfs.h>
#include <global_color.h>
#include <graphics/GOP.hpp>
#include <graphics/sheet.h>
#include <graphics/svg.h>
#include <graphics/window/window.h>
#include <hda/hda.h>
#include <hda/pcspk.h>
#include <krlibc.h>
#include <mm/frame.h>
#include <nvme/nvme.h>
#include <pci/pci.h>
#include <pipe.h>
#include <proto.hpp>
#include <ps2/keyboard.h>
#include <ps2/mouse.h>
#include <rtc.h>
#include <sb16.h>
#include <syscall/signal.h>
#include <syscall/syscall.h>
#include <task/pcb.h>
#include <ttf.h>
#include <user/runfile.h>

extern UserInfo *current_user;

void init_desktop_icon(SHEET_INFO *sht, SHEET *csheet);

static const SHEET_BUFFER kDesktopTopBar      = {0x24, 0x24, 0x24, 0xff};
static const SHEET_BUFFER kDesktopTopBarLine  = {0x3a, 0x3a, 0x3a, 0xff};
static const SHEET_BUFFER kDesktopTaskbar     = {0x20, 0x20, 0x20, 0xff};
static const SHEET_BUFFER kDesktopTaskbarLine = {0x4a, 0x4a, 0x4a, 0xff};
static const SHEET_BUFFER kDesktopText        = {0xf3, 0xf3, 0xf3, 0xff};
static const SHEET_BUFFER kDesktopTextMuted   = {0xc9, 0xc9, 0xc9, 0xff};
static const SHEET_BUFFER kDesktopPanel       = {0x2b, 0x2b, 0x2b, 0xff};
static const SHEET_BUFFER kDesktopPanelLine   = {0x4f, 0x4f, 0x4f, 0xff};

static SHEET_BUFFER *g_desktop_background_cache = NULL;
static char          g_desktop_background_path[256] = {0};
static int           g_desktop_background_width = 0;
static int           g_desktop_background_height = 0;

static SHEET *find_target_sheet(SHEET_INFO *sht, SHEET *target)
{
    if (sht == NULL || target == NULL) return NULL;

    for (SHEET *node = sht->start; node != NULL; node = node->next)
    {
        if (node == target)
        {
            return node;
        }
    }

    return NULL;
}

static bool ensure_desktop_background_cache(const char *path, int scrx, int scry)
{
    if (path == NULL || path[0] == '\0') return false;

    if (g_desktop_background_cache != NULL &&
        g_desktop_background_width == scrx &&
        g_desktop_background_height == scry &&
        strcmp(g_desktop_background_path, path) == 0)
    {
        return true;
    }

    int           w, h, bpp;
    vfs_node_t    v = vfs_open(path);
    if (!v)
    {
        write_serial_fmt("init_desktop: cannot open '%s'\n", path);
        return false;
    }

    unsigned char *bf = (unsigned char *)malloc(v->size);
    if (!bf)
    {
        write_serial_fmt("init_desktop: failed to allocate %u bytes for '%s'\n", (unsigned)v->size, path);
        vfs_close(v);
        return false;
    }

    vfs_read(v, (uint8_t *)bf, 0, v->size);
    stbi_uc *decoded = stbi_load_from_memory(bf, v->size, &w, &h, &bpp, 0);
    free(bf);
    vfs_close(v);

    if (!decoded)
    {
        write_serial_fmt("init_desktop: decode failed for '%s'\n", path);
        return false;
    }

    SHEET_BUFFER *new_cache = (SHEET_BUFFER *)malloc((size_t)scrx * scry * sizeof(SHEET_BUFFER));
    if (!new_cache)
    {
        stbi_image_free(decoded);
        return false;
    }

    stbir_resize_uint8(decoded, w, h, 0, (uint8_t *)new_cache, scrx, scry, 0, 4);
    stbi_image_free(decoded);

    for (int i = 0; i < scrx * scry; ++i)
    {
        new_cache[i].a = 0xff;
    }

    if (g_desktop_background_cache != NULL)
    {
        free(g_desktop_background_cache);
    }

    g_desktop_background_cache  = new_cache;
    g_desktop_background_width  = scrx;
    g_desktop_background_height = scry;
    strncpy(g_desktop_background_path, path, sizeof(g_desktop_background_path) - 1);
    g_desktop_background_path[sizeof(g_desktop_background_path) - 1] = '\0';
    return true;
}

/*
static const char *xapi_demoSvgCheck =
    "<svg xmlns=\"http://www.w3.org/2000/svg\" viewBox=\"0 0 448 512\">"
    "<!--!Font Awesome Free v7.2.0 by @fontawesome - https://fontawesome.com License - "
    "https://fontawesome.com/license/free Copyright 2026 Fonticons, Inc.-->"
    "<path d=\"M434.8 70.1c14.3 10.4 17.5 30.4 7.1 44.7l-256 352c-5.5 7.6-14 12.3-23.4 13.1s-18.5-2.7-25.1-9.3l-128-128c-12.5-12.5-12.5-32.8 0-45.3s32.8-12.5 45.3 0l101.5 101.5 234-321.7c10.4-14.3 30.4-17.5 44.7-7.1z\"/>"
    "</svg>"; */

// 初始化桌面
void init_desktop(SHEET_INFO *sht, SHEET *csheet, SHEET *dock_ct_sheet)
{
    int           scrx = sht->scrx;
    int           scry = sht->scry;
    // #136dff
    // draw_rect(sht, ct_sheet, 0, 0, scrx - 1, scry - 1, WIN_BLUE);

    // 获取路径
    char runfile_setfile_path[256];
    memset(runfile_setfile_path, 0, 256);
    strcat(runfile_setfile_path, "/users/");
    strcat(runfile_setfile_path, current_user->name);
    strcat(runfile_setfile_path, "/settings.dat");
    vfs_mkfile(runfile_setfile_path);

    char  settings_file_buffer[sizeof(SettingsDataFileFormat)];
    vfs_node_t settings_file_v = vfs_open(runfile_setfile_path);
    if (!settings_file_v) return;
    vfs_read(settings_file_v, settings_file_buffer, 0, sizeof(SettingsDataFileFormat));

    SettingsDataFileFormat *file_format = (SettingsDataFileFormat *)settings_file_buffer;

    if (!ensure_desktop_background_cache(file_format->BackgroundFilePath, scrx, scry)) return;

    SHEET *front_p = find_target_sheet(sht, csheet);
    if (front_p == NULL || front_p->buffer == NULL) return;

    memcpy(front_p->buffer, g_desktop_background_cache, (size_t)scrx * scry * sizeof(SHEET_BUFFER));

    init_dock(sht, dock_ct_sheet);
    init_shortcut_dock(sht, dock_ct_sheet);
    init_desktop_icon(sht, csheet);

    int svg_demo_width  = 56;
    int svg_demo_height = 64;
    int svg_demo_x      = scrx - svg_demo_width - 28;
    int svg_demo_y      = 34;
    // xapi_drawSvgBySheet(sht, csheet, svg_demo_x, svg_demo_y, svg_demo_width,
    //                                        xapi_demoSvgCheck, true);
}

void init_desktop_icon(SHEET_INFO *sht, SHEET *csheet)
{
    char desktop_folder_path[256] = "/users/";
    strcat(desktop_folder_path, current_user->name);
    strcat(desktop_folder_path, "/desktop");
    vfs_mkdir(desktop_folder_path);

    vfs_node_t desktop_setting_file_v = vfs_open(desktop_folder_path);
    if (!desktop_setting_file_v) return;

    strcat(desktop_folder_path, "/testfolder");
    vfs_mkdir(desktop_folder_path);

    PrintPicture_blend(sht, csheet, 20, 30 + 0 * 110, 74, 74, "/system/icon/d_system.png");
    print_box_ttf(sht, csheet, "系统", BLACK, 57 - calc_ttf_length("系统", 11) / 2, 105 + 1 * 110 + 1, 11);
    print_box_ttf(sht, csheet, "系统", WHITE, 57 - calc_ttf_length("系统", 11) / 2, 105 + 0 * 110, 11);

    PrintPicture_blend(sht, csheet, 20, 30 + 1 * 110, 74, 74, "/system/icon/bin.png");
    print_box_ttf(sht, csheet, "垃圾桶", BLACK, 57 - calc_ttf_length("垃圾桶", 11) / 2, 105 + 1 * 110 + 1, 11);
    print_box_ttf(sht, csheet, "垃圾桶", WHITE, 57 - calc_ttf_length("垃圾桶", 11) / 2, 105 + 1 * 110, 11);

    // 每个格是 110 * 110，从（0，25）开始
    int nindex = 2;
    for (list_t node = desktop_setting_file_v->child; node != NULL; node = node->next)
    {
        vfs_node_t data = (vfs_node_t)node->data;
        int bx = 20 + 110 * (nindex / ((sht->scry - 88) / 110));
        int by = 30 + (nindex - (nindex / ((sht->scry - 88) / 110)) * ((sht->scry - 88) / 110)) * 110;
        if (data->type == file_dir)
        {
            // 是文件夹
            PrintPicture_blend(sht, csheet, bx, by, 74, 74, "/system/icon/folder.png");
        }
        else
        {
            // 是文件
            PrintPicture_blend(sht, csheet, bx, by, 74, 74, "/system/icon/texter.png");
        }
        print_box_ttf(sht, csheet, 
            data->name, BLACK, 
            57 - calc_ttf_length(data->name, 11) / 2, 105 + nindex * 110 + 1, 11);
        print_box_ttf(sht, csheet, 
            data->name, WHITE, 
            57 - calc_ttf_length(data->name, 11) / 2, 105 + nindex * 110, 11);
        nindex++;
    }

    vfs_close(desktop_setting_file_v);
}

void init_dock(SHEET_INFO *sht, SHEET *csheet)
{
    int scrx = sht->scrx;
    int scry = sht->scry;
    draw_rect(sht, csheet, 0, scry - 48, scrx - 1, scry - 1, kDesktopTaskbar);
    draw_rect(sht, csheet, 0, scry - 48, scrx - 1, scry - 48, kDesktopTaskbarLine);
    draw_logo(sht, csheet, 18, scry - 42);
    flush_task_dock();
}

void init_shortcut_dock(SHEET_INFO *sht, SHEET *csheet)
{
    int x1 = sht->scrx * 0.1875;
    int y1 = 0;
    int x2 = sht->scrx * 0.8125;
    int y2 = 24;
    draw_rect(sht, csheet, 0, y1, sht->scrx - 1, y2 - 1, kDesktopTopBar);
    draw_rect(sht, csheet, 0, y2 - 1, sht->scrx - 1, y2 - 1, kDesktopTopBarLine);

    draw_studio_logo(sht, csheet, x1 + 8, 4);

    print_box_ttf(sht, csheet, (char *)"文件", kDesktopText, x1 + 32, 4, 10);
    print_box_ttf(sht, csheet, (char *)"设置", kDesktopText, x1 + 32 + 25 + 8, 4, 10);
    print_box_ttf(sht, csheet, (char *)"终端", kDesktopText, x1 + 32 + 25 + 8 + 25 + 9, 4, 10);
    print_box_ttf(sht, csheet, (char *)"进程", kDesktopText, x1 + 32 + 25 + 8 + 25 + 9 + 25 + 9, 4, 10);
    print_box_ttf(sht, csheet, (char *)"关于", kDesktopText, x1 + 32 + 25 + 8 + 25 + 9 + 25 + 9 + 25 + 8, 4, 10);
    // PrintString(sht, ct_sheet, x1 + 32, 4, "Files", BLACK);
    // PrintString(sht, ct_sheet, x1 + 32 + 40 + 8, 4, "Settings", BLACK);
    // PrintString(sht, ct_sheet, x1 + 32 + 40 + 8 + 64 + 8, 4, "Terminal", BLACK);
    // PrintString(sht, ct_sheet, x1 + 32 + 40 + 8 + 64 + 8 + 64 + 8, 4, "Graphics", BLACK);
    // PrintString(sht, ct_sheet, x1 + 32 + 40 + 8 + 64 + 8 + 64 + 8 + 64 + 8, 4, "About", BLACK);
    tm time;
    time_read(&time);
    draw_rect(sht, csheet, x2 - 40, 0, x2 - 3, 23, kDesktopTopBar);
    print_fmt_box_ttf(sht, csheet, kDesktopText, x2 - 40, 4, 10, "%02u:%02u", time.tm_hour % 24, time.tm_min);
}

void process_desktop_find_block(int x, int y)
{
    char desktop_folder_path[265] = "/users/";
    memset(desktop_folder_path, 0, 256);    // 回收再利用
    strcat(desktop_folder_path, "/users/");
    strcat(desktop_folder_path, current_user->name);
    strcat(desktop_folder_path, "/desktop");

    vfs_node_t desktop_setting_file_v = vfs_open(desktop_folder_path);
    if (!desktop_setting_file_v) return;

    // 每个格是 110 * 110，从（0，25）开始
    int i;
    for (i = 0; i < 2; i++)
    {
        int bx = 20 + 110 * (i / ((sht_img->scry - 88) / 110));
        int by = 30 + (i - (i / ((sht_img->scry - 88) / 110)) * ((sht_img->scry - 88) / 110)) * 110;

        if (x > bx && x < bx + 110 &&
            y > by && y < by + 110)
        {
            // 就是他！
            if (i == 0)
            {
                create_user_process_from_file((char *)"/system/fmanager.elf", NULL, NULL);
            }
        }
    }
    for (list_t node = desktop_setting_file_v->child; node != NULL; node = node->next)
    {
        int bx = 20 + 110 * (i / ((sht_img->scry - 88) / 110));
        int by = 30 + (i - (i / ((sht_img->scry - 88) / 110)) * ((sht_img->scry - 88) / 110)) * 110;

        if (x > bx && x < bx + 110 &&
            y > by && y < by + 110)
        {
            // 就是他！
            vfs_node_t data = (vfs_node_t)node->data;
            char runfile_path[256] = "\0";
            strcat(runfile_path, "/users/");
            strcat(runfile_path, current_user->name);
            strcat(runfile_path, "/desktop/");
            strcat(runfile_path, data->name);
            if (data->type == file_dir)
            {
                // 是文件夹
                char *argv[2] = {runfile_path, NULL};
                create_user_process_from_file((char *)"/system/fmanager.elf", NULL, argv);
            }
            else
            {
                runfile(runfile_path);
            }
        }
        i++;
    }

    vfs_close(desktop_setting_file_v);
}

SHEET_BUFFER LCD_AlphaBlend(SHEET_BUFFER foreground_color, SHEET_BUFFER background_color, uint8_t alpha)
{
    uint8_t       text_r   = foreground_color.r;
    uint8_t       text_g   = foreground_color.g;
    uint8_t       text_b   = foreground_color.b;
    uint8_t       text_a   = foreground_color.a;
    uint8_t       coverage = alpha;
    SHEET_BUFFER *dst      = &background_color;

    // 转换为浮点运算（0.0-1.0范围）
    float cov       = coverage / 255.0f;
    float txt_alpha = text_a / 255.0f;
    float src_alpha = cov * txt_alpha;

    // 源颜色预乘alpha
    float src_r = (text_r / 255.0f) * src_alpha;
    float src_g = (text_g / 255.0f) * src_alpha;
    float src_b = (text_b / 255.0f) * src_alpha;

    // 目标颜色预乘alpha
    float dst_a = dst->a / 255.0f;
    float dst_r = (dst->r / 255.0f) * dst_a;
    float dst_g = (dst->g / 255.0f) * dst_a;
    float dst_b = (dst->b / 255.0f) * dst_a;

    // 混合计算
    float blended_alpha = src_alpha + dst_a * (1.0f - src_alpha);

    // 颜色混合
    float blended_r = (src_r + dst_r * (1.0f - src_alpha)) / blended_alpha;
    float blended_g = (src_g + dst_g * (1.0f - src_alpha)) / blended_alpha;
    float blended_b = (src_b + dst_b * (1.0f - src_alpha)) / blended_alpha;

    // 转换回0-255并存储
    dst->r = (uint8_t)(blended_r * 255 + 0.5f);
    dst->g = (uint8_t)(blended_g * 255 + 0.5f);
    dst->b = (uint8_t)(blended_b * 255 + 0.5f);
    dst->a = (uint8_t)(blended_alpha * 255 + 0.5f);
    return *dst;
}

void draw_logo(SHEET_INFO *sht, SHEET *csheet, int xi, int yi)
{ PrintPicture_blend(sht, csheet, xi, yi, 36, 36, "/system/xj380.png"); }

void draw_studio_logo(SHEET_INFO *sht, SHEET *csheet, int xi, int yi)
{ PrintPicture_blend(sht, csheet, xi, yi, 16, 16, "/system/xingji.png"); }

TASK_DOCK_BLOCK tmp_dock_block   = {.mcount = 0, .next = NULL};
TDB_t           first_dock_block = &tmp_dock_block;

int task_dock_index_bx = 132;

extern SHEET *dock_ct_sheet;

char out_focus_window_dock_ball_bitmap[4][5] = {
    ".##.",
    "####",
    "####",
    ".##.",
};

char in_focus_window_dock_ball_bitmap[4][17] = {
    ".##############.",
    "################",
    "################",
    ".##############.",
};

spin_t task_dock_lock = SPIN_INIT;

void paint_task_dock_item(TDB_t tdb, int count)
{
    int slot_x = task_dock_index_bx + 80 * count;
    int icon_x = slot_x + 16;
    int icon_y = sht_img->scry - 40;

    draw_rect(sht_img, dock_ct_sheet, slot_x, sht_img->scry - 48, slot_x + 63, sht_img->scry - 1, kDesktopTaskbar);
    draw_rect(sht_img, dock_ct_sheet, slot_x, sht_img->scry - 48, slot_x + 63, sht_img->scry - 48, kDesktopTaskbarLine);

    PrintPicture_blend(sht_img, dock_ct_sheet, icon_x, icon_y, 32, 32, tdb->path);

    if (tdb->in_focus)
    {
        draw_rect(sht_img, dock_ct_sheet, slot_x + 18, sht_img->scry - 5, slot_x + 45, sht_img->scry - 3, WIN_BLUE);
    }
    else
    {
        draw_rect(sht_img, dock_ct_sheet, slot_x + 28, sht_img->scry - 5, slot_x + 35, sht_img->scry - 3,
                  kDesktopTextMuted);
    }
}

extern bool have_full_screen_app;

void flush_task_dock()
{
    if (have_full_screen_app) return;

    spin_lock(&task_dock_lock);
    TDB_t front_p = first_dock_block;
    int   i       = 0;
    int   max_slot = -1;
    while (true)
    {
        if (front_p->mcount)
        {
            paint_task_dock_item(front_p, i);
            max_slot = i;
            i++;
        }
        if (front_p->next == NULL) { break; }
        front_p = front_p->next;
    }
    spin_unlock(&task_dock_lock);

    if (max_slot >= 0)
    {
        refresh_part_sheet(sht_img, task_dock_index_bx, sht_img->scry - 48,
                           task_dock_index_bx + 80 * max_slot + 64, sht_img->scry);
    }
}

void register_task_dock(WINDOWLSP window)
{
    spin_lock(&task_dock_lock);
    TDB_t front_p = first_dock_block;
    TDB_t new_win = (TDB_t)malloc(sizeof(TASK_DOCK_BLOCK));
    memset(new_win, 0, sizeof(TASK_DOCK_BLOCK));
    strcpy(new_win->path, "/system/icon/unknowexe.png");
    new_win->mcount   = 1;
    new_win->windowls = window;
    new_win->next     = NULL;
    new_win->in_focus = false;
    new_win->min_mode = false;

    front_p = first_dock_block;
    while (true)
    {
        if (front_p->next == NULL)
        {
            front_p->next = new_win;
            break;
        }
        front_p = front_p->next;
    }

    spin_unlock(&task_dock_lock);
    flush_task_dock();
}

void unregister_task_dock(WINDOWLSP window)
{
    spin_lock(&task_dock_lock);
    int   i       = 0;
    TDB_t front_p = first_dock_block;
    TDB_t front_p2 = NULL;
    while (front_p != NULL)
    {
        if (front_p->mcount && front_p->windowls == window)
        {
            if (front_p2 != NULL) front_p2->next = front_p->next;
            free(front_p);

            if (have_full_screen_app) break;

            int count = i;
            draw_rect(sht_img, dock_ct_sheet, task_dock_index_bx + 80 * count, sht_img->scry - 48,
                      task_dock_index_bx + 80 * count + 64, sht_img->scry - 1, kDesktopTaskbar);
            refresh_part_sheet(sht_img, task_dock_index_bx + 80 * count, sht_img->scry - 48,
                               task_dock_index_bx + 80 * count + 64, sht_img->scry);

            if (front_p2 == NULL || front_p2->next == NULL) break;

            count++;
            draw_rect(sht_img, dock_ct_sheet, task_dock_index_bx + 80 * count, sht_img->scry - 48,
                      task_dock_index_bx + 80 * count + 64, sht_img->scry - 1, kDesktopTaskbar);
            refresh_part_sheet(sht_img, task_dock_index_bx + 80 * count, sht_img->scry - 48,
                               task_dock_index_bx + 80 * count + 64, sht_img->scry);

            break;
        }
        if (front_p->mcount) { i++; }
        front_p2 = front_p;
        front_p  = front_p->next;
    }

    spin_unlock(&task_dock_lock);
    flush_task_dock();
}

void focus_window_dock(WINDOWLSP win)
{
    spin_lock(&task_dock_lock);
    TDB_t front_p = first_dock_block;
    while (true)
    {
        front_p->in_focus = false;
        if (front_p->windowls == win) { front_p->in_focus = true; }
        if (front_p->next == NULL) { break; }
        front_p = front_p->next;
    }

    spin_unlock(&task_dock_lock);
    flush_task_dock();
}

void change_task_dock_icon(WINDOWLSP win, char *path)
{
    spin_lock(&task_dock_lock);
    TDB_t front_p = first_dock_block;
    while (true)
    {
        front_p->in_focus = false;
        if (front_p->windowls == win)
        {
            memset(front_p->path, 0, 64);
            strcpy(front_p->path, path);
        }
        if (front_p->next == NULL) { break; }
        front_p = front_p->next;
    }

    spin_unlock(&task_dock_lock);
    flush_task_dock();
}

void save_window_xy(WINDOWLSP win)
{
    spin_lock(&task_dock_lock);
    TDB_t front_p = first_dock_block;
    while (true)
    {
        front_p->in_focus = false;
        if (front_p->windowls == win)
        {
            front_p->bmx = win->w_sheet->bx;
            front_p->bmy = win->w_sheet->by;
            front_p->in_focus = false;
            front_p->min_mode = true;
        }
        if (front_p->next == NULL) { break; }
        front_p = front_p->next;
    }

    spin_unlock(&task_dock_lock);
    flush_task_dock();
}

TDB_t find_dock_icon(int index)
{
    TDB_t front_p = first_dock_block;
    for (int i = 0; i < index + 1; i++)
    {
        if (front_p->next == NULL) { return NULL; }
        front_p = front_p->next;
    }

    return front_p;
}

void draw_app_message_box(char *title, char *text)
{
    if (have_full_screen_app) return;

    int scdx = fbc_addr->horizontal_resolution * 13 / 16 - 1;
    draw_rect(sht_img, dock_ct_sheet, scdx - 300, 28, scdx, 128, kDesktopPanel);
    draw_rect(sht_img, dock_ct_sheet, scdx - 300, 28, scdx, 28, WIN_BLUE);
    draw_rect(sht_img, dock_ct_sheet, scdx - 300, 29, scdx - 300, 128, kDesktopPanelLine);
    draw_rect(sht_img, dock_ct_sheet, scdx, 29, scdx, 128, kDesktopPanelLine);
    draw_rect(sht_img, dock_ct_sheet, scdx - 300, 128, scdx, 128, kDesktopPanelLine);

    print_box_ttf(sht_img, dock_ct_sheet, title, kDesktopText, scdx - 300 + 8, 34, 16);
    print_box_ttf(sht_img, dock_ct_sheet, text, kDesktopTextMuted, scdx - 300 + 8, 66, 10);
    refresh_part_sheet(sht_img, scdx - 300, 28, scdx, 128);

    delay_s_hp(5);

    draw_rect(sht_img, dock_ct_sheet, scdx - 300, 28, scdx, 128, {0, 0, 0, 0});
    refresh_part_sheet(sht_img, scdx - 300, 28, scdx, 128);
}

bool logo_menu_just_born = false;
bool logo_menu_is_open = false;

void draw_logo_menu()
{
    if (have_full_screen_app) return;
    int x1 = sht_img->scrx * 0.1875;
    draw_rect(sht_img, dock_ct_sheet, x1, 28, x1 + 99, 93, kDesktopPanel);
    draw_rect(sht_img, dock_ct_sheet, x1, 28, x1 + 99, 28, WIN_BLUE);
    draw_rect(sht_img, dock_ct_sheet, x1, 29, x1, 93, kDesktopPanelLine);
    draw_rect(sht_img, dock_ct_sheet, x1 + 99, 29, x1 + 99, 93, kDesktopPanelLine);
    draw_rect(sht_img, dock_ct_sheet, x1, 93, x1 + 99, 93, kDesktopPanelLine);
    draw_rect(sht_img, dock_ct_sheet, x1 + 1, 49, x1 + 98, 49, kDesktopPanelLine);
    draw_rect(sht_img, dock_ct_sheet, x1 + 1, 71, x1 + 98, 71, kDesktopPanelLine);
    print_box_ttf(sht_img, dock_ct_sheet, "重启", kDesktopText, x1 + 8, 34, 10);
    print_box_ttf(sht_img, dock_ct_sheet, "关机", kDesktopText, x1 + 8, 56, 10);
    print_box_ttf(sht_img, dock_ct_sheet, "刷新", kDesktopText, x1 + 8, 78, 10);
    refresh_part_sheet(sht_img, x1, 28, x1 + 100, 94);
    logo_menu_just_born = true;
    logo_menu_is_open = true;
}

void delete_logo_menu()
{
    if (have_full_screen_app) { return; }
    if (logo_menu_just_born)
    {
        logo_menu_just_born = false;
        return;
    }

    int x1 = sht_img->scrx * 0.1875;
    init_shortcut_dock(sht_img, dock_ct_sheet);
    refresh_part_sheet(sht_img, x1, 0, x1 + 100, 94);
    logo_menu_is_open = false;
}
