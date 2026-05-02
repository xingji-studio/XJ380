#include <cpu/lock.h>
#include <graphics/GOP.hpp>
#include <graphics/sheet.h>
#include <proto.hpp>

bool SheetIsRefreshing = false;
bool SheetIsCreating   = false;
bool allow_to_flush    = false;

extern SHEET *mouse_ct_sheet_img;

typedef struct
{
    int x1;
    int y1;
    int x2;
    int y2;
} SheetDamageRect;

enum
{
    SHEET_DAMAGE_QUEUE_CAPACITY = 8,
};

typedef struct
{
    SHEET_INFO      *sht;
    SheetDamageRect  rects[SHEET_DAMAGE_QUEUE_CAPACITY];
    uint8_t          count;
    bool             pending;
} SheetDamageQueueState;

static spin_t                g_sheet_damage_lock = SPIN_INIT;
static spin_t                g_sheet_flush_lock  = SPIN_INIT;
static SheetDamageQueueState g_sheet_damage_queue = {NULL, {}, 0, false};

static inline int rect_min_int(int a, int b)
{
    return a < b ? a : b;
}

static inline int rect_max_int(int a, int b)
{
    return a > b ? a : b;
}

static inline void sheet_damage_rect_set(SheetDamageRect *rect, int x1, int y1, int x2, int y2)
{
    rect->x1 = x1;
    rect->y1 = y1;
    rect->x2 = x2;
    rect->y2 = y2;
}

static inline bool sheet_damage_rect_intersects_or_touches(const SheetDamageRect *a, const SheetDamageRect *b)
{
    return a->x1 <= b->x2 && b->x1 <= a->x2 && a->y1 <= b->y2 && b->y1 <= a->y2;
}

static inline void sheet_damage_rect_union_into(SheetDamageRect *dst, const SheetDamageRect *src)
{
    dst->x1 = rect_min_int(dst->x1, src->x1);
    dst->y1 = rect_min_int(dst->y1, src->y1);
    dst->x2 = rect_max_int(dst->x2, src->x2);
    dst->y2 = rect_max_int(dst->y2, src->y2);
}

static inline uint64_t sheet_damage_rect_area(const SheetDamageRect *rect)
{
    return (uint64_t)(rect->x2 - rect->x1) * (uint64_t)(rect->y2 - rect->y1);
}

static void sheet_damage_queue_compact_locked(SheetDamageQueueState *queue)
{
    for (uint8_t i = 0; i < queue->count; ++i)
    {
        for (uint8_t j = i + 1; j < queue->count;)
        {
            if (!sheet_damage_rect_intersects_or_touches(&queue->rects[i], &queue->rects[j]))
            {
                ++j;
                continue;
            }

            sheet_damage_rect_union_into(&queue->rects[i], &queue->rects[j]);
            queue->rects[j] = queue->rects[queue->count - 1];
            queue->count--;
        }
    }

    queue->pending = queue->count != 0;
    if (!queue->pending)
    {
        queue->sht = NULL;
    }
}

static void sheet_damage_queue_push_locked(SheetDamageQueueState *queue, SHEET_INFO *sht, int x1, int y1, int x2, int y2)
{
    SheetDamageRect rect;
    sheet_damage_rect_set(&rect, x1, y1, x2, y2);

    if (queue->pending && queue->sht != sht)
    {
        queue->sht      = sht;
        queue->rects[0] = rect;
        queue->count    = 1;
        queue->pending  = true;
        return;
    }

    queue->sht = sht;

    for (uint8_t i = 0; i < queue->count;)
    {
        if (!sheet_damage_rect_intersects_or_touches(&queue->rects[i], &rect))
        {
            ++i;
            continue;
        }

        sheet_damage_rect_union_into(&rect, &queue->rects[i]);
        queue->rects[i] = queue->rects[queue->count - 1];
        queue->count--;
    }

    if (queue->count < SHEET_DAMAGE_QUEUE_CAPACITY)
    {
        queue->rects[queue->count++] = rect;
        queue->pending = true;
        return;
    }

    uint8_t  best_index  = 0;
    uint64_t best_growth = (uint64_t)-1;
    for (uint8_t i = 0; i < queue->count; ++i)
    {
        SheetDamageRect merged = queue->rects[i];
        sheet_damage_rect_union_into(&merged, &rect);
        uint64_t growth = sheet_damage_rect_area(&merged) - sheet_damage_rect_area(&queue->rects[i]);
        if (growth < best_growth)
        {
            best_growth = growth;
            best_index  = i;
        }
    }

    sheet_damage_rect_union_into(&queue->rects[best_index], &rect);
    sheet_damage_queue_compact_locked(queue);
}

static size_t sheet_buffer_bytes(uint32_t width, uint32_t height)
{
    return (size_t)width * (size_t)height * sizeof(SHEET_BUFFER);
}

static void *alloc_shared_sheet_buffer(size_t bytes)
{
    void *buffer = calloc(1, bytes);
    if (buffer != NULL) return buffer;

    write_serial_string("Cannot allocate memory for shared sheet buffer. System halted.\n");
    while (1)
    {
        __asm__ __volatile__("hlt");
    }
}

static bool is_valid_sheet_buffer(const void *buffer)
{
    return buffer != NULL && (uint64_t)buffer >= get_physical_memory_offset();
}

static bool clip_sheet_copy_region(const SHEET *dst_sheet, int *dst_x, int *dst_y,
                                   int *src_x, int *src_y, int *width, int *height)
{
    if (!dst_sheet || !is_valid_sheet_buffer(dst_sheet->buffer)) return false;

    int dx = *dst_x;
    int dy = *dst_y;
    int sx = *src_x;
    int sy = *src_y;
    int w  = *width;
    int h  = *height;

    if (w <= 0 || h <= 0) return false;

    if (dx < 0)
    {
        sx += -dx;
        w += dx;
        dx = 0;
    }
    if (dy < 0)
    {
        sy += -dy;
        h += dy;
        dy = 0;
    }

    if (dx >= (int)dst_sheet->width || dy >= (int)dst_sheet->height) return false;

    if (dx + w > (int)dst_sheet->width) w = (int)dst_sheet->width - dx;
    if (dy + h > (int)dst_sheet->height) h = (int)dst_sheet->height - dy;
    if (sx < 0 || sy < 0 || w <= 0 || h <= 0) return false;

    *dst_x  = dx;
    *dst_y  = dy;
    *src_x  = sx;
    *src_y  = sy;
    *width  = w;
    *height = h;
    return true;
}

static inline bool is_point_in_sheet_rect(const SHEET *sheet, int x, int y)
{
    if (sheet == NULL) return false;
    return sheet->bx <= x && sheet->bx + (int)sheet->width > x &&
           sheet->by <= y && sheet->by + (int)sheet->height > y;
}

static inline bool is_sheet_pixel_visible_at(const SHEET *sheet, int x, int y)
{
    if (sheet == NULL || !is_valid_sheet_buffer(sheet->buffer)) return false;

    int lx = x - sheet->bx;
    int ly = y - sheet->by;
    if (lx < 0 || ly < 0 || lx >= (int)sheet->width || ly >= (int)sheet->height) return false;

    SHEET_BUFFER *buf = (SHEET_BUFFER *)sheet->buffer;
    return buf[ly * (int)sheet->width + lx].a != 0;
}

static SHEET *sheet_tail(SHEET_INFO *sht)
{
    if (sht == NULL || sht->start == NULL) return NULL;

    SHEET *node = sht->start;
    while (node->next != NULL)
    {
        node = node->next;
    }
    return node;
}

static int sheet_count(const SHEET_INFO *sht)
{
    int count = 0;
    if (sht == NULL) return 0;

    for (SHEET *node = sht->start; node != NULL; node = node->next)
    {
        count++;
    }
    return count;
}

static void sync_sheet_num(SHEET_INFO *sht)
{
    int count = sheet_count(sht);
    sht->sheet_num = count > 0 ? (uint16_t)(count - 1) : (uint16_t)-1;
}

static SHEET *sheet_at_index(SHEET_INFO *sht, int index)
{
    if (sht == NULL || index < 0) return NULL;

    SHEET *node = sht->start;
    for (int i = 0; node != NULL; i++, node = node->next)
    {
        if (i == index) return node;
    }
    return NULL;
}

static int sheet_index_of(SHEET_INFO *sht, SHEET *target)
{
    if (sht == NULL || target == NULL) return -1;

    SHEET *node = sht->start;
    for (int index = 0; node != NULL; index++, node = node->next)
    {
        if (node == target) return index;
    }
    return -1;
}

static void sheet_detach(SHEET_INFO *sht, SHEET *sheet)
{
    if (sht == NULL || sheet == NULL) return;

    if (sheet->front != NULL)
    {
        sheet->front->next = sheet->next;
    }
    else
    {
        sht->start = sheet->next;
    }

    if (sheet->next != NULL)
    {
        sheet->next->front = sheet->front;
    }

    sheet->front = NULL;
    sheet->next  = NULL;
}

static void sheet_insert_before(SHEET_INFO *sht, SHEET *anchor, SHEET *sheet)
{
    if (sht == NULL || sheet == NULL) return;

    if (anchor == NULL)
    {
        SHEET *tail = sheet_tail(sht);
        if (tail == NULL)
        {
            sht->start = sheet;
            sheet->front = NULL;
            sheet->next  = NULL;
            return;
        }

        tail->next  = sheet;
        sheet->front = tail;
        sheet->next  = NULL;
        return;
    }

    sheet->next  = anchor;
    sheet->front = anchor->front;
    if (anchor->front != NULL)
    {
        anchor->front->next = sheet;
    }
    else
    {
        sht->start = sheet;
    }
    anchor->front = sheet;
}

static int default_insert_index(int count)
{
    if (count <= 2) return count;
    return count - 2;
}

static void compose_sheet_row(SHEET_BUFFER *dst_row, SHEET_BUFFER *src_row, int width)
{
    for (int x = 0; x < width; x++)
    {
        SHEET_BUFFER src = src_row[x];
        if (src.a == 0) continue;

        if (src.a == 255)
        {
            dst_row[x] = src;
            continue;
        }

        SHEET_BUFFER dst = dst_row[x];
        uint32_t alpha     = src.a;
        uint32_t inv_alpha = 255 - alpha;

        dst_row[x].r = (uint8_t)((src.r * alpha + dst.r * inv_alpha + 127) / 255);
        dst_row[x].g = (uint8_t)((src.g * alpha + dst.g * inv_alpha + 127) / 255);
        dst_row[x].b = (uint8_t)((src.b * alpha + dst.b * inv_alpha + 127) / 255);

        uint32_t out_alpha = alpha + (dst.a * inv_alpha + 127) / 255;
        dst_row[x].a = out_alpha > 255 ? 255 : (uint8_t)out_alpha;
    }
}

void init_foxland(SHEET_INFO *sht)
{
    sht->foxland.fl_peek_buffer = NULL;
    sht->foxland.peek_sign      = NULL;
    sht->foxland.opaque_count   = NULL;
}

void init_sheet(const FrameBufferConfig &fbc, SHEET_INFO *sht)
{
    write_serial_string("Initializing Sheet Manager...\n");

    sht->fbc        = &fbc;
    sht->scrx       = fbc.horizontal_resolution;
    sht->scry       = fbc.vertical_resolution;
    sht->start      = NULL;
    sht->temp_buffer = alloc_shared_sheet_buffer(sheet_buffer_bytes(sht->scrx, sht->scry));
    sht->sheet_num   = (uint16_t)-1;

    init_foxland(sht);

    write_serial_string("Sheet Manager Initialize Success.\n");
}

void create_sheet(SHEET_INFO *sht, uint32_t bx, uint32_t by, uint32_t x, uint32_t y, uint32_t type, int16_t index,
                  SHEET **sheet)
{
    while (true)
    {
        if (!SheetIsRefreshing && !SheetIsCreating) break;
    }

    SheetIsCreating = true;

    SHEET *new_sheet = (SHEET *)malloc(sizeof(SHEET));
    memset(new_sheet, 0, sizeof(SHEET));

    new_sheet->bx        = (int)bx;
    new_sheet->by        = (int)by;
    new_sheet->width     = x;
    new_sheet->height    = y;
    new_sheet->type      = type;
    new_sheet->buffer    = alloc_shared_sheet_buffer(sheet_buffer_bytes(x, y));
    new_sheet->is_change = true;

    int count = sheet_count(sht);
    if (index == 0)
    {
        sheet_insert_before(sht, sht->start, new_sheet);
    }
    else if (index > 0)
    {
        SHEET *anchor = sheet_at_index(sht, index);
        sheet_insert_before(sht, anchor, new_sheet);
    }
    else
    {
        int default_index = default_insert_index(count);
        SHEET *anchor = sheet_at_index(sht, default_index);
        sheet_insert_before(sht, anchor, new_sheet);
    }

    sync_sheet_num(sht);
    *sheet = new_sheet;

    SheetIsCreating = false;
}

uint32_t getBX(SHEET_INFO *sht, SHEET *csheet)
{
    (void)sht;
    return csheet ? (uint32_t)csheet->bx : 0;
}

uint32_t getBY(SHEET_INFO *sht, SHEET *csheet)
{
    (void)sht;
    return csheet ? (uint32_t)csheet->by : 0;
}

uint32_t getXsize(SHEET_INFO *sht, SHEET *csheet)
{
    (void)sht;
    return csheet ? csheet->width : 0;
}

uint32_t getYsize(SHEET_INFO *sht, SHEET *csheet)
{
    (void)sht;
    return csheet ? csheet->height : 0;
}

SHEET *found_sheet(SHEET_INFO *sht, uint32_t x, uint32_t y)
{
    if (sht == NULL || sht->start == NULL) return NULL;

    for (SHEET *node = sheet_tail(sht); node != NULL; node = node->front)
    {
        if (is_point_in_sheet_rect(node, (int)x, (int)y))
        {
            return node;
        }
    }
    return NULL;
}

SHEET *found_sheetmb(SHEET_INFO *sht, uint32_t x, uint32_t y)
{
    if (sht == NULL || sht->start == NULL) return NULL;

    for (SHEET *node = sheet_tail(sht); node != NULL; node = node->front)
    {
        if (node == mouse_ct_sheet_img) continue;
        if (!is_point_in_sheet_rect(node, (int)x, (int)y)) continue;
        if (!is_sheet_pixel_visible_at(node, (int)x, (int)y)) continue;

        if (node->type == MovableSheetType || node->type == NoEdgeWindowSheetType ||
            node->type == TopWindowSheetType)
        {
            return node;
        }

        return NULL;
    }

    return NULL;
}

SHEET *found_sheet_movable(SHEET_INFO *sht, uint32_t x, uint32_t y)
{
    if (sht == NULL || sht->start == NULL) return NULL;

    for (SHEET *node = sheet_tail(sht); node != NULL; node = node->front)
    {
        if (node == mouse_ct_sheet_img) continue;
        if (!is_point_in_sheet_rect(node, (int)x, (int)y)) continue;
        if (!is_sheet_pixel_visible_at(node, (int)x, (int)y)) continue;

        if (node->type == MovableSheetType)
        {
            if (node->bx + 22 <= (int)x && node->bx + (int)node->width - 32 >= (int)x &&
                node->by <= (int)y && node->by + 22 >= (int)y)
            {
                return node;
            }
            return NULL;
        }

        if (node->type == NoEdgeWindowSheetType)
        {
            return node;
        }

        if (node->type == TopWindowSheetType)
        {
            return NULL;
        }

        return NULL;
    }

    return NULL;
}

void change_sheet_type(SHEET_INFO *sht, SHEET *csheet, uint32_t new_type)
{
    (void)sht;
    if (!csheet) return;
    csheet->type = new_type;
}

SHEET *get_sheet(SHEET_INFO *sht, SHEET *csheet)
{
    (void)sht;
    return csheet;
}

void setBX(SHEET_INFO *sht, SHEET *csheet, uint32_t num)
{
    (void)sht;
    if (!csheet) return;
    csheet->bx = (int)num;
}

void setBY(SHEET_INFO *sht, SHEET *csheet, uint32_t num)
{
    (void)sht;
    if (!csheet) return;
    csheet->by = (int)num;
}

void delete_sheet(SHEET_INFO *sht, SHEET *csheet)
{
    if (!sht || !csheet) return;

    while (true)
    {
        if (!SheetIsCreating && !SheetIsRefreshing) break;
    }

    SheetIsCreating = true;

    sheet_detach(sht, csheet);
    sync_sheet_num(sht);

    if (csheet->buffer != NULL)
    {
        free(csheet->buffer);
    }
    memset(csheet, 0, sizeof(SHEET));
    free(csheet);

    SheetIsCreating = false;
}

void lift_sheet(SHEET_INFO *sht, SHEET *csheet)
{
    if (!sht || !csheet) return;

    while (true)
    {
        if (!SheetIsRefreshing && !SheetIsCreating) break;
    }

    int count = sheet_count(sht);
    if (count <= 2) return;
    if (sheet_index_of(sht, csheet) < 0) return;

    SheetIsCreating = true;

    sheet_detach(sht, csheet);

    int target_index = count > 3 ? (count - 3) : 1;
    SHEET *anchor = sheet_at_index(sht, target_index);
    sheet_insert_before(sht, anchor, csheet);
    sync_sheet_num(sht);

    SheetIsCreating = false;
}

static bool clip_refresh_region(SHEET_INFO *sht, int *bex1, int *bey1, int *bex2, int *bey2)
{
    if (sht == NULL) return false;

    if (*bex1 < 0) *bex1 = 0;
    if (*bey1 < 0) *bey1 = 0;
    if (*bex2 > (int)sht->scrx) *bex2 = (int)sht->scrx;
    if (*bey2 > (int)sht->scry) *bey2 = (int)sht->scry;
    if (*bex1 >= *bex2 || *bey1 >= *bey2) return false;

    return true;
}

static void refresh_part_sheet_now(SHEET_INFO *sht, int bex1, int bey1, int bex2, int bey2)
{
    if (!clip_refresh_region(sht, &bex1, &bey1, &bex2, &bey2)) return;

    SheetIsRefreshing = true;

    SHEET_BUFFER *temp_buf_base = (SHEET_BUFFER *)sht->temp_buffer;
    int refresh_width = bex2 - bex1;

    for (int y = bey1; y < bey2; y++)
    {
        int offset = y * (int)sht->scrx + bex1;
        memset(&temp_buf_base[offset], 0, (size_t)refresh_width * sizeof(SHEET_BUFFER));
    }

    for (SHEET *st = sht->start; st != NULL; st = st->next)
    {
        if (!is_valid_sheet_buffer(st->buffer)) continue;

        int vx0 = rect_max_int(bex1, st->bx);
        int vy0 = rect_max_int(bey1, st->by);
        int vx1 = rect_min_int(bex2, st->bx + (int)st->width);
        int vy1 = rect_min_int(bey2, st->by + (int)st->height);
        if (vx0 >= vx1 || vy0 >= vy1) continue;

        SHEET_BUFFER *st_buf = (SHEET_BUFFER *)st->buffer;
        int width = vx1 - vx0;

        for (int y = vy0; y < vy1; y++)
        {
            int screen_off = y * (int)sht->scrx + vx0;
            int st_off = (y - st->by) * (int)st->width + (vx0 - st->bx);
            compose_sheet_row(&temp_buf_base[screen_off], &st_buf[st_off], width);
        }
    }

    uint8_t *frame_buffer = (uint8_t *)sht->fbc->frame_buffer;
    uint32_t pixels_per_scan_line = sht->fbc->pixels_per_scan_line;
    size_t row_bytes = (size_t)(bex2 - bex1) * sizeof(SHEET_BUFFER);

    if (sht->fbc->pixel_format == PixelFormat::kRGBR)
    {
        for (int y = bey1; y < bey2; y++)
        {
            SHEET_BUFFER *src_line = &temp_buf_base[y * (int)sht->scrx + bex1];
            uint8_t *dst_line = frame_buffer + (y * pixels_per_scan_line + bex1) * 4;
            memcpy(dst_line, src_line, row_bytes);
        }
    }
    else
    {
        for (int y = bey1; y < bey2; y++)
        {
            SHEET_BUFFER *src_line = &temp_buf_base[y * (int)sht->scrx + bex1];
            uint8_t *dst_line = frame_buffer + (y * pixels_per_scan_line + bex1) * 4;

            for (int x = 0; x < bex2 - bex1; x++)
            {
                dst_line[x * 4 + 0] = src_line[x].b;
                dst_line[x * 4 + 1] = src_line[x].g;
                dst_line[x * 4 + 2] = src_line[x].r;
                dst_line[x * 4 + 3] = 0;
            }
        }
    }

    serial_redraw_screen_overlay_part(bex1, bey1, bex2, bey2);
    SheetIsRefreshing = false;
}

void refresh_part_sheet(SHEET_INFO *sht, int bex1, int bey1, int bex2, int bey2)
{
    if (!allow_to_flush) return;
    if (!clip_refresh_region(sht, &bex1, &bey1, &bex2, &bey2)) return;

    spin_lock(&g_sheet_damage_lock);
    sheet_damage_queue_push_locked(&g_sheet_damage_queue, sht, bex1, bey1, bex2, bey2);
    spin_unlock(&g_sheet_damage_lock);
}

void refresh_sheet(SHEET_INFO *sht)
{
    if (sht == NULL) return;
    refresh_part_sheet(sht, 0, 0, (int)sht->scrx, (int)sht->scry);
}

void flush_sheet_damage_queue(SHEET_INFO *sht)
{
    if (!allow_to_flush || sht == NULL) return;

    spin_lock(&g_sheet_flush_lock);
    while (true)
    {
        SHEET_INFO     *pending_sht = NULL;
        SheetDamageRect rect        = {0, 0, 0, 0};

        spin_lock(&g_sheet_damage_lock);
        if (g_sheet_damage_queue.pending && g_sheet_damage_queue.sht == sht && g_sheet_damage_queue.count != 0)
        {
            pending_sht = g_sheet_damage_queue.sht;
            rect = g_sheet_damage_queue.rects[g_sheet_damage_queue.count - 1];
            g_sheet_damage_queue.count--;
            g_sheet_damage_queue.pending = g_sheet_damage_queue.count != 0;
            if (!g_sheet_damage_queue.pending)
            {
                g_sheet_damage_queue.sht = NULL;
            }
        }
        spin_unlock(&g_sheet_damage_lock);

        if (pending_sht == NULL) break;
        refresh_part_sheet_now(pending_sht, rect.x1, rect.y1, rect.x2, rect.y2);
    }
    spin_unlock(&g_sheet_flush_lock);
}

uint32_t get_hor()
{
    return fbc_addr->horizontal_resolution;
}

uint32_t get_ver()
{
    return fbc_addr->vertical_resolution;
}

void copy_buffer_by_id(SHEET_INFO *sht, SHEET *dst_sheet, SHEET_BUFFER *src, uint32_t dst_x, uint32_t dst_y,
                       uint32_t width, uint32_t height)
{
    (void)sht;
    if (!dst_sheet || src == NULL) return;

    int dst_x_i = (int)dst_x;
    int dst_y_i = (int)dst_y;
    int src_x_i = 0;
    int src_y_i = 0;
    int width_i = (int)width;
    int height_i = (int)height;
    int src_stride = (int)width;
    if (!clip_sheet_copy_region(dst_sheet, &dst_x_i, &dst_y_i, &src_x_i, &src_y_i, &width_i, &height_i)) return;

    SHEET_BUFFER *dst = (SHEET_BUFFER *)dst_sheet->buffer;
    for (int y = 0; y < height_i; y++)
    {
        SHEET_BUFFER *dst_row = &dst[(dst_y_i + y) * (int)dst_sheet->width + dst_x_i];
        SHEET_BUFFER *src_row = &src[(src_y_i + y) * src_stride + src_x_i];
        memcpy(dst_row, src_row, (size_t)width_i * sizeof(SHEET_BUFFER));
    }
}

void copy_buffer_by_id_without_alpha(SHEET_INFO *sht, SHEET *dst_sheet, SHEET_BUFFER *src, uint32_t dst_x,
                                     uint32_t dst_y, uint32_t width, uint32_t height)
{
    (void)sht;
    if (!dst_sheet || src == NULL) return;

    int dst_x_i = (int)dst_x;
    int dst_y_i = (int)dst_y;
    int src_x_i = 0;
    int src_y_i = 0;
    int width_i = (int)width;
    int height_i = (int)height;
    int src_stride = (int)width;
    if (!clip_sheet_copy_region(dst_sheet, &dst_x_i, &dst_y_i, &src_x_i, &src_y_i, &width_i, &height_i)) return;

    SHEET_BUFFER *dst = (SHEET_BUFFER *)dst_sheet->buffer;
    for (int y = 0; y < height_i; y++)
    {
        SHEET_BUFFER *dst_row = &dst[(dst_y_i + y) * (int)dst_sheet->width + dst_x_i];
        SHEET_BUFFER *src_row = &src[(src_y_i + y) * src_stride + src_x_i];
        for (int x = 0; x < width_i; x++)
        {
            SHEET_BUFFER pixel = src_row[x];
            if (pixel.a > 10) dst_row[x] = pixel;
        }
    }
}

SHEET_BUFFER LCD_AlphaBlend(SHEET_BUFFER foreground_color, SHEET_BUFFER background_color, uint8_t alpha);

void copy_buffer_blend_by_id(SHEET_INFO *sht, SHEET *dst_sheet, SHEET_BUFFER *src, uint32_t dst_x, uint32_t dst_y,
                             uint32_t width, uint32_t height)
{
    (void)sht;
    if (!dst_sheet || src == NULL) return;

    int dst_x_i = (int)dst_x;
    int dst_y_i = (int)dst_y;
    int src_x_i = 0;
    int src_y_i = 0;
    int width_i = (int)width;
    int height_i = (int)height;
    int src_stride = (int)width;
    if (!clip_sheet_copy_region(dst_sheet, &dst_x_i, &dst_y_i, &src_x_i, &src_y_i, &width_i, &height_i)) return;

    SHEET_BUFFER *dst = (SHEET_BUFFER *)dst_sheet->buffer;
    for (int y = 0; y < height_i; y++)
    {
        SHEET_BUFFER *dst_row = &dst[(dst_y_i + y) * (int)dst_sheet->width + dst_x_i];
        SHEET_BUFFER *src_row = &src[(src_y_i + y) * src_stride + src_x_i];
        for (int x = 0; x < width_i; x++)
        {
            SHEET_BUFFER pixel = src_row[x];
            if (pixel.a == 0) continue;
            if (pixel.a == 255)
            {
                dst_row[x] = pixel;
                continue;
            }
            dst_row[x] = LCD_AlphaBlend(pixel, dst_row[x], pixel.a);
        }
    }
}

void *get_sheet_buffer(SHEET_INFO *sht, SHEET *csheet)
{
    (void)sht;
    if (!csheet) return NULL;
    return csheet->buffer;
}

SHEET *found_sheet_byid(SHEET_INFO *sht, SHEET *csheet)
{
    (void)sht;
    return csheet;
}
