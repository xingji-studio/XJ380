#include <x3api.h>
#include <libsys.h>
#include <krlibc.h>
#include "fm_proto.h"

#define FM_DOUBLE_CLICK_NS 1000000000ULL
#define FM_CLOCK_MONOTONIC 1

typedef struct {
    UINT64 tv_sec;
    UINT64 tv_nsec;
} fm_timespec;

static UINT64 get_click_time_ns()
{
    fm_timespec ts;
    memset(&ts, 0, sizeof(ts));
    enter_syscall(SYS_CLOCK_GETTIME, FM_CLOCK_MONOTONIC, (UINT64)&ts, 0, 0, 0, 0);
    return ts.tv_sec * 1000000000ULL + ts.tv_nsec;
}

bool first_click = false;
bool double_click = false;
int double_click_file_index = -1;
UINT64 clicktime_recorder = 0;
int last_click_file_index = -1;

int click_x = 0;
int click_y = 0;

int choosing_index = -1;
int choosing_history = -1;

volatile bool register_lock = false;
bool yicixing_lock = false;

bool need_paint = false;

static bool get_clicked_file_index(int x, int y, int *file_index, int *visible_index)
{
    if (x < 4 || x > FM_SCROLLBAR_LEFT - 6 || y < FM_LIST_TOP)
    {
        return false;
    }

    int current_visible_index = (y - FM_LIST_TOP) / FM_LIST_ROW_HEIGHT;
    int visible_count = visible_file_count;

    if (visible_count <= 0 || current_visible_index < 0 || current_visible_index >= visible_count)
    {
        return false;
    }

    *visible_index = current_visible_index;
    *file_index = file_count_base + current_visible_index;
    return true;
}

bool scroll_file_list(int wheel_delta)
{
    if (file_count <= visible_file_count || wheel_delta == 0)
    {
        return false;
    }

    int max_base = file_count - visible_file_count;
    int next_base = file_count_base;

    if (wheel_delta > 0)
    {
        next_base -= wheel_delta;
    }
    else
    {
        next_base += -wheel_delta;
    }

    if (next_base < 0) next_base = 0;
    if (next_base > max_base) next_base = max_base;
    if (next_base == file_count_base)
    {
        return false;
    }

    file_count_base = next_base;
    normalize_fm_view_state();
    refresh_fm_list();
    return true;
}

void process_roller(int wheel_delta)
{
    if (register_lock)
    {
        return;
    }
    scroll_file_list(wheel_delta);
}

static void move_selection_relative(int delta)
{
    if (register_lock || file_count <= 0 || visible_file_count <= 0 || delta == 0)
    {
        return;
    }

    int selected_file_index = (choosing_index >= 0) ? (file_count_base + choosing_index) :
        (delta > 0 ? -1 : file_count);
    if (selected_file_index < 0) selected_file_index = 0;
    if (selected_file_index >= file_count) selected_file_index = file_count - 1;

    int next_file_index = selected_file_index + delta;
    if (next_file_index < 0) next_file_index = 0;
    if (next_file_index >= file_count) next_file_index = file_count - 1;
    if (next_file_index == selected_file_index && choosing_index >= 0)
    {
        return;
    }

    int old_visible_index = choosing_index;

    if (next_file_index < file_count_base)
    {
        file_count_base = next_file_index;
        normalize_fm_view_state();
        choosing_index = 0;
        refresh_fm_list();
        return;
    }

    if (next_file_index >= file_count_base + visible_file_count)
    {
        file_count_base = next_file_index - visible_file_count + 1;
        normalize_fm_view_state();
        choosing_index = next_file_index - file_count_base;
        refresh_fm_list();
        return;
    }

    choosing_index = next_file_index - file_count_base;
    if (old_visible_index != choosing_index)
    {
        refresh_choose_change(old_visible_index, choosing_index);
    }
}

void process_special_key(int key)
{
    if (key == FM_KEY_UP)
    {
        move_selection_relative(-1);
    }
    else if (key == FM_KEY_DOWN)
    {
        move_selection_relative(1);
    }
}

void reg_lock()
{
    while (register_lock);
    register_lock = true;
    need_paint = false;
}

void reg_unlock()
{
    register_lock = false;
}

void register_click(int x, int y)
{
    if (register_lock) return;

    if (yicixing_lock)
    {
        yicixing_lock = false;
        return;
    }
    
    click_x = x;
    click_y = y;

    int  current_file_index = -1;
    int  current_visible_index = -1;
    bool click_on_file = get_clicked_file_index(x, y, &current_file_index, &current_visible_index);
    UINT64 current_time = get_click_time_ns();

    if (click_on_file && first_click &&
        current_time - clicktime_recorder < FM_DOUBLE_CLICK_NS &&
        current_file_index == last_click_file_index)
    {
        double_click = true;
        double_click_file_index = current_file_index;
        first_click = false;
    }
    else
    {
        double_click = false;
        double_click_file_index = -1;
        first_click = click_on_file;
        clicktime_recorder = click_on_file ? current_time : 0;
    }

    last_click_file_index = click_on_file ? current_file_index : -1;

    if (x >= 5 && x <= 23 && y >= 4 && y <= 22)
    {
        revert_path(current_path);
        need_paint = true;
    }
    else if (x >= 29 && x <= 47 && y >= 4 && y <= 22)
    {
        if (path_p != path_r)
        {
            if (path_p == 0) { path_p = 19; }
            else { path_p--; }
            strcpy(current_path, path_his[path_p]);

            need_paint = true;
        }
    }
    
    if (need_duopage)
    {
        if (x > FMR_X - 19)
        {
            if (y > 148 && y < 166 && file_count_base > 0)
            {
                scroll_file_list(1);
            }
            else if (y > 170 && y < 188 && file_count_base + 13 <= file_count)
            {
                scroll_file_list(-1);
            }
        }
    }

    if (click_on_file)
    {
        if (double_click)
        {
            choosing_history = choosing_index;
            choosing_index = current_visible_index;
            return;
        }

        choosing_history = choosing_index;
        choosing_index = current_visible_index;
        if (choosing_history != choosing_index)
        {
            refresh_choose_change(choosing_history, choosing_index);
        }
    }
}
