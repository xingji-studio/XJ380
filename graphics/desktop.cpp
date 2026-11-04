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
#include <graphics/task_dock.h>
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
    TaskDockIcon icon;
    bool in_focus;
};

static volatile bool task_dock_dirty;
static volatile uint64_t task_dock_generation;
static bool icon_worker_started;

static int snapshot_task_dock(TASK_DOCK_RENDER_ITEM **items_out)
{
    if (items_out == NULL) return -1;
    *items_out = NULL;
    for (int attempt = 0; attempt < 3; attempt++)
    {
        size_t count = 0;
        spin_lock(&task_dock_lock);
        for (TDB_t item = first_dock_block; item != NULL; item = item->next)
            if (item->mcount) ++count;
        spin_unlock(&task_dock_lock);
        if (!count) return 0;
        TASK_DOCK_RENDER_ITEM *items = (TASK_DOCK_RENDER_ITEM *)malloc(count * sizeof(*items));
        if (!items) return -1;
        spin_lock(&task_dock_lock);
        size_t current = 0;
        for (TDB_t item = first_dock_block; item != NULL; item = item->next)
            if (item->mcount) ++current;
        if (current > count)
        {
            spin_unlock(&task_dock_lock);
            free(items);
            continue;
        }
        size_t index = 0;
        for (TDB_t item = first_dock_block; item != NULL && index < current; item = item->next)
        {
            if (!item->mcount) continue;
            retain_task_dock_icon(item->icon);
            items[index++] = {item->icon, item->in_focus};
        }
        spin_unlock(&task_dock_lock);
        *items_out = items;
        return (int)index;
    }
    return -1;
}

static void paint_task_dock_item(const TASK_DOCK_RENDER_ITEM *item, int index)
{
    constexpr int height = 87;
    SHEET_BUFFER tile[64 * height] = {};
    for (int y = 39; y < height; ++y)
        for (int x = 0; x < 64; ++x) tile[y * 64 + x] = DOCK_COL;
    const SHEET_BUFFER *pixels = item ? task_dock_icon_pixels(item->icon) : NULL;
    if (pixels)
        for (int offset = 0; offset < 64 * 64; ++offset)
            tile[offset] = LCD_AlphaBlend(pixels[offset], tile[offset], pixels[offset].a);
    else if (item)
        for (int y = 12; y < 52; ++y)
            for (int x = 12; x < 52; ++x) tile[y * 64 + x] = {80, 132, 190, 255};
    if (item)
    {
        int width = item->in_focus ? 16 : 4;
        int left = item->in_focus ? 24 : 30;
        SHEET_BUFFER focused_color = WIN_BLUE;
        SHEET_BUFFER inactive_color = BGRAY;
        for (int y = 0; y < 4; ++y)
            for (int x = 0; x < width; ++x)
                if ((item->in_focus ? in_focus_window_dock_ball_bitmap[y][x] :
                                     out_focus_window_dock_ball_bitmap[y][x]) == '#')
                    tile[(y + 71) * 64 + x + left] = item->in_focus ? focused_color : inactive_color;
    }
    int x = task_dock_index_bx + 80 * index;
    int y = (int)sht_img->scry - height;
    // The fixed dock sheet outlives application windows. Publish a small tile
    // under its lifetime/geometry lock; decoding and blending happened above.
    lock_sheet_manager();
    SHEET *sheet = dock_ct_sheet;
    if (sheet && sheet->buffer && x >= 0 && y >= 0 && x < (int)sheet->width && y < (int)sheet->height)
    {
        int width = (int)sheet->width - x < 64 ? (int)sheet->width - x : 64;
        int rows = (int)sheet->height - y < height ? (int)sheet->height - y : height;
        for (int row = 0; row < rows; ++row)
            memcpy((SHEET_BUFFER *)sheet->buffer + (size_t)(y + row) * sheet->width + x,
                   tile + row * 64, (size_t)width * sizeof(SHEET_BUFFER));
        sheet_manager_note_mutation();
    }
    unlock_sheet_manager();
    refresh_part_sheet(sht_img, x, y, x + 64, y + height);
}

extern bool have_full_screen_app;
bool user_dock_owns_dock_sheet = false;

void flush_task_dock()
{
    // GUI callers publish only an invalidation. No VFS, decode, allocation or
    // rendering remains in a window-create/focus/close lifetime transaction.
    __atomic_add_fetch(&task_dock_generation, 1ULL, __ATOMIC_RELEASE);
    __atomic_store_n(&task_dock_dirty, true, __ATOMIC_RELEASE);
}

static void task_dock_icon_worker(void *)
{
    for (;;)
    {
        if (process_task_dock_icon()) flush_task_dock();
        else scheduler_sleep_ns(10000000ULL);
    }
}

void task_dock_service_init()
{
    if (icon_worker_started) return;
    int64_t result = (int64_t)create_kernel_thread((void *)task_dock_icon_worker, NULL,
                                                   (char *)"dock-icons", NULL);
    icon_worker_started = result >= 0;
}

void service_task_dock()
{
    if (user_dock_owns_dock_sheet || have_full_screen_app || !sht_img || !dock_ct_sheet) return;
    if (!icon_worker_started && process_task_dock_icon()) flush_task_dock();
    if (!__atomic_exchange_n(&task_dock_dirty, false, __ATOMIC_ACQ_REL)) return;
    if (mutex_lock_recoverable(&task_dock_render_lock) < 0) return;
    uint64_t generation = __atomic_load_n(&task_dock_generation, __ATOMIC_ACQUIRE);
    TASK_DOCK_RENDER_ITEM *items = NULL;
    int count = snapshot_task_dock(&items);
    if (count >= 0)
    {
        int capacity = sht_img->scrx > (uint32_t)task_dock_index_bx ?
                       ((int)sht_img->scrx - task_dock_index_bx + 79) / 80 : 0;
        int rendered = count < capacity ? count : capacity;
        for (int index = 0; index < capacity; ++index)
        {
            if (__atomic_load_n(&task_dock_generation, __ATOMIC_ACQUIRE) != generation)
            {
                __atomic_store_n(&task_dock_dirty, true, __ATOMIC_RELEASE);
                break;
            }
            paint_task_dock_item(index < rendered ? &items[index] : NULL, index);
        }
        for (int index = 0; index < count; ++index) release_task_dock_icon(items[index].icon);
    }
    else __atomic_store_n(&task_dock_dirty, true, __ATOMIC_RELEASE);
    free(items);
    mutex_unlock(&task_dock_render_lock);
}

void abort_task_dock_render_for_process(pcb_t process)
{
    if (process && mutex_abort_for_process(&task_dock_render_lock, process)) flush_task_dock();
}

void register_task_dock(WINDOWLSP window)
{
    if (user_dock_owns_dock_sheet || !window) return;
    TDB_t item = (TDB_t)calloc(1, sizeof(TASK_DOCK_BLOCK));
    if (!item) return;
    strcpy(item->path, "/system/resources/icon/unknowexe.png");
    item->icon = prepare_task_dock_icon(item->path);
    item->mcount = 1;
    item->windowls = window;
    spin_lock(&task_dock_lock);
    TDB_t tail = first_dock_block;
    while (tail->next) tail = tail->next;
    tail->next = item;
    spin_unlock(&task_dock_lock);
    flush_task_dock();
}

void unregister_task_dock(WINDOWLSP window)
{
    if (user_dock_owns_dock_sheet || !window) return;
    TDB_t removed = NULL;
    spin_lock(&task_dock_lock);
    TDB_t previous = first_dock_block;
    for (TDB_t item = previous->next; item; item = item->next)
    {
        if (item->windowls == window)
        {
            previous->next = item->next;
            removed = item;
            break;
        }
        previous = item;
    }
    spin_unlock(&task_dock_lock);
    if (removed)
    {
        release_task_dock_icon(removed->icon);
        free(removed);
    }
    flush_task_dock();
}

void focus_window_dock(WINDOWLSP window)
{
    if (user_dock_owns_dock_sheet) return;
    spin_lock(&task_dock_lock);
    for (TDB_t item = first_dock_block; item; item = item->next)
        item->in_focus = window && item->windowls == window;
    spin_unlock(&task_dock_lock);
    flush_task_dock();
}

void change_task_dock_icon(WINDOWLSP window, char *path)
{
    if (user_dock_owns_dock_sheet || !window) return;
    TaskDockIcon icon = prepare_task_dock_icon(path);
    TaskDockIcon retired = 0;
    bool found = false;
    spin_lock(&task_dock_lock);
    for (TDB_t item = first_dock_block; item; item = item->next)
        if (item->windowls == window)
        {
            retired = item->icon;
            item->icon = icon;
            item->in_focus = false;
            item->path[0] = '\0';
            if (path) strncpy(item->path, path, sizeof(item->path) - 1);
            found = true;
            break;
        }
    spin_unlock(&task_dock_lock);
    release_task_dock_icon(found ? retired : icon);
    flush_task_dock();
}

void save_window_xy(WINDOWLSP window)
{
    if (user_dock_owns_dock_sheet || !window) return;
    spin_lock(&task_dock_lock);
    for (TDB_t item = first_dock_block; item; item = item->next)
        if (item->windowls == window)
        {
            item->bmx = window->w_sheet->bx;
            item->bmy = window->w_sheet->by;
            item->in_focus = false;
            item->min_mode = true;
            break;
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
