#include <x3api.h>
#include <krlibc.h>
#include "fm_proto.h"
#include <xguiapi.h>

char path[1024] = "/";

FILE_TYPEINFO_INDEX file_ti_index[2048];
DirNode file_dir_cache[256];

bool need_duopage = false;
int  file_count_base = 0;
int  file_count = 0;
int  visible_file_count = 0;

typedef struct
{
    const char *type_label;
    uint32_t icon_color;
    const char *icon_text;
} FileVisualInfo;

/*
static const char *xapi_demoSvgCheck =
    "<svg xmlns=\"http://www.w3.org/2000/svg\" viewBox=\"0 0 448 512\">"
    "<!--!Font Awesome Free v7.2.0 by @fontawesome - https://fontawesome.com License - "
    "https://fontawesome.com/license/free Copyright 2026 Fonticons, Inc.-->"
    "<path d=\"M434.8 70.1c14.3 10.4 17.5 30.4 7.1 44.7l-256 352c-5.5 7.6-14 12.3-23.4 13.1s-18.5-2.7-25.1-9.3l-128-128c-12.5-12.5-12.5-32.8 0-45.3s32.8-12.5 45.3 0l101.5 101.5 234-321.7c10.4-14.3 30.4-17.5 44.7-7.1z\"/>"
    "</svg>";*/

static bool visible_index_is_valid(int visible_index)
{
    return visible_index >= 0 && visible_index < visible_file_count;
}

void normalize_fm_view_state()
{
    if (file_count < 0)
    {
        file_count = 0;
    }

    need_duopage = file_count > FM_LIST_MAX_VISIBLE;
    if (!need_duopage)
    {
        file_count_base = 0;
    }

    int max_base = file_count - FM_LIST_MAX_VISIBLE;
    if (max_base < 0)
    {
        max_base = 0;
    }

    if (file_count_base < 0) file_count_base = 0;
    if (file_count_base > max_base) file_count_base = max_base;

    visible_file_count = file_count - file_count_base;
    if (visible_file_count > FM_LIST_MAX_VISIBLE) visible_file_count = FM_LIST_MAX_VISIBLE;
    if (visible_file_count < 0) visible_file_count = 0;

    if (choosing_index >= visible_file_count)
    {
        choosing_index = visible_file_count > 0 ? visible_file_count - 1 : -1;
    }
}

void get_fm_scrollbar_thumb(int *top, int *bottom)
{
    int track_top = FM_SCROLLBAR_TOP;
    int track_bottom = FM_SCROLLBAR_BOTTOM;
    int track_height = track_bottom - track_top + 1;
    int thumb_top = track_top;
    int thumb_bottom = track_bottom;

    if (file_count > visible_file_count && visible_file_count > 0)
    {
        int max_base = file_count - visible_file_count;
        int thumb_height = track_height * visible_file_count / file_count;
        if (thumb_height < 18) thumb_height = 18;
        if (thumb_height > track_height) thumb_height = track_height;

        int range = track_height - thumb_height;
        int offset = 0;
        if (max_base > 0 && range > 0)
        {
            offset = (range * file_count_base) / max_base;
        }

        thumb_top = track_top + offset;
        thumb_bottom = thumb_top + thumb_height - 1;
        if (thumb_bottom > track_bottom)
        {
            thumb_bottom = track_bottom;
            thumb_top = thumb_bottom - thumb_height + 1;
        }
    }

    if (top) *top = thumb_top;
    if (bottom) *bottom = thumb_bottom;
}

void refresh_fm_part(int x1, int y1, int x2, int y2)
{
    xapi_RefreshPartWindow(handle, x1 + 12, y1 + 27, x2 + 12, y2 + 27);
}

void paint_fm_back()
{
    xapi_DrawRect(handle, 0, 0 , FMR_X - 1, 25, 0xeaeaeaff, true);
    xapi_DrawRect(handle, 52, 4, FMR_X - 5, 22, 0xffffffff, true);
    xapi_DrawPNG(handle, 0, 26, FMR_X - 1, 94, "/system/resources/image/fm_bg.png");
    // xapi_DrawPNG(handle, 5, 4, 18, 18, "/system/icon/bleft.png");
    xapi_DrawFA(handle, 7, 6, 8, "chevron-left");
    xapi_DrawFA(handle, 31, 6, 8, "chevron-right");
    //xapi_DrawPNG(handle, 29, 4, 18, 18, "/system/icon/bright.png");
    xapi_DrawText(handle, 56, 2, current_path, 11, 0x000000ff);
    // xapi_DrawSvg(handle, FMR_X - 40, 30, 28, (char *)xapi_demoSvgCheck);
    if (need_duopage)
    {
        xapi_DrawPNG(handle, FMR_X - 19, 148, 18, 18, "/system/icon/bup.png");
        xapi_DrawPNG(handle, FMR_X - 19, 170, 18, 18, "/system/icon/bdown.png");
    }
}

static void paint_fm_scrollbar()
{
    xapi_DrawRect(handle, FM_SCROLLBAR_LEFT, FM_SCROLLBAR_TOP, FM_SCROLLBAR_RIGHT, FM_SCROLLBAR_BOTTOM, 0xf1f1f1ff, true);
    xapi_DrawLine(handle, FM_SCROLLBAR_LEFT - 4, 141, FM_SCROLLBAR_LEFT - 4, FMR_Y - 1, 0xe0e0e0ff);

    int thumb_top = 0;
    int thumb_bottom = 0;
    get_fm_scrollbar_thumb(&thumb_top, &thumb_bottom);
    xapi_DrawRect(handle, FM_SCROLLBAR_LEFT + 1, thumb_top, FM_SCROLLBAR_RIGHT - 1, thumb_bottom, 0xa7a7a7ff, true);
}

void reload_dir_cache(char *path)
{
    uint32_t count = 0;
    memset(file_dir_cache, 0, sizeof(DirNode) * 256);
    xapi_SearchFile(path, &count, file_dir_cache);
    file_count = (count == 404) ? 0 : (int)count;
    normalize_fm_view_state();
}

static FileVisualInfo get_file_visual_info(char *name, bool is_folder, char *dynamic_type_label)
{
    if (is_folder)
    {
        FileVisualInfo info = {"文件夹", 0xd8a800ff, "D"};
        return info;
    }

    char file_type[32];
    memset(file_type, 0, sizeof(file_type));
    if (get_file_type(name, file_type))
    {
        if (strcmp("elf", file_type) == 0 || strcmp("epf", file_type) == 0)
        {
            FileVisualInfo info = {"可执行文件", 0x2d89efff, "E"};
            return info;
        }
        else if (strcmp("txt", file_type) == 0 || strcmp("md", file_type) == 0)
        {
            FileVisualInfo info = {strcmp("md", file_type) == 0 ? "Markdown" : "文本文件", 0x4f7fcbff, "T"};
            return info;
        }
        else if (strcmp("png", file_type) == 0 || strcmp("jpg", file_type) == 0 ||
                 strcmp("bmp", file_type) == 0 || strcmp("svg", file_type) == 0)
        {
            const char *label = "图片文件";
            if (strcmp("png", file_type) == 0) label = "PNG 图片文件";
            else if (strcmp("jpg", file_type) == 0) label = "JPEG 图片文件";
            else if (strcmp("bmp", file_type) == 0) label = "位图文件";
            else if (strcmp("svg", file_type) == 0) label = "矢量图文件";
            FileVisualInfo info = {label, 0x28a16cff, "I"};
            return info;
        }
        else
        {
            for (int i = 0; file_ti_index[i].file_type[0] != '\0'; i++)
            {
                if (strcmp(file_type, file_ti_index[i].file_type) == 0)
                {
                    FileVisualInfo info = {file_ti_index[i].file_type_name, 0x666666ff, "F"};
                    return info;
                }
            }
            strcpy(dynamic_type_label, file_type);
            strcat(dynamic_type_label, " 文件");
            FileVisualInfo info = {dynamic_type_label, 0x666666ff, "F"};
            return info;
        }
    }

    FileVisualInfo info = {"未知类型文件", 0x666666ff, "F"};
    return info;
}

void paint_item(int index, char *name, bool is_folder, int size, bool is_choosing)
{
    int row_top = FM_LIST_TOP + FM_LIST_ROW_HEIGHT * index - 4;
    int row_bottom = FM_LIST_TOP + FM_LIST_ROW_HEIGHT * index + FM_LIST_ROW_HEIGHT - 4;
    char dynamic_type_label[64];
    memset(dynamic_type_label, 0, sizeof(dynamic_type_label));
    FileVisualInfo info = get_file_visual_info(name, is_folder, dynamic_type_label);

    xapi_DrawRect(handle, 4, row_top, FM_SCROLLBAR_LEFT - 6, row_bottom, 0xffffffff, true);
    if (is_choosing) xapi_DrawRect(handle, 4, row_top, FM_SCROLLBAR_LEFT - 6, row_bottom, 0xe5f3ffff, true);

    xapi_DrawRect(handle, 8, row_top + 3, 20, row_top + 15, info.icon_color, true);
    xapi_DrawText(handle, 11, row_top + 1, (char *)info.icon_text, 9, 0xffffffff);
    xapi_DrawText(handle, 28, FM_LIST_TOP + FM_LIST_ROW_HEIGHT * index - 3, name, 10, 0x000000ff);
    xapi_DrawText(handle, 240, FM_LIST_TOP + FM_LIST_ROW_HEIGHT * index - 3, (char *)info.type_label, 10, 0x6d6d6dff);

    if (!is_folder)
    {
        char file_size_str[32];
        memset(file_size_str, 0, sizeof(char) * 32);
        strcpy(file_size_str, xcr_int2char((size + 1023) / 1024));
        strcat(file_size_str, " KB");
        xapi_DrawText(handle, 400, FM_LIST_TOP + FM_LIST_ROW_HEIGHT * index - 3, file_size_str, 10, 0x6d6d6dff);
    }
}

static void refresh_visible_item(int visible_index)
{
    if (!visible_index_is_valid(visible_index))
    {
        return;
    }

    int file_index = file_count_base + visible_index;
    paint_item(visible_index,
        file_dir_cache[file_index].filename,
        file_dir_cache[file_index].filetype,
        file_dir_cache[file_index].length,
        (choosing_index == visible_index));
    refresh_fm_part(4, FM_LIST_TOP + FM_LIST_ROW_HEIGHT * visible_index - 4, FM_SCROLLBAR_LEFT - 5,
                    FM_LIST_TOP + FM_LIST_ROW_HEIGHT * visible_index + 20);
}

void refresh_choose_change(int old_visible_index, int new_visible_index)
{
    if (register_lock)
    {
        return;
    }

    reg_lock();
    refresh_visible_item(old_visible_index);
    if (new_visible_index != old_visible_index)
    {
        refresh_visible_item(new_visible_index);
    }
    reg_unlock();
}

void paint_dir_list()
{
    xapi_DrawRect(handle, 0, 142, FMR_X - 1, FMR_Y - 1, 0xffffffff, true);
    xapi_DrawLine(handle, 0, 141, FMR_X - 1, 141, 0xc4c4c4ff);
    xapi_DrawText(handle, 16, 120, "文件名称", 10, 0x000000ff);
    xapi_DrawText(handle, 240, 120, "类型", 10, 0x000000ff);
    xapi_DrawText(handle, 400, 120, "大小", 10, 0x000000ff);
    paint_fm_scrollbar();

    if (file_count <= 0)
    {
        xapi_DrawText(handle, FMR_X / 2 - 32, 154, "空文件夹", 10, 0x6d6d6dff);
        return;
    }

    for (int i = 0; i < visible_file_count; i++)
    {
        int file_index = file_count_base + i;
        paint_item(i,
            file_dir_cache[file_index].filename,
            file_dir_cache[file_index].filetype,
            file_dir_cache[file_index].length,
            (choosing_index == i));
    }
}

void refresh_fm_list()
{
    reg_lock();
    normalize_fm_view_state();
    paint_dir_list();
    refresh_fm_part(0, 116, FMR_X - 1, FMR_Y - 1);
    reg_unlock();
}

void paint_dir(char *path)
{
    if (register_lock) return;
    reg_lock();

    reload_dir_cache(path);

    paint_fm_back();
    paint_dir_list();
    refresh_fm_part(0, 0, FMR_X - 1, FMR_Y - 1);

    reg_unlock();
}
