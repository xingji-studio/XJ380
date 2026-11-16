#include <proto.hpp>
#define STB_IMAGE_IMPLEMENTATION
#define STBI_NO_THREAD_LOCALS
#include "./stbi.h"
#define STB_IMAGE_RESIZE_IMPLEMENTATION
#include "./stbir.h"

#include <fs/vfs/vfs.h>
#include <mutex.h>
#include <graphics/task_dock.h>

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

/**
 * @brief 显示图片（并进行混色）
 * 
 * @param sht 图层信息结构
 * @param ct_sheet 图层编号
 * @param x 放置位置
 * @param y 放置位置
 * @param ow 目标宽度
 * @param oh 目标高度
 * @param path 路径
 */
/*
 * Image decoding and resizing use stb's process-global decoder state, so the
 * operations still need serialization.  This must be a sleeping/yielding
 * mutex, however: decoding a full-screen image can take hundreds of
 * milliseconds under QEMU.  A spin lock disables interrupts for the whole
 * decode and makes every other CPU spin with interrupts disabled as well,
 * which looks like a machine-wide hang.
 */
static mutex_t PPlk = {SPIN_INIT, MUTEX_UNLOCKED, NULL, NULL, 0, false};

struct image_decode_guard
{
    bool locked;

    image_decode_guard() : locked(mutex_lock_recoverable(&PPlk) == 0) {}

    ~image_decode_guard()
    {
        if (locked) mutex_unlock(&PPlk);
    }
};

void abort_image_decode_for_process(pcb_t process)
{
    if (mutex_abort_for_process(&PPlk, process))
    {
        try_write_serial_fmt("graphics: recovered image decode lock for process %s pid=%u\n", process->name,
                             (unsigned)process->pid);
    }
}

// A bounded task-bar thumbnail is decoded once from bytes already read with
// the requesting application's rights. The decoder thread never reopens paths.
bool decode_task_dock_icon(const uint8_t *encoded, size_t length, SHEET_BUFFER *pixels)
{
    if (!encoded || !pixels || !length || length > 2 * 1024 * 1024) return false;
    image_decode_guard guard;
    if (!guard.locked) return false;
    int width, height, channels;
    if (!stbi_info_from_memory(encoded, (int)length, &width, &height, &channels) ||
        width <= 0 || height <= 0 || width > 2048 || height > 2048)
        return false;
    stbi_uc *source = stbi_load_from_memory(encoded, (int)length, &width, &height, &channels, 4);
    if (!source) return false;
    bool resized = stbir_resize_uint8(source, width, height, 0, (uint8_t *)pixels, 64, 64, 0, 4) != 0;
    stbi_image_free(source);
    return resized;
}

void PrintPicture_blend(SHEET_INFO *sht, SHEET *csheet, int x, int y, int ow, int oh, char *path)
{
    image_decode_guard guard;
    if (!guard.locked) return;
    int        w, h, bpp;
    vfs_node_t v = vfs_open(path);
    if (!v)
    {
        try_write_serial_fmt("PrintPic: cannot open '%s'\n", path);
        return;
    }
    unsigned char *bf = (unsigned char *)malloc(v->size);
    if (!bf)
    {
        try_write_serial_fmt("PrintPic: failed to allocate %u bytes for '%s'\n", (unsigned)v->size, path);
        vfs_close(v);
        return;
    }
    if (vfs_read(v, (uint8_t *)bf, 0, v->size) != v->size)
    {
        try_write_serial_fmt("PrintPicture_blend: read failed for '%s' (%u bytes)\n", path, (unsigned)v->size);
        free(bf);
        vfs_close(v);
        return;
    }
    stbi_uc *b = stbi_load_from_memory(bf, v->size, &w, &h, &bpp, 4);
    /* source memory no longer needed after load */
    free(bf);
    if (!b)
    {
        try_write_serial_fmt("PrintPicture_blend: decode failed for '%s' (%u bytes)\n", path, (unsigned)v->size);
        try_write_serial_fmt("STBI Failure Reason: %s\n", stbi_failure_reason());
        vfs_close(v);
        return;
    }
    uint8_t *b1 = (uint8_t *)malloc(ow * oh * 4);
    if (!b1)
    {
        try_write_serial_fmt("PrintPic: output buffer allocate failed (%u bytes) for '%s' (ow=%d,oh=%d)\n",
                             (unsigned)(ow * oh * 4), path, ow, oh);
        stbi_image_free(b);
        vfs_close(v);
        return;
    }
    stbir_resize_uint8(b, w, h, 0, b1, ow, oh, 0, 4);
    SHEET_BUFFER *buff = (SHEET_BUFFER *)b1;

    SHEET *front_p = csheet;
    SHEET_BUFFER *SheetBuffer = (SHEET_BUFFER *)(front_p->buffer);
    for (int i = 0; i < oh; i++)
    {
        for (int j = 0; j < ow; j++)
        {
            int dst_y = i + y;
            int dst_x = j + x;
            if (dst_x < 0 || dst_y < 0 || dst_x >= (int)front_p->width || dst_y >= (int)front_p->height) continue;
            if (buff[i * ow + j].a == 0) continue;
            SheetBuffer[dst_y * front_p->width + dst_x] =
                LCD_AlphaBlend(buff[i * ow + j], SheetBuffer[dst_y * front_p->width + dst_x], buff[i * ow + j].a);
        }
    }
    free(b1);
    stbi_image_free(b);
    vfs_close(v);
}

/**
 * @brief 显示图片
 * 
 * @param sht 图层信息结构
 * @param ct_sheet 图层编号
 * @param x 放置位置
 * @param y 放置位置
 * @param ow 目标宽度
 * @param oh 目标高度
 * @param path 路径
 */
void PrintPicture(SHEET_INFO *sht, SHEET *csheet, int x, int y, int ow, int oh, char *path)
{
    image_decode_guard guard;
    if (!guard.locked) return;
    int        w, h, bpp;
    vfs_node_t v = vfs_open(path);
    if (!v)
    {
        try_write_serial_fmt("PrintPicture: cannot open '%s'\n", path);
        return;
    }
    unsigned char *bf = (unsigned char *)malloc(v->size);
    if (!bf)
    {
        try_write_serial_fmt("PrintPicture: failed to allocate %u bytes for '%s'\n", (unsigned)v->size, path);
        vfs_close(v);
        return;
    }
    if (vfs_read(v, (uint8_t *)bf, 0, v->size) != v->size)
    {
        try_write_serial_fmt("PrintPicture: read failed for '%s' (%u bytes)\n", path, (unsigned)v->size);
        free(bf);
        vfs_close(v);
        return;
    }
    stbi_uc *b = stbi_load_from_memory(bf, v->size, &w, &h, &bpp, 4);
    free(bf);
    if (!b)
    {
        try_write_serial_fmt("PrintPic_PNG: decode failed for '%s' (%u bytes)\n", path, (unsigned)v->size);
        vfs_close(v);
        return;
    }
    uint8_t *b1 = (uint8_t *)malloc(ow * oh * 4);
    if (!b1)
    {
        try_write_serial_fmt("PrintPic: output buffer allocate failed (%u bytes) for '%s' (ow=%d,oh=%d)\n",
                             (unsigned)(ow * oh * 4), path, ow, oh);
        stbi_image_free(b);
        vfs_close(v);
        return;
    }
    stbir_resize_uint8(b, w, h, 0, b1, ow, oh, 0, 4);
    SHEET_BUFFER *buff = (SHEET_BUFFER *)b1;

    SHEET *front_p = csheet;
    SHEET_BUFFER *SheetBuffer = (SHEET_BUFFER *)(front_p->buffer);
    for (int i = 0; i < oh; i++)
    {
        for (int j = 0; j < ow; j++)
        {
            int dst_y = i + y;
            int dst_x = j + x;
            if (dst_x < 0 || dst_y < 0 || dst_x >= (int)front_p->width || dst_y >= (int)front_p->height) continue;
            SheetBuffer[dst_y * front_p->width + dst_x] = buff[i * ow + j];
        }
    }
    free(b1);
    stbi_image_free(b);
    vfs_close(v);
}

bool LoadPicture(SHEET_BUFFER *buffer, int ow, int oh, char *path)
{
    image_decode_guard guard;
    if (!guard.locked) return false;
    int        w, h, bpp;
    vfs_node_t v = vfs_open(path);
    if (!v)
    {
        try_write_serial_fmt("LoadPicture: cannot open '%s'\n", path);
        return false;
    }
    unsigned char *bf = (unsigned char *)malloc(v->size);
    if (!bf)
    {
        try_write_serial_fmt("LoadPicture: failed to allocate %u bytes for '%s'\n", (unsigned)v->size, path);
        vfs_close(v);
        return false;
    }
    if (vfs_read(v, (uint8_t *)bf, 0, v->size) != v->size)
    {
        try_write_serial_fmt("LoadPicture: read failed for '%s' (%u bytes)\n", path, (unsigned)v->size);
        free(bf);
        vfs_close(v);
        return false;
    }
    stbi_uc *b = stbi_load_from_memory(bf, v->size, &w, &h, &bpp, 4);
    free(bf);
    if (!b)
    {
        try_write_serial_fmt("LoadPicture: decode failed for '%s' (%u bytes)\n", path, (unsigned)v->size);
        vfs_close(v);
        return false;
    }
    // The viewer caches native-resolution RGBA; preserve those pixels exactly
    // and avoid running a resampling pass when no scaling is requested.
    int ok = 1;
    if (w == ow && h == oh) memcpy(buffer, b, (size_t)w * h * 4);
    else ok = stbir_resize_uint8(b, w, h, 0, (uint8_t *)(buffer), ow, oh, 0, 4);
    stbi_image_free(b);
    vfs_close(v);
    return ok != 0;
}

void LoadPictureOgM(SHEET_BUFFER **buffer, char *path)
{
    image_decode_guard guard;
    if (!guard.locked) return;
    int        w, h, bpp;
    vfs_node_t v = vfs_open(path);
    if (!v)
    {
        try_write_serial_fmt("LoadPictureOgM: cannot open '%s'\n", path);
        return;
    }
    unsigned char *bf = (unsigned char *)malloc(v->size);
    if (!bf)
    {
        try_write_serial_fmt("LoadPictureOgM: failed to allocate %u bytes for '%s'\n", (unsigned)v->size, path);
        vfs_close(v);
        return;
    }
    if (vfs_read(v, (uint8_t *)bf, 0, v->size) != v->size)
    {
        try_write_serial_fmt("LoadPictureOgM: read failed for '%s' (%u bytes)\n", path, (unsigned)v->size);
        free(bf);
        vfs_close(v);
        return;
    }
    stbi_uc *b = stbi_load_from_memory(bf, v->size, &w, &h, &bpp, 4);
    if (!b)
    {
        try_write_serial_fmt("LoadPictureOgM: decode failed for '%s' (%u bytes)\n", path, (unsigned)v->size);
        free(bf);
        vfs_close(v);
        return;
    }
    *buffer = (SHEET_BUFFER *)malloc((size_t)w * h * 4);
    if (!*buffer)
    {
        try_write_serial_fmt("LoadPictureOgM: output buffer alloc failed (%u bytes) for '%s'\n",
                             (unsigned)((size_t)w * h * 4), path);
        stbi_image_free(b);
        free(bf);
        vfs_close(v);
        return;
    }
    stbir_resize_uint8(b, w, h, 0, (uint8_t *)(*buffer), w, h, 0, 4);
    stbi_image_free(b);
    free(bf);
    vfs_close(v);
}

void GetPictureSize(int *w, int *h, char *path)
{
    if (w == NULL || h == NULL) return;
    *w = 0;
    *h = 0;
    if (path == NULL) return;

    image_decode_guard guard;
    if (!guard.locked) return;
    vfs_node_t v = vfs_open(path);
    if (!v)
    {
        try_write_serial_fmt("GetPictureSize: cannot open '%s'\n", path);
        return;
    }
    if (v->size == 0 || v->size > 0x7fffffff)
    {
        vfs_close(v);
        return;
    }
    unsigned char *bf = (unsigned char *)malloc(v->size);
    if (!bf)
    {
        try_write_serial_fmt("GetPictureSize: failed to allocate %u bytes for '%s'\n", (unsigned)v->size, path);
        vfs_close(v);
        return;
    }
    if (vfs_read(v, (uint8_t *)bf, 0, v->size) == v->size)
    {
        // Query the header without allocating/decompressing the full image.
        // Applications can reject unreasonable dimensions before decoding.
        int width = 0, height = 0, components = 0;
        if (stbi_info_from_memory(bf, (int)v->size, &width, &height, &components) && width > 0 && height > 0)
        {
            *w = width;
            *h = height;
        }
    }
    else { try_write_serial_fmt("GetPictureSize: read failed for '%s' (%u bytes)\n", path, (unsigned)v->size); }
    free(bf);
    vfs_close(v);
}
