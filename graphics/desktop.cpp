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
#include <mutex.h>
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
#include <graphics/text_layout.h>

void init_dock(SHEET_INFO *sht, SHEET *csheet)
{
    int scrx = sht->scrx;
    int scry = sht->scry;
    int tmpx = scrx * 0.75; // 75%
    int tmpy = scry - 48;
    draw_rect(sht, csheet, 0, scry - 48, tmpx - 1, scry - 1, DOCK_COL);

    for (int y = 0; y <= 47; y++)
    {
        for (int x = 0; x <= y; x++)
        {
            draw_point(sht, csheet, x + tmpx, y + tmpy, DOCK_COL);
        }
    }

    draw_logo(sht, csheet, 24, scry - 24 - 63);
    flush_task_dock();
}

void init_shortcut_dock(SHEET_INFO *sht, SHEET *csheet)
{
    int x1 = sht->scrx * 0.1875;
    int y1 = 0;
    int x2 = sht->scrx * 0.8125;
    int y2 = 24;
    draw_rect(sht, csheet, x1, y1, x2 - 1, y2 - 1, DOCK_COL);

    draw_studio_logo(sht, csheet, x1 + 8, 4);

    text_draw_in_rect(csheet, "文件", BLACK, x1 + 32, 0, 30, 24, 10, false, true);
    text_draw_in_rect(csheet, "设置", BLACK, x1 + 32 + 25 + 8, 0, 30, 24, 10, false, true);
    text_draw_in_rect(csheet, "终端", BLACK, x1 + 32 + 25 + 8 + 25 + 9, 0, 30, 24, 10, false, true);
    text_draw_in_rect(csheet, "进程", BLACK, x1 + 32 + 25 + 8 + 25 + 9 + 25 + 9, 0, 30, 24, 10, false, true);
    text_draw_in_rect(csheet, "关于", BLACK, x1 + 32 + 25 + 8 + 25 + 9 + 25 + 9 + 25 + 8, 0, 30, 24, 10, false, true);
    // PrintString(sht, ct_sheet, x1 + 32, 4, "Files", BLACK);
    // PrintString(sht, ct_sheet, x1 + 32 + 40 + 8, 4, "Settings", BLACK);
    // PrintString(sht, ct_sheet, x1 + 32 + 40 + 8 + 64 + 8, 4, "Terminal", BLACK);
    // PrintString(sht, ct_sheet, x1 + 32 + 40 + 8 + 64 + 8 + 64 + 8, 4, "Graphics", BLACK);
    // PrintString(sht, ct_sheet, x1 + 32 + 40 + 8 + 64 + 8 + 64 + 8 + 64 + 8, 4, "About", BLACK);
    tm time;
    time_read(&time);
    draw_rect(sht, csheet, x2 - 40, 0, x2 - 3, 23, DOCK_COL);
    char clock[8];
    snprintf(clock, sizeof(clock), "%02u:%02u", time.tm_hour % 24, time.tm_min);
    text_draw_in_rect(csheet, clock, BLACK, x2 - 44, 0, 42, 24, 10, true, true);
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
    if (blended_alpha <= 0.0f) return {0, 0, 0, 0};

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
{ PrintPicture_blend(sht, csheet, xi, yi, 84, 64, "/system/resources/xj380.png"); }

void draw_studio_logo(SHEET_INFO *sht, SHEET *csheet, int xi, int yi)
{ PrintPicture_blend(sht, csheet, xi, yi, 16, 16, "/system/resources/xingji.png"); }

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
static mutex_t task_dock_render_lock = {SPIN_INIT, MUTEX_UNLOCKED, NULL, NULL, 0, false};

struct TASK_DOCK_RENDER_ITEM
{
    char path[256];
    bool in_focus;
};

static int snapshot_task_dock(TASK_DOCK_RENDER_ITEM **items_out)
{
    if (items_out == NULL) return -1;
    *items_out = NULL;

    for (int attempt = 0; attempt < 3; attempt++)
    {
        size_t count = 0;
        spin_lock(&task_dock_lock);
        for (TDB_t front_p = first_dock_block; front_p != NULL; front_p = front_p->next)
        {
            if (front_p->mcount) count++;
        }
        spin_unlock(&task_dock_lock);

        if (count == 0) return 0;

        TASK_DOCK_RENDER_ITEM *items =
            (TASK_DOCK_RENDER_ITEM *)malloc(count * sizeof(TASK_DOCK_RENDER_ITEM));
        if (items == NULL) return -1;

        spin_lock(&task_dock_lock);
        size_t current_count = 0;
        for (TDB_t front_p = first_dock_block; front_p != NULL; front_p = front_p->next)
        {
            if (front_p->mcount) current_count++;
        }
        if (current_count > count)
        {
            spin_unlock(&task_dock_lock);
            free(items);
            continue;
        }

        size_t index = 0;
        for (TDB_t front_p = first_dock_block; front_p != NULL && index < current_count;
             front_p = front_p->next)
        {
            if (!front_p->mcount) continue;
            memcpy(items[index].path, front_p->path, sizeof(items[index].path));
            items[index].path[sizeof(items[index].path) - 1] = '\0';
            items[index].in_focus = front_p->in_focus;
            index++;
        }
        spin_unlock(&task_dock_lock);

        *items_out = items;
        return (int)index;
    }

    return 0;
}

static void clear_task_dock_item(int count)
{
    int x = task_dock_index_bx + 80 * count;
    draw_rect(sht_img, dock_ct_sheet, x, sht_img->scry - 48, x + 64, sht_img->scry - 1, DOCK_COL);
    draw_rect(sht_img, dock_ct_sheet, x, sht_img->scry - 24 - 63, x + 64, sht_img->scry - 49,
              {0, 0, 0, 0});
    refresh_part_sheet(sht_img, x, sht_img->scry - 24 - 63, x + 64, sht_img->scry);
}

static void paint_task_dock_item(const TASK_DOCK_RENDER_ITEM *item, int count)
{
    draw_rect(sht_img, dock_ct_sheet, task_dock_index_bx + 80 * count, sht_img->scry - 48,
              task_dock_index_bx + 80 * count + 64, sht_img->scry - 1, DOCK_COL);
    draw_rect(sht_img, dock_ct_sheet, task_dock_index_bx + 80 * count, sht_img->scry - 24 - 63,
              task_dock_index_bx + 80 * count + 64, sht_img->scry - 49, {0, 0, 0, 0});

    PrintPicture_blend(sht_img, dock_ct_sheet, task_dock_index_bx + 80 * count, sht_img->scry - 24 - 63, 64, 64,
                       (char *)item->path);

    if (item->in_focus)
    {
        for (int y = 0; y < 4; y++)
        {
            for (int x = 0; x < 16; x++)
            {
                if (in_focus_window_dock_ball_bitmap[y][x] == '#')
                {
                    draw_point(sht_img, dock_ct_sheet, x + task_dock_index_bx + 80 * count + 24,
                               y + sht_img->scry - 16, WIN_BLUE);
                }
            }
        }
    }
    else
    {
        for (int y = 0; y < 4; y++)
        {
            for (int x = 0; x < 4; x++)
            {
                if (out_focus_window_dock_ball_bitmap[y][x] == '#')
                {
                    draw_point(sht_img, dock_ct_sheet, x + task_dock_index_bx + 80 * count + 30,
                               y + sht_img->scry - 16, BGRAY);
                }
            }
        }
    }

    refresh_part_sheet(sht_img, task_dock_index_bx + 80 * count, sht_img->scry - 24 - 63,
                       task_dock_index_bx + 80 * count + 64, sht_img->scry);
}

extern bool have_full_screen_app;
bool user_dock_owns_dock_sheet = false;

void flush_task_dock()
{
    if (user_dock_owns_dock_sheet) return;
    if (have_full_screen_app) return;
    // Keep the metadata spin lock out of image decoding, allocation, and
    // compositor refresh. Those operations may yield or wait on other locks.
    if (mutex_lock_recoverable(&task_dock_render_lock) < 0) return;

    TASK_DOCK_RENDER_ITEM *items = NULL;
    int count = snapshot_task_dock(&items);
    if (count < 0)
    {
        mutex_unlock(&task_dock_render_lock);
        return;
    }

    int capacity = 0;
    if (sht_img != NULL && sht_img->scrx > (uint32_t)task_dock_index_bx)
        capacity = ((int)sht_img->scrx - task_dock_index_bx + 79) / 80;

    int rendered = count < capacity ? count : capacity;
    for (int i = 0; i < rendered; i++) paint_task_dock_item(&items[i], i);
    for (int i = rendered; i < capacity; i++) clear_task_dock_item(i);

    if (items != NULL) free(items);
    mutex_unlock(&task_dock_render_lock);
}

void abort_task_dock_render_for_process(pcb_t process)
{
    if (process == NULL) return;
    if (mutex_abort_for_process(&task_dock_render_lock, process))
    {
        write_serial_fmt("graphics: recovered task dock render lock for process %s pid=%u\n",
                         process->name, (unsigned)process->pid);
    }
}

void register_task_dock(WINDOWLSP window)
{
    if (user_dock_owns_dock_sheet || window == NULL) return;
    TDB_t new_win = (TDB_t)malloc(sizeof(TASK_DOCK_BLOCK));
    if (new_win == NULL) return;
    memset(new_win, 0, sizeof(TASK_DOCK_BLOCK));
    strcpy(new_win->path, "/system/resources/icon/unknowexe.png");
    new_win->mcount   = 1;
    new_win->windowls = window;
    new_win->next     = NULL;
    new_win->in_focus = false;
    new_win->min_mode = false;

    spin_lock(&task_dock_lock);
    TDB_t front_p = first_dock_block;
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
}

void unregister_task_dock(WINDOWLSP window)
{
    if (user_dock_owns_dock_sheet || window == NULL) return;
    TDB_t removed = NULL;
    spin_lock(&task_dock_lock);
    TDB_t front_p = first_dock_block;
    TDB_t front_p2 = NULL;
    while (front_p != NULL)
    {
        if (front_p->mcount && front_p->windowls == window)
        {
            if (front_p2 != NULL) front_p2->next = front_p->next;
            else first_dock_block->next = front_p->next;
            removed = front_p;
            break;
        }
        front_p2 = front_p;
        front_p  = front_p->next;
    }

    spin_unlock(&task_dock_lock);
    if (removed != NULL) free(removed);
}

void focus_window_dock(WINDOWLSP win)
{
    if (user_dock_owns_dock_sheet) return;
    spin_lock(&task_dock_lock);
    TDB_t front_p = first_dock_block;
    while (front_p != NULL)
    {
        front_p->in_focus = false;
        if (win != NULL && front_p->windowls == win) { front_p->in_focus = true; }
        front_p = front_p->next;
    }

    spin_unlock(&task_dock_lock);
    flush_task_dock();
}

void change_task_dock_icon(WINDOWLSP win, char *path)
{
    if (user_dock_owns_dock_sheet) return;
    spin_lock(&task_dock_lock);
    TDB_t front_p = first_dock_block;
    while (true)
    {
        front_p->in_focus = false;
        if (front_p->windowls == win)
        {
            memset(front_p->path, 0, sizeof(front_p->path));
            if (path != NULL)
            {
                strncpy(front_p->path, path, sizeof(front_p->path) - 1);
                front_p->path[sizeof(front_p->path) - 1] = '\0';
            }
        }
        if (front_p->next == NULL) { break; }
        front_p = front_p->next;
    }

    spin_unlock(&task_dock_lock);
    flush_task_dock();
}

void save_window_xy(WINDOWLSP win)
{
    if (user_dock_owns_dock_sheet) return;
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
    if (user_dock_owns_dock_sheet) return;
    if (have_full_screen_app) return;

    int scdx = fbc_addr->horizontal_resolution * 13 / 16 - 1;
    draw_rect(sht_img, dock_ct_sheet, scdx - 300, 28, scdx, 128, DOCK_COL);

    text_draw_in_rect(dock_ct_sheet, title, BLACK, scdx - 292, 32, 284, 30, 16);
    text_draw_in_rect(dock_ct_sheet, text, BLACK, scdx - 292, 66, 284, 24, 10);
    refresh_part_sheet(sht_img, scdx - 300, 28, scdx, 128);

    delay_s_hp(5);

    draw_rect(sht_img, dock_ct_sheet, scdx - 300, 28, scdx, 128, {0, 0, 0, 0});
    refresh_part_sheet(sht_img, scdx - 300, 28, scdx, 128);
}

bool logo_menu_just_born = false;
bool logo_menu_is_open = false;

void draw_logo_menu()
{
    if (user_dock_owns_dock_sheet) return;
    if (have_full_screen_app) return;
    int x1 = sht_img->scrx * 0.1875;
    draw_rect(sht_img, dock_ct_sheet, x1, 28, x1 + 99, 93, DOCK_COL);
    text_draw_in_rect(dock_ct_sheet, "重启", {0, 0, 0, 255}, x1 + 8, 28, 84, 22, 10);
    text_draw_in_rect(dock_ct_sheet, "关机", {0, 0, 0, 255}, x1 + 8, 50, 84, 22, 10);
    text_draw_in_rect(dock_ct_sheet, "刷新", {0, 0, 0, 255}, x1 + 8, 72, 84, 22, 10);
    refresh_part_sheet(sht_img, x1, 28, x1 + 100, 94);
    logo_menu_just_born = true;
    logo_menu_is_open = true;
}

void delete_logo_menu()
{
    if (user_dock_owns_dock_sheet) return;
    if (have_full_screen_app) { return; }
    if (logo_menu_just_born)
    {
        logo_menu_just_born = false;
        return;
    }

    int x1 = sht_img->scrx * 0.1875;
    draw_rect(sht_img, dock_ct_sheet, x1, 28, x1 + 99, 93, {0, 0, 0, 0});
    refresh_part_sheet(sht_img, x1, 28, x1 + 100, 94);
    logo_menu_is_open = false;
}
