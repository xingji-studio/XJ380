#include <proto.hpp>
#define STB_IMAGE_IMPLEMENTATION
#define STBI_NO_THREAD_LOCALS
#include "./stbi.h"
#define STB_IMAGE_RESIZE_IMPLEMENTATION
#include "./stbir.h"

#include <fs/vfs/vfs.h>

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
spin_t PPlk = SPIN_INIT;

enum
{
    PICTURE_CACHE_CAPACITY = 24,
};

typedef struct
{
    bool          valid;
    int           width;
    int           height;
    char          path[256];
    SHEET_BUFFER *pixels;
} PictureCacheEntry;

static PictureCacheEntry g_picture_cache[PICTURE_CACHE_CAPACITY];

static SHEET_BUFFER *load_resized_picture_from_file(const char *path, int ow, int oh)
{
    int        w, h, bpp;
    vfs_node_t v = vfs_open((char *)path);
    if (!v)
    {
        write_serial_fmt("PrintPic: cannot open '%s'\n", path);
        return NULL;
    }

    unsigned char *bf = (unsigned char *)malloc(v->size);
    if (!bf)
    {
        write_serial_fmt("PrintPic: failed to allocate %u bytes for '%s'\n", (unsigned)v->size, path);
        vfs_close(v);
        return NULL;
    }

    vfs_read(v, (uint8_t *)bf, 0, v->size);
    stbi_uc *decoded = stbi_load_from_memory(bf, v->size, &w, &h, &bpp, 4);
    free(bf);
    vfs_close(v);

    if (!decoded)
    {
        write_serial_fmt("PrintPicture: decode failed for '%s'\n", path);
        write_serial_fmt("STBI Failure Reason: %s\n", stbi_failure_reason());
        return NULL;
    }

    SHEET_BUFFER *resized = (SHEET_BUFFER *)malloc((size_t)ow * oh * sizeof(SHEET_BUFFER));
    if (!resized)
    {
        stbi_image_free(decoded);
        return NULL;
    }

    stbir_resize_uint8(decoded, w, h, 0, (uint8_t *)resized, ow, oh, 0, 4);
    stbi_image_free(decoded);
    return resized;
}

static SHEET_BUFFER *get_resized_picture_cached_locked(const char *path, int ow, int oh, bool *need_free)
{
    for (int i = 0; i < PICTURE_CACHE_CAPACITY; ++i)
    {
        PictureCacheEntry *entry = &g_picture_cache[i];
        if (!entry->valid) continue;
        if (entry->width == ow && entry->height == oh && strcmp(entry->path, path) == 0)
        {
            *need_free = false;
            return entry->pixels;
        }
    }

    SHEET_BUFFER *pixels = load_resized_picture_from_file(path, ow, oh);
    if (!pixels) return NULL;

    for (int i = 0; i < PICTURE_CACHE_CAPACITY; ++i)
    {
        PictureCacheEntry *entry = &g_picture_cache[i];
        if (entry->valid) continue;

        entry->valid  = true;
        entry->width  = ow;
        entry->height = oh;
        entry->pixels = pixels;
        strncpy(entry->path, path, sizeof(entry->path) - 1);
        entry->path[sizeof(entry->path) - 1] = '\0';
        *need_free = false;
        return entry->pixels;
    }

    *need_free = true;
    return pixels;
}

static inline void blend_pixel_over_opaque(SHEET_BUFFER *dst, const SHEET_BUFFER *src)
{
    uint32_t alpha     = src->a;
    uint32_t inv_alpha = 255 - alpha;
    dst->r = (uint8_t)((src->r * alpha + dst->r * inv_alpha + 127) / 255);
    dst->g = (uint8_t)((src->g * alpha + dst->g * inv_alpha + 127) / 255);
    dst->b = (uint8_t)((src->b * alpha + dst->b * inv_alpha + 127) / 255);
    dst->a = 0xff;
}

void PrintPicture_blend(SHEET_INFO *sht, SHEET *csheet, int x, int y, int ow, int oh, char *path)
{
    spin_lock(&PPlk);
    bool          need_free = false;
    SHEET_BUFFER *buff      = get_resized_picture_cached_locked(path, ow, oh, &need_free);
    if (!buff)
    {
        spin_unlock(&PPlk);
        return;
    }

    SHEET *front_p = csheet;
    SHEET_BUFFER *SheetBuffer = (SHEET_BUFFER *)(front_p->buffer);
    for (int i = 0; i < oh; i++)
    {
        for (int j = 0; j < ow; j++)
        {
            int dst_y = i + y;
            int dst_x = j + x;
            if (dst_x < 0 || dst_y < 0 || dst_x >= (int)front_p->width || dst_y >= (int)front_p->height) continue;
            SHEET_BUFFER *dst = &SheetBuffer[dst_y * front_p->width + dst_x];
            SHEET_BUFFER *src = &buff[i * ow + j];
            if (src->a == 0) continue;
            if (src->a == 255)
            {
                *dst = *src;
                continue;
            }
            if (dst->a == 255)
            {
                blend_pixel_over_opaque(dst, src);
                continue;
            }
            *dst = LCD_AlphaBlend(*src, *dst, src->a);
        }
    }
    if (need_free) free(buff);
    spin_unlock(&PPlk);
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
    spin_lock(&PPlk);
    bool          need_free = false;
    SHEET_BUFFER *buff      = get_resized_picture_cached_locked(path, ow, oh, &need_free);
    if (!buff)
    {
        spin_unlock(&PPlk);
        return;
    }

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
    if (need_free) free(buff);
    spin_unlock(&PPlk);
}

void LoadPicture(SHEET_BUFFER *buffer, int ow, int oh, char *path)
{
    int        w, h, bpp;
    vfs_node_t v = vfs_open(path);
    if (!v)
    {
        write_serial_fmt("LoadPicture: cannot open '%s'\n", path);
        return;
    }
    unsigned char *bf = (unsigned char *)malloc(v->size);
    if (!bf)
    {
        write_serial_fmt("LoadPicture: failed to allocate %u bytes for '%s'\n", (unsigned)v->size, path);
        vfs_close(v);
        return;
    }
    vfs_read(v, (uint8_t *)bf, 0, v->size);
    stbi_uc *b = stbi_load_from_memory(bf, v->size, &w, &h, &bpp, 4);
    free(bf);
    if (!b)
    {
        write_serial_fmt("LoadPicture: decode failed for '%s' (%u bytes)\n", path, (unsigned)v->size);
        vfs_close(v);
        return;
    }
    stbir_resize_uint8(b, w, h, 0, (uint8_t *)(buffer), ow, oh, 0, 4);
    stbi_image_free(b);
    vfs_close(v);
}

void LoadPictureOgM(SHEET_BUFFER **buffer, char *path)
{
    int        w, h, bpp;
    vfs_node_t v = vfs_open(path);
    if (!v)
    {
        write_serial_fmt("LoadPictureOgM: cannot open '%s'\n", path);
        return;
    }
    unsigned char *bf = (unsigned char *)malloc(v->size);
    if (!bf)
    {
        write_serial_fmt("LoadPictureOgM: failed to allocate %u bytes for '%s'\n", (unsigned)v->size, path);
        vfs_close(v);
        return;
    }
    vfs_read(v, (uint8_t *)bf, 0, v->size);
    stbi_uc *b = stbi_load_from_memory(bf, v->size, &w, &h, &bpp, 4);
    if (!b)
    {
        write_serial_fmt("LoadPictureOgM: decode failed for '%s' (%u bytes)\n", path, (unsigned)v->size);
        free(bf);
        vfs_close(v);
        return;
    }
    *buffer = (SHEET_BUFFER *)malloc((size_t)w * h * 4);
    if (!*buffer)
    {
        write_serial_fmt("LoadPictureOgM: output buffer alloc failed (%u bytes) for '%s'\n",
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
    spin_lock(&PPlk);
    int        bpp;
    vfs_node_t v = vfs_open(path);
    if (!v)
    {
        write_serial_fmt("GetPictureSize: cannot open '%s'\n", path);
        spin_unlock(&PPlk);
        return;
    }
    unsigned char *bf = (unsigned char *)malloc(v->size);
    if (!bf)
    {
        write_serial_fmt("GetPictureSize: failed to allocate %u bytes for '%s'\n", (unsigned)v->size, path);
        vfs_close(v);
        spin_unlock(&PPlk);
        return;
    }
    vfs_read(v, (uint8_t *)bf, 0, v->size);
    stbi_uc *b = stbi_load_from_memory(bf, v->size, w, h, &bpp, 0);
    /* source memory no longer needed after load */
    free(bf);
    stbi_image_free(b);
    vfs_close(v);
    spin_unlock(&PPlk);
}
