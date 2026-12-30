#pragma once

#include "../xapi/include/x3api.h"
#include <xj380_i18n.h>

extern HDLE handle;
extern int  cur_x;
extern int  cur_y;
extern int *ab_x;
extern int *ab_y;

extern char char_buffer[64];
extern int  p_chbuffer;

extern char input_buf[1024];
extern int  p_inbuf;

extern char current_path[512];

extern bool front_line_is_arrow;
extern bool command_ck_lock;
extern bool putchar_lock;
extern bool paint_cursor_lock;
extern bool shell_prompt_pending;
extern int shell_running_external_pid;
extern int shell_language;

// MSG_SPCHAR carries these values for non-printable keyboard keys.  Keep the
// values in sync with include/ps2/keyboard.h.  Printable text, Enter and
// Backspace are delivered as MSG_CHAR/MSG_SPCHAR with their ASCII value.
enum ShellSpecialKeyCode
{
    SHELL_KEY_ESC = 128,
    SHELL_KEY_BACKSPACE,
    SHELL_KEY_TAB,
    SHELL_KEY_ENTER,
    SHELL_KEY_CAPS,
    SHELL_KEY_SHIFT,
    SHELL_KEY_CTRL,
    SHELL_KEY_ALT,
    SHELL_KEY_SPACE,
    SHELL_KEY_F1,
    SHELL_KEY_F2,
    SHELL_KEY_F3,
    SHELL_KEY_F4,
    SHELL_KEY_F5,
    SHELL_KEY_F6,
    SHELL_KEY_F7,
    SHELL_KEY_F8,
    SHELL_KEY_F9,
    SHELL_KEY_F10,
    SHELL_KEY_F11,
    SHELL_KEY_F12,
    SHELL_KEY_NUM_LOCK,
    SHELL_KEY_SCROLL_LOCK,
    SHELL_KEY_HOME,
    SHELL_KEY_UP,
    SHELL_KEY_PAGE_UP,
    SHELL_KEY_LEFT,
    SHELL_KEY_RIGHT,
    SHELL_KEY_END,
    SHELL_KEY_DOWN,
    SHELL_KEY_PAGE_DOWN,
    SHELL_KEY_INSERT,
    SHELL_KEY_DELETE,
};

#define TML_X 720
#define TML_Y 405

extern int terminal_width;
extern int terminal_height;
bool terminal_resize(int width, int height);
void terminal_clear_screen();
void terminal_newline();
void terminal_erase_input_char();
void terminal_redraw_cursor_cell();
void terminal_draw_prompt(const char *path, const char *user);
void terminal_begin_input_line();
void terminal_end_input_line();
void terminal_redraw_input_line(const char *text, size_t length, size_t cursor);
void shell_process_messages();

#define BACKGROUND_COLOR    0xffffffff
#define TERMINAL_TEXT_COLOR 0x000000ff

void check_command();
void print_dir();

void print_to_console(char *str);
void print_to_console_zh(char *str);
char *shell_tr(const char *key, const char *zh_cn, const char *en_us);
void shell_init_language();
void putchar_at_cur(char *ch);
void paint_arrow_sign(int sx, int sy);
void hide_terminal_cursor(bool refresh);
void show_terminal_cursor(bool refresh);
void set_terminal_cursor_enabled(bool enabled, bool refresh);
void reset_terminal_cursor_blink();
void update_terminal_cursor_blink(uint64_t elapsed_ms);
void flush_buffer();
void newline();

void shell_line_begin();
void shell_prepare_line_submit();
void shell_move_input_cursor(int direction);
void shell_set_input_cursor_home();
void shell_set_input_cursor_end();
void shell_delete_input_char();
bool shell_history_move(int direction);
void shell_history_commit();

void backspace();

void revert_path(char *path);
int  check_dir_com(char *str);

void create_directory(char *path);
void change_directory(char *path);
void normalize_path(char *path);
bool create_directory_recursive(char *path); // 递归创建函数
void print_file_content(char *filename);
void remove_file_or_directory(char *path);
void create_file(char *filename);
void copy_file(char *src, char *dst);
void move_file(char *src, char *dst);
void print_working_directory();
void clear_screen();

// int snprintf(char *str, size_t size, const char *format, ...);

void  text_editor(char *filename);
void  editor_save_file(char *filename, char *content);
char *editor_read_file(char *filename);
void  editor_display_help();

void tam_main_loop();
void ptt_console_sp(char *str);
void terminal_child_putchar(uint64_t packed);
bool terminal_child_special_key(uint64_t key);
void terminal_child_backspace();
void terminal_child_submit_line();
void terminal_child_flush_input_if_requested();

void mark_terminal();
void write_xttp_buffer(char *str);
void read_xttp_buffer(char *str);
bool check_read_xttp_buffer();
void terminal_app_mark_finish_output();

void revert_path(char *path);
