#include <xtext_layout.h>
#include <ime_utf8.h>
#include "st_proto.h"
#include "convert.h"
#include "gh_sign.h"

#define TERMINAL_CURSOR_WIDTH (xtext_mono_cell().width - 1)
#define TERMINAL_CURSOR_HEIGHT (xtext_mono_cell().height - 1)
#define TERMINAL_CURSOR_BLINK_MS 500

char arrow_head[19][12] = {
    "#########",
    ".########",
    "..#######",
    "...######",
    "....#####",
    ".....####",
    "......###",
    ".......##",
    "........#",
    ".........",
    "........#",
    ".......##",
    "......###",
    ".....####",
    "....#####",
    "...######",
    "..#######",
    ".########",
    "#########"
};

/*
 __  __   _ _____  ___   ___     ___  ____
 \ \/ /  | |___ / ( _ ) / _ \   / _ \/ ___|
  \  /_  | | |_ \ / _ \| | | | | | | \___ \
  /  \ |_| |___) | (_) | |_| | | |_| |___) |
 /_/\_\___/|____/ \___/ \___/   \___/|____/

 */
char info_logo[6][45] = {
    " __  __   _ _____  ___   ___     ___  ____  ",
    " \\ \\/ /  | |___ / ( _ ) / _ \\   / _ \\/ ___| ",
    "  \\  /_  | | |_ \\ / _ \\| | | | | | | \\___ \\ ",
    "  /  \\ |_| |___) | (_) | |_| | | |_| |___) |",
    " /_/\\_\\___/|____/ \\___/ \\___/   \\___/|____/ ",
    " ",
};

static bool terminal_cursor_visible = false;
static bool terminal_cursor_enabled = true;
static uint64_t terminal_cursor_elapsed_ms = 0;

void hide_terminal_cursor(bool refresh)
{
    if (!terminal_cursor_visible) return;

    terminal_redraw_cursor_cell();
    terminal_cursor_visible = false;

    if (refresh) { xapi_RefreshWindow(handle); }
}

void show_terminal_cursor(bool refresh)
{
    if (!terminal_cursor_enabled || paint_cursor_lock || terminal_cursor_visible) return;

    int right = cur_x + TERMINAL_CURSOR_WIDTH;
    int bottom = cur_y + TERMINAL_CURSOR_HEIGHT;
    if (right >= terminal_width) right = terminal_width - 1;
    if (bottom >= terminal_height) bottom = terminal_height - 1;
    if (cur_x < 0 || cur_y < 0 || cur_x > right || cur_y > bottom) return;
    xapi_DrawRect(handle, cur_x, cur_y, right, bottom, TERMINAL_TEXT_COLOR, true);
    terminal_cursor_visible = true;
    XImeContext ime = {};
    ime.size = sizeof(ime);
    ime.version = XIME_ABI_VERSION;
    ime.window = handle;
    ime.control = 1;
    ime.flags = XIME_CONTEXT_ENABLED;
    ime.caret_x = cur_x;
    ime.caret_y = cur_y + xtext_mono_cell().height;
    xapi_ImeSetContext(&ime);

    if (refresh) { xapi_RefreshWindow(handle); }
}

void set_terminal_cursor_enabled(bool enabled, bool refresh)
{
    terminal_cursor_enabled = enabled;
    if (!enabled) { hide_terminal_cursor(refresh); }
    else if (refresh)
    {
        reset_terminal_cursor_blink();
        show_terminal_cursor(true);
    }
}

void reset_terminal_cursor_blink()
{
    terminal_cursor_elapsed_ms = 0;
}

void update_terminal_cursor_blink(uint64_t elapsed_ms)
{
    if (!terminal_cursor_enabled || paint_cursor_lock) return;

    terminal_cursor_elapsed_ms += elapsed_ms;
    if (terminal_cursor_elapsed_ms < TERMINAL_CURSOR_BLINK_MS) return;

    terminal_cursor_elapsed_ms = 0;
    if (terminal_cursor_visible) { hide_terminal_cursor(true); }
    else
    {
        show_terminal_cursor(true);
    }
}

void paint_arrow_sign(int sx, int sy)
{
    (void)sx;
    (void)sy;
    hide_terminal_cursor(false);
    front_line_is_arrow = true;
    UserInfo current_user;
    xapi_GetCurrentUser(&current_user);

    unsigned type = current_user.user_type;
    if (type >= sizeof(user_type_convert_table) / sizeof(user_type_convert_table[0])) type = 4;
    terminal_draw_prompt(current_path, user_type_convert_table[type]);
    shell_line_begin();

    reset_terminal_cursor_blink();
    show_terminal_cursor(false);
    xapi_RefreshWindow(handle);
}

void clear_screen()
{
    hide_terminal_cursor(false);
    terminal_clear_screen();
    shell_line_begin();
    xapi_RefreshWindow(handle);
}

void print_to_console(char *str)
{
    hide_terminal_cursor(false);
    ptt_console_sp(str);
    newline();
    reset_terminal_cursor_blink();
    show_terminal_cursor(false);
    xapi_RefreshWindow(handle);
}

void print_to_console_zh(char *str)
{
    print_to_console(str);
}

#define SHELL_HISTORY_LIMIT 64

// History is process-local.  The draft preserves text typed before the first
// Up press so Down can return to it after browsing older commands.
static char   shell_history[SHELL_HISTORY_LIMIT][sizeof(input_buf)];
static int    shell_history_count;
static int    shell_history_index = -1;
static char   shell_history_draft[sizeof(input_buf)];
static size_t shell_input_cursor;
static bool   shell_input_line_started;

static void shell_ensure_input_line()
{
    if (p_inbuf < 0) p_inbuf = 0;
    if (p_inbuf >= (int)sizeof(input_buf)) p_inbuf = sizeof(input_buf) - 1;
    input_buf[p_inbuf] = 0;
    if (shell_input_line_started) return;
    terminal_begin_input_line();
    shell_input_line_started = true;
    shell_input_cursor = p_inbuf;
}

static void shell_redraw_input_line(bool refresh)
{
    shell_ensure_input_line();
    if (shell_input_cursor > (size_t)p_inbuf) shell_input_cursor = p_inbuf;
    hide_terminal_cursor(false);
    terminal_redraw_input_line(input_buf, (size_t)p_inbuf, shell_input_cursor);
    reset_terminal_cursor_blink();
    show_terminal_cursor(false);
    if (refresh) xapi_RefreshWindow(handle);
}

void shell_line_begin()
{
    shell_history_index = -1;
    shell_history_draft[0] = 0;
    shell_input_cursor = 0;
    shell_input_line_started = false;
    terminal_begin_input_line();
    shell_input_line_started = true;
    if (p_inbuf > 0) shell_input_cursor = p_inbuf;
}

void shell_prepare_line_submit()
{
    if (p_chbuffer) flush_buffer();
    if (!shell_input_line_started) return;
    shell_input_cursor = p_inbuf;
    shell_redraw_input_line(true);
    terminal_end_input_line();
    shell_input_line_started = false;
}

static void shell_replace_input(const char *text)
{
    if (!text) text = "";
    size_t length = strlen(text);
    if (length >= sizeof(input_buf)) length = sizeof(input_buf) - 1;
    memcpy(input_buf, text, length);
    input_buf[length] = 0;
    p_inbuf = (int)length;
    shell_input_cursor = length;
    shell_redraw_input_line(true);
}

void shell_move_input_cursor(int direction)
{
    if (p_chbuffer) flush_buffer();
    shell_ensure_input_line();
    if (direction < 0)
    {
        if (shell_input_cursor > 0)
            shell_input_cursor = ime_utf8_previous(input_buf, shell_input_cursor);
    }
    else if (direction > 0 && shell_input_cursor < (size_t)p_inbuf)
    {
        size_t length = ime_utf8_scalar_bytes(input_buf + shell_input_cursor,
                                              (size_t)p_inbuf - shell_input_cursor);
        shell_input_cursor += length ? length : 1;
        if (shell_input_cursor > (size_t)p_inbuf) shell_input_cursor = p_inbuf;
    }
    shell_redraw_input_line(true);
}

void shell_set_input_cursor_home()
{
    if (p_chbuffer) flush_buffer();
    shell_ensure_input_line();
    shell_input_cursor = 0;
    shell_redraw_input_line(true);
}

void shell_set_input_cursor_end()
{
    if (p_chbuffer) flush_buffer();
    shell_ensure_input_line();
    shell_input_cursor = p_inbuf;
    shell_redraw_input_line(true);
}

void shell_delete_input_char()
{
    if (p_chbuffer) flush_buffer();
    shell_ensure_input_line();
    if (shell_input_cursor >= (size_t)p_inbuf) return;
    size_t next = ime_utf8_scalar_bytes(input_buf + shell_input_cursor,
                                        (size_t)p_inbuf - shell_input_cursor);
    if (!next) next = 1;
    if (next > (size_t)p_inbuf - shell_input_cursor) next = (size_t)p_inbuf - shell_input_cursor;
    memmove(input_buf + shell_input_cursor, input_buf + shell_input_cursor + next,
            (size_t)p_inbuf - shell_input_cursor - next + 1);
    p_inbuf -= (int)next;
    shell_history_index = -1;
    shell_redraw_input_line(true);
}

bool shell_history_move(int direction)
{
    if (p_chbuffer) flush_buffer();
    if (direction == 0 || shell_history_count == 0) return false;
    shell_ensure_input_line();

    if (direction < 0)
    {
        if (shell_history_index < 0)
        {
            memcpy(shell_history_draft, input_buf, (size_t)p_inbuf + 1);
            shell_history_index = shell_history_count;
        }
        if (shell_history_index == 0) return false;
        --shell_history_index;
        shell_replace_input(shell_history[shell_history_index]);
        return true;
    }

    if (shell_history_index < 0) return false;
    if (shell_history_index + 1 < shell_history_count)
    {
        ++shell_history_index;
        shell_replace_input(shell_history[shell_history_index]);
    }
    else
    {
        shell_history_index = -1;
        shell_replace_input(shell_history_draft);
    }
    return true;
}

void shell_history_commit()
{
    if (p_chbuffer) flush_buffer();
    if (p_inbuf <= 0) return;
    input_buf[p_inbuf] = 0;
    if (shell_history_count > 0 && !strcmp(shell_history[shell_history_count - 1], input_buf)) return;
    if (shell_history_count == SHELL_HISTORY_LIMIT)
    {
        memmove(shell_history, shell_history + 1,
                (SHELL_HISTORY_LIMIT - 1) * sizeof(shell_history[0]));
        --shell_history_count;
    }
    memcpy(shell_history[shell_history_count++], input_buf, (size_t)p_inbuf + 1);
    shell_history_index = -1;
    shell_history_draft[0] = 0;
}

void putchar_at_cur(char *ch)
{
    size_t count = ime_utf8_scalar_bytes(ch, 4);
    if (!count) return;
    if (p_chbuffer + count >= sizeof(char_buffer)) flush_buffer();
    if (p_chbuffer + count < sizeof(char_buffer))
    {
        memcpy(char_buffer + p_chbuffer, ch, count);
        p_chbuffer += count; char_buffer[p_chbuffer] = 0;
    }
}

void newline()
{
    hide_terminal_cursor(false);
    terminal_newline();
    front_line_is_arrow = false;
}

void backspace()
{
    if (p_chbuffer) flush_buffer();
    shell_ensure_input_line();
    if (shell_input_cursor == 0) return;
    size_t previous = ime_utf8_previous(input_buf, shell_input_cursor);
    memmove(input_buf + previous, input_buf + shell_input_cursor,
            (size_t)p_inbuf - shell_input_cursor + 1);
    p_inbuf -= (int)(shell_input_cursor - previous);
    shell_input_cursor = previous;
    shell_history_index = -1;
    shell_redraw_input_line(true);
}

void flush_buffer()
{
    if (p_chbuffer > 0)
    {
        char_buffer[p_chbuffer] = '\0';
        char temp[256];
        strcpy(temp, char_buffer);
        p_chbuffer = 0;
        size_t count = strlen(temp);
        shell_ensure_input_line();
        if (shell_input_cursor > (size_t)p_inbuf) shell_input_cursor = p_inbuf;
        size_t available = sizeof(input_buf) - 1 - (size_t)p_inbuf;
        if (count > available) count = available;
        if (count == 0) return;
        memmove(input_buf + shell_input_cursor + count, input_buf + shell_input_cursor,
                (size_t)p_inbuf - shell_input_cursor + 1);
        memcpy(input_buf + shell_input_cursor, temp, count);
        p_inbuf += (int)count;
        shell_input_cursor += count;
        shell_history_index = -1;
        shell_redraw_input_line(true);
    }
}
