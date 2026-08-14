#include <krlibc.h>
#include <x3api.h>
#include <xj380_i18n.h>

#define MINESWEEPER_WIDTH     640
#define MINESWEEPER_HEIGHT    460
#define MINESWEEPER_MAX_ROWS  16
#define MINESWEEPER_MAX_COLS  30
#define MINESWEEPER_MAX_CELLS (MINESWEEPER_MAX_ROWS * MINESWEEPER_MAX_COLS)

#define COLOR_BACKGROUND 0xf1f5f9ff
#define COLOR_HEADER     0x1e3a8aff
#define COLOR_PANEL      0xffffffff
#define COLOR_BORDER     0xcbd5e1ff
#define COLOR_TEXT       0x172033ff
#define COLOR_MUTED      0x64748bff
#define COLOR_ACCENT     0x2563ebff
#define COLOR_REVEALED   0xe2e8f0ff
#define COLOR_COVERED    0xcbd5e1ff
#define COLOR_FLAG       0xdc2626ff
#define COLOR_MINE       0x991b1bff
#define COLOR_SUCCESS    0x15803dff
#define COLOR_DANGER     0xb91c1cff

enum MinesweeperDifficulty
{
    MINESWEEPER_EASY,
    MINESWEEPER_MEDIUM,
    MINESWEEPER_HARD,
};

enum MinesweeperState
{
    MINESWEEPER_READY,
    MINESWEEPER_PLAYING,
    MINESWEEPER_WON,
    MINESWEEPER_LOST,
};

struct MinesweeperCell
{
    bool  mine;
    bool  revealed;
    bool  flagged;
    UINT8 adjacent;
};

static HDLE             g_window = 0;
static MinesweeperCell  g_board[MINESWEEPER_MAX_ROWS][MINESWEEPER_MAX_COLS];
static int              g_candidates[MINESWEEPER_MAX_CELLS];
static int              g_rows            = 9;
static int              g_cols            = 9;
static int              g_mine_count      = 10;
static int              g_revealed_safe   = 0;
static int              g_flags           = 0;
static int              g_language        = XJ380_LANGUAGE_ZH_CN;
static int              g_width           = MINESWEEPER_WIDTH;
static int              g_height          = MINESWEEPER_HEIGHT;
static int              g_display_seconds = 0;
static UINT64           g_started_at      = 0;
static UINT64           g_seed            = 0x6d2b79f5;
static MinesweeperState g_state           = MINESWEEPER_READY;
static bool             g_need_redraw     = true;

static char *minesweeper_tr(const char *zh_cn, const char *en_us)
{
    return xj380_tr_lang(g_language, zh_cn, en_us);
}

static bool in_rect(int x, int y, int x1, int y1, int x2, int y2)
{
    return x >= x1 && x <= x2 && y >= y1 && y <= y2;
}

static UINT64 next_random()
{
    g_seed = g_seed * 6364136223846793005ULL + 1442695040888963407ULL;
    return g_seed;
}

static void difficulty_settings(MinesweeperDifficulty difficulty, int *rows, int *cols, int *mines)
{
    if (difficulty == MINESWEEPER_MEDIUM)
    {
        *rows  = 16;
        *cols  = 16;
        *mines = 40;
    }
    else if (difficulty == MINESWEEPER_HARD)
    {
        *rows  = 16;
        *cols  = 30;
        *mines = 99;
    }
    else
    {
        *rows  = 9;
        *cols  = 9;
        *mines = 10;
    }
}

static void reset_game(MinesweeperDifficulty difficulty)
{
    difficulty_settings(difficulty, &g_rows, &g_cols, &g_mine_count);
    memset(g_board, 0, sizeof(g_board));
    g_revealed_safe    = 0;
    g_flags            = 0;
    g_display_seconds  = 0;
    g_started_at       = 0;
    g_seed            ^= xapi_GetTimeNano() + (UINT64)g_rows * 97 + (UINT64)g_cols * 193;
    g_state            = MINESWEEPER_READY;
    g_need_redraw      = true;
}

static bool is_first_click_protected(int row, int col, int first_row, int first_col)
{
    int row_delta = row > first_row ? row - first_row : first_row - row;
    int col_delta = col > first_col ? col - first_col : first_col - col;
    return row_delta <= 1 && col_delta <= 1;
}

static void place_mines(int first_row, int first_col)
{
    int candidate_count = 0;

    for (int row = 0; row < g_rows; ++row)
    {
        for (int col = 0; col < g_cols; ++col)
        {
            if (!is_first_click_protected(row, col, first_row, first_col))
            {
                g_candidates[candidate_count++] = row * g_cols + col;
            }
        }
    }

    for (int index = candidate_count - 1; index > 0; --index)
    {
        int swap_index           = (int)(next_random() % (UINT64)(index + 1));
        int value                = g_candidates[index];
        g_candidates[index]      = g_candidates[swap_index];
        g_candidates[swap_index] = value;
    }

    for (int index = 0; index < g_mine_count; ++index)
    {
        int cell                                   = g_candidates[index];
        g_board[cell / g_cols][cell % g_cols].mine = true;
    }

    for (int row = 0; row < g_rows; ++row)
    {
        for (int col = 0; col < g_cols; ++col)
        {
            int nearby_mines = 0;
            for (int row_offset = -1; row_offset <= 1; ++row_offset)
            {
                for (int col_offset = -1; col_offset <= 1; ++col_offset)
                {
                    int nearby_row = row + row_offset;
                    int nearby_col = col + col_offset;
                    if (nearby_row >= 0 && nearby_row < g_rows && nearby_col >= 0 && nearby_col < g_cols &&
                        g_board[nearby_row][nearby_col].mine)
                    {
                        nearby_mines++;
                    }
                }
            }
            g_board[row][col].adjacent = (UINT8)nearby_mines;
        }
    }

    g_started_at = xapi_GetTimeNano();
    g_state      = MINESWEEPER_PLAYING;
}

static int elapsed_seconds()
{
    if (g_state != MINESWEEPER_PLAYING || g_started_at == 0) return g_display_seconds;

    UINT64 now = xapi_GetTimeNano();
    if (now <= g_started_at) return 0;
    return (int)((now - g_started_at) / 1000000000ULL);
}

static void finish_game(MinesweeperState state)
{
    g_display_seconds = elapsed_seconds();
    g_state           = state;
}

static void reveal_safe_cell(int row, int col)
{
    MinesweeperCell *cell = &g_board[row][col];
    if (cell->revealed || cell->flagged || cell->mine) return;

    cell->revealed = true;
    g_revealed_safe++;
}

static void reveal_area(int start_row, int start_col)
{
    int queue[MINESWEEPER_MAX_CELLS];
    int head = 0;
    int tail = 0;

    reveal_safe_cell(start_row, start_col);
    if (g_board[start_row][start_col].adjacent == 0) queue[tail++] = start_row * g_cols + start_col;

    while (head < tail)
    {
        int current = queue[head++];
        int row     = current / g_cols;
        int col     = current % g_cols;

        for (int row_offset = -1; row_offset <= 1; ++row_offset)
        {
            for (int col_offset = -1; col_offset <= 1; ++col_offset)
            {
                int nearby_row = row + row_offset;
                int nearby_col = col + col_offset;
                if (nearby_row < 0 || nearby_row >= g_rows || nearby_col < 0 || nearby_col >= g_cols) continue;

                MinesweeperCell *nearby = &g_board[nearby_row][nearby_col];
                if (nearby->mine || nearby->revealed || nearby->flagged) continue;

                reveal_safe_cell(nearby_row, nearby_col);
                if (nearby->adjacent == 0 && tail < MINESWEEPER_MAX_CELLS)
                {
                    queue[tail++] = nearby_row * g_cols + nearby_col;
                }
            }
        }
    }
}

static void reveal_cell(int row, int col)
{
    if (g_state == MINESWEEPER_WON || g_state == MINESWEEPER_LOST) return;
    if (g_board[row][col].flagged || g_board[row][col].revealed) return;

    if (g_state == MINESWEEPER_READY) place_mines(row, col);

    if (g_board[row][col].mine)
    {
        g_board[row][col].revealed = true;
        finish_game(MINESWEEPER_LOST);
    }
    else
    {
        reveal_area(row, col);
        if (g_revealed_safe == g_rows * g_cols - g_mine_count) finish_game(MINESWEEPER_WON);
    }

    g_need_redraw = true;
}

static void toggle_flag(int row, int col)
{
    if (g_state == MINESWEEPER_WON || g_state == MINESWEEPER_LOST) return;

    MinesweeperCell *cell = &g_board[row][col];
    if (cell->revealed) return;

    cell->flagged  = !cell->flagged;
    g_flags       += cell->flagged ? 1 : -1;
    g_need_redraw  = true;
}

static int board_cell_size()
{
    int available_width  = g_width - 48;
    int available_height = g_height - 152;
    int size_from_width  = available_width / g_cols;
    int size_from_height = available_height / g_rows;
    int cell_size        = size_from_width < size_from_height ? size_from_width : size_from_height;

    if (cell_size > 34) cell_size = 34;
    return cell_size;
}

static void board_bounds(int *x, int *y, int *cell_size)
{
    int size   = board_cell_size();
    *cell_size = size;
    *x         = (g_width - g_cols * size) / 2;
    *y         = 122;
}

static UINT32 number_color(UINT8 adjacent)
{
    switch (adjacent)
    {
    case 1: return 0x2563ebff;
    case 2: return 0x15803dff;
    case 3: return 0xdc2626ff;
    case 4: return 0x6d28d9ff;
    case 5: return 0x9a3412ff;
    case 6: return 0x0f766eff;
    default: return COLOR_TEXT;
    }
}

static char *game_status()
{
    switch (g_state)
    {
    case MINESWEEPER_PLAYING: return minesweeper_tr("进行中", "Playing");
    case MINESWEEPER_WON: return minesweeper_tr("已清除", "Cleared");
    case MINESWEEPER_LOST: return minesweeper_tr("踩到地雷", "Boom");
    default: return minesweeper_tr("准备就绪", "Ready");
    }
}

static UINT32 status_color()
{
    if (g_state == MINESWEEPER_WON) return COLOR_SUCCESS;
    if (g_state == MINESWEEPER_LOST) return COLOR_DANGER;
    return COLOR_MUTED;
}

static void draw_button(int x, int y, int width, const char *label, bool active)
{
    UINT32 fill = active ? COLOR_ACCENT : 0xe2e8f0ff;
    UINT32 text = active ? 0xffffffff : COLOR_TEXT;
    xapi_DrawRect(g_window, x, y, x + width - 1, y + 28, fill, true);
    xapi_DrawRect(g_window, x, y, x + width - 1, y + 28, active ? COLOR_ACCENT : COLOR_BORDER, false);
    xapi_DrawText(g_window, x + 10, y + 7, (char *)label, 11, text);
}

static void control_button_rect(int index, int *x, int *y, int *width)
{
    int available_width = g_width - 56;
    int button_width    = available_width / 4;
    if (button_width < 1) button_width = 1;

    *x     = 16 + index * (button_width + 8);
    *y     = 54;
    *width = button_width;
}

static void draw_cell(int row, int col, int x, int y, int size)
{
    MinesweeperCell *cell = &g_board[row][col];
    int              x2   = x + size - 1;
    int              y2   = y + size - 1;

    if (cell->revealed || (g_state == MINESWEEPER_LOST && cell->mine))
    {
        UINT32 fill = cell->mine ? COLOR_MINE : COLOR_REVEALED;
        xapi_DrawRect(g_window, x, y, x2, y2, fill, true);
        xapi_DrawRect(g_window, x, y, x2, y2, COLOR_BORDER, false);

        if (cell->mine) { xapi_DrawSWText(g_window, x + size / 2 - 4, y + size / 2 - 7, (char *)"*", 0xffffffff); }
        else if (cell->adjacent > 0)
        {
            char text[2] = {(char)('0' + cell->adjacent), '\0'};
            xapi_DrawSWText(g_window, x + size / 2 - 4, y + size / 2 - 7, text, number_color(cell->adjacent));
        }
    }
    else
    {
        xapi_DrawRect(g_window, x, y, x2, y2, COLOR_COVERED, true);
        xapi_DrawRect(g_window, x, y, x2, y2, 0x94a3b8ff, false);
        if (cell->flagged) { xapi_DrawSWText(g_window, x + size / 2 - 4, y + size / 2 - 7, (char *)"F", COLOR_FLAG); }
    }
}

static void render()
{
    g_language           = xj380_read_language();
    UINT64 window_width  = 0;
    UINT64 window_height = 0;
    xapi_GetWindowSize(g_window, &window_width, &window_height);
    if (window_width == 0 || window_height == 0) return;
    g_width  = (int)window_width;
    g_height = (int)window_height;

    xapi_SetWindowTitle(g_window, minesweeper_tr("扫雷", "Minesweeper"));
    xapi_DrawRect(g_window, 0, 0, g_width - 1, g_height - 1, COLOR_BACKGROUND, true);
    xapi_DrawRect(g_window, 0, 0, g_width - 1, 42, COLOR_HEADER, true);
    xapi_DrawText(g_window, 20, 12, minesweeper_tr("扫雷", "Minesweeper"), 16, 0xffffffff);
    xapi_DrawText(g_window, 160, 15, game_status(), 11, 0xdbeafeff);

    int button_x;
    int button_y;
    int button_width;
    control_button_rect(0, &button_x, &button_y, &button_width);
    draw_button(button_x, button_y, button_width, minesweeper_tr("新游戏", "New Game"), false);
    control_button_rect(1, &button_x, &button_y, &button_width);
    draw_button(button_x, button_y, button_width, minesweeper_tr("简单", "Easy"), g_rows == 9);
    control_button_rect(2, &button_x, &button_y, &button_width);
    draw_button(button_x, button_y, button_width, minesweeper_tr("中等", "Medium"), g_rows == 16 && g_cols == 16);
    control_button_rect(3, &button_x, &button_y, &button_width);
    draw_button(button_x, button_y, button_width, minesweeper_tr("困难", "Hard"), g_cols == 30);

    char mines_text[32];
    char flags_text[32];
    char time_text[32];
    snprintf(mines_text, sizeof(mines_text), "%s: %d", minesweeper_tr("地雷", "Mines"), g_mine_count);
    snprintf(flags_text, sizeof(flags_text), "%s: %d", minesweeper_tr("旗帜", "Flags"), g_flags);
    snprintf(time_text, sizeof(time_text), "%s: %d", minesweeper_tr("时间", "Time"), g_display_seconds);
    int stats_width = (g_width - 40) / 3;
    xapi_DrawText(g_window, 20, 96, mines_text, 10, COLOR_TEXT);
    xapi_DrawText(g_window, 20 + stats_width, 96, flags_text, 10, COLOR_TEXT);
    xapi_DrawText(g_window, 20 + stats_width * 2, 96, time_text, 10, COLOR_TEXT);

    int board_x;
    int board_y;
    int cell_size;
    board_bounds(&board_x, &board_y, &cell_size);
    if (cell_size >= 12)
    {
        xapi_DrawRect(g_window, board_x - 1, board_y - 1, board_x + g_cols * cell_size, board_y + g_rows * cell_size,
                      COLOR_BORDER, true);
        for (int row = 0; row < g_rows; ++row)
        {
            for (int col = 0; col < g_cols; ++col)
            {
                draw_cell(row, col, board_x + col * cell_size, board_y + row * cell_size, cell_size);
            }
        }
    }
    else { xapi_DrawText(g_window, 20, 126, minesweeper_tr("窗口过小", "Window is too small"), 12, COLOR_DANGER); }

    xapi_DrawText(g_window, 20, g_height - 28, game_status(), 11, status_color());
    xapi_RefreshWindow(g_window);
    g_need_redraw = false;
}

static bool cell_at_point(int x, int y, int *row, int *col)
{
    int board_x;
    int board_y;
    int cell_size;
    board_bounds(&board_x, &board_y, &cell_size);
    if (cell_size < 12 || x < board_x || y < board_y) return false;

    int selected_col = (x - board_x) / cell_size;
    int selected_row = (y - board_y) / cell_size;
    if (selected_row < 0 || selected_row >= g_rows || selected_col < 0 || selected_col >= g_cols) return false;

    *row = selected_row;
    *col = selected_col;
    return true;
}

static void handle_left_click(int x, int y)
{
    int button_x;
    int button_y;
    int button_width;
    control_button_rect(0, &button_x, &button_y, &button_width);
    if (in_rect(x, y, button_x, button_y, button_x + button_width - 1, button_y + 28))
    {
        MinesweeperDifficulty difficulty = g_cols == 30   ? MINESWEEPER_HARD
                                           : g_rows == 16 ? MINESWEEPER_MEDIUM
                                                          : MINESWEEPER_EASY;
        reset_game(difficulty);
        return;
    }
    control_button_rect(1, &button_x, &button_y, &button_width);
    if (in_rect(x, y, button_x, button_y, button_x + button_width - 1, button_y + 28))
    {
        reset_game(MINESWEEPER_EASY);
        return;
    }
    control_button_rect(2, &button_x, &button_y, &button_width);
    if (in_rect(x, y, button_x, button_y, button_x + button_width - 1, button_y + 28))
    {
        reset_game(MINESWEEPER_MEDIUM);
        return;
    }
    control_button_rect(3, &button_x, &button_y, &button_width);
    if (in_rect(x, y, button_x, button_y, button_x + button_width - 1, button_y + 28))
    {
        reset_game(MINESWEEPER_HARD);
        return;
    }

    int row;
    int col;
    if (cell_at_point(x, y, &row, &col)) reveal_cell(row, col);
}

static void minesweeper_message(UINT64 type, UINT64 h_data, UINT64 l_data)
{
    if (type == MSG_LBUTTON) { handle_left_click((int)h_data, (int)l_data); }
    else if (type == MSG_RBUTTON)
    {
        int row;
        int col;
        if (cell_at_point((int)h_data, (int)l_data, &row, &col)) toggle_flag(row, col);
    }
    else if (type == MSG_CHAR)
    {
        if (l_data == 'n' || l_data == 'N')
        {
            MinesweeperDifficulty difficulty = g_cols == 30   ? MINESWEEPER_HARD
                                               : g_rows == 16 ? MINESWEEPER_MEDIUM
                                                              : MINESWEEPER_EASY;
            reset_game(difficulty);
        }
    }
    else if (type == MSG_RESIZE)
    {
        g_width       = (int)h_data;
        g_height      = (int)l_data;
        g_need_redraw = true;
    }
}

static int minesweeper_main_impl(int argc, char *argv[], char *envp[])
{
    (void)argc;
    (void)argv;
    (void)envp;

    XWINDOW window;
    window.title  = (char *)"Minesweeper";
    window.width  = MINESWEEPER_WIDTH;
    window.height = MINESWEEPER_HEIGHT;
    window.sets   = XWIN_NORMAL | XWIN_SUPPORT_RESIZEABLE;
    xapi_CreateWindow(&g_window, &window);
    if (g_window == 0) return -1;

    xapi_SetIcon(g_window, (char *)"/system/icon/unknowexe.png");
    SetMsgPrcor(g_window, minesweeper_message);
    reset_game(MINESWEEPER_EASY);

    while (true)
    {
        int seconds = elapsed_seconds();
        if (seconds != g_display_seconds)
        {
            g_display_seconds = seconds;
            g_need_redraw     = true;
        }
        if (g_need_redraw) render();
        xapi_Sleep(50);
    }
}

extern "C" int minesweeper_main_cpp(int argc, char *argv[], char *envp[]) asm("_Z4mainiPPcS0_");
extern "C" int minesweeper_main_cpp(int argc, char *argv[], char *envp[])
{
    return minesweeper_main_impl(argc, argv, envp);
}
