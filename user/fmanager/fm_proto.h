#pragma once

// 文件管理器窗口尺寸
#define FMR_X 800
#define FMR_Y 450
#define FM_LIST_TOP 148
#define FM_LIST_HEADER_TOP 116
#define FM_LIST_ROW_HEIGHT 24
#define FM_LIST_MAX_VISIBLE 12
#define FM_LIST_BOTTOM (FM_LIST_TOP + FM_LIST_ROW_HEIGHT * FM_LIST_MAX_VISIBLE)
#define FM_SCROLLBAR_LEFT (FMR_X - 16)
#define FM_SCROLLBAR_RIGHT (FMR_X - 8)
#define FM_SCROLLBAR_TOP FM_LIST_TOP
#define FM_SCROLLBAR_BOTTOM (FM_LIST_BOTTOM - 4)

enum fm_special_key_code
{
    FM_KEY_UP = 151,
    FM_KEY_DOWN = 152,
    FM_KEY_LEFT = 153,
    FM_KEY_RIGHT = 154
};

struct FILE_TYPEINFO_INDEX
{
    char file_type[32];
    char icon_path[64];
    char file_type_name[64];
};

extern HDLE handle;
extern char current_path[1024];
extern FILE_TYPEINFO_INDEX file_ti_index[2048];

extern bool double_click;
extern int double_click_file_index;

extern int click_x;
extern int click_y;

extern char path_his[20][1024];
extern int path_p;
extern int path_r;

extern bool need_duopage;
extern int file_count_base;
extern int file_count;
extern DirNode file_dir_cache[256];
extern int visible_file_count;

extern int choosing_index;

extern bool need_paint;

extern volatile bool register_lock;
extern bool yicixing_lock;

void paint_fm_back();
void paint_dir(char *path);
void paint_dir_list();
void refresh_fm_list();
void reload_dir_cache(char *path);
void normalize_fm_view_state();
void get_fm_scrollbar_thumb(int *top, int *bottom);
void refresh_fm_part(int x1, int y1, int x2, int y2);
void refresh_choose_change(int old_visible_index, int new_visible_index);
bool get_file_type(char *name, char *type);
void register_click(int x, int y);
bool scroll_file_list(int wheel_delta);
void process_roller(int wheel_delta);
void process_special_key(int key);
void cat_path(char *folder_name);
void revert_path(char *path);
void record_current_path();
void process_crl(int CRLid);
void draw_typebox();
void process_key(char ch);
void backspace();
void delete_typebox();

void reg_lock();
void reg_unlock();
