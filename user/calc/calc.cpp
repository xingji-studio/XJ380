#include "../include/x3api.h"

#define COLOR_BACKGROUND     0xF5F7FAFF
#define COLOR_DISPLAY_BG     0xFFFFFFFF
#define COLOR_DISPLAY_BORDER 0xD1D9E6FF
#define COLOR_NUMBER_BG      0xE3E8F0FF
#define COLOR_OPERATOR_BG    0xA0AEC0FF
#define COLOR_EQUAL_BG       0x4C6EF5FF
#define COLOR_FUNCTION_BG    0xF0B429FF
#define COLOR_TEXT_DARK      0x2D3748FF
#define COLOR_TEXT_LIGHT     0xFFFFFFFF

enum ButtonId
{
    BTN_ZERO = 100,
    BTN_ONE = 101,
    BTN_TWO = 102,
    BTN_THREE = 103,
    BTN_FOUR = 104,
    BTN_FIVE = 105,
    BTN_SIX = 106,
    BTN_SEVEN = 107,
    BTN_EIGHT = 108,
    BTN_NINE = 109,
    BTN_ADD = 200,
    BTN_SUB = 201,
    BTN_MUL = 202,
    BTN_DIV = 203,
    BTN_EQ = 204,
    BTN_CLEAR = 300,
    BTN_BACK = 301,
    BTN_NEG = 302,
};

typedef struct CalculatorState
{
    char display[32];
    long long result;
    long long operand1;
    long long operand2;
    char operation;
    bool is_new_operand;
    bool running;
} CalculatorState;

typedef struct CalcButton
{
    UINT64 id;
    int x;
    int y;
    int width;
    int height;
    const char *label;
    UINT32 bg_color;
    UINT32 text_color;
} CalcButton;

static HDLE window_handle = 0;
static XCanvas window_canvas;
static XCOLORA window_pixels[380 * 480];
static XEventLoop event_loop;
static CalculatorState calc_state;

static const CalcButton kButtons[] = {
    {BTN_CLEAR, 20, 110, 75, 60, "C", COLOR_FUNCTION_BG, COLOR_TEXT_LIGHT},
    {BTN_BACK, 105, 110, 75, 60, "<-", COLOR_FUNCTION_BG, COLOR_TEXT_LIGHT},
    {BTN_NEG, 190, 110, 75, 60, "neg", COLOR_FUNCTION_BG, COLOR_TEXT_LIGHT},
    {BTN_DIV, 275, 110, 75, 60, "/", COLOR_OPERATOR_BG, COLOR_TEXT_LIGHT},
    {BTN_SEVEN, 20, 180, 75, 60, "7", COLOR_NUMBER_BG, COLOR_TEXT_DARK},
    {BTN_EIGHT, 105, 180, 75, 60, "8", COLOR_NUMBER_BG, COLOR_TEXT_DARK},
    {BTN_NINE, 190, 180, 75, 60, "9", COLOR_NUMBER_BG, COLOR_TEXT_DARK},
    {BTN_MUL, 275, 180, 75, 60, "*", COLOR_OPERATOR_BG, COLOR_TEXT_LIGHT},
    {BTN_FOUR, 20, 250, 75, 60, "4", COLOR_NUMBER_BG, COLOR_TEXT_DARK},
    {BTN_FIVE, 105, 250, 75, 60, "5", COLOR_NUMBER_BG, COLOR_TEXT_DARK},
    {BTN_SIX, 190, 250, 75, 60, "6", COLOR_NUMBER_BG, COLOR_TEXT_DARK},
    {BTN_SUB, 275, 250, 75, 60, "-", COLOR_OPERATOR_BG, COLOR_TEXT_LIGHT},
    {BTN_ONE, 20, 320, 75, 60, "1", COLOR_NUMBER_BG, COLOR_TEXT_DARK},
    {BTN_TWO, 105, 320, 75, 60, "2", COLOR_NUMBER_BG, COLOR_TEXT_DARK},
    {BTN_THREE, 190, 320, 75, 60, "3", COLOR_NUMBER_BG, COLOR_TEXT_DARK},
    {BTN_ADD, 275, 320, 75, 60, "+", COLOR_OPERATOR_BG, COLOR_TEXT_LIGHT},
    {BTN_ZERO, 20, 390, 160, 60, "0", COLOR_NUMBER_BG, COLOR_TEXT_DARK},
    {BTN_EQ, 190, 390, 75, 60, "=", COLOR_EQUAL_BG, COLOR_TEXT_LIGHT},
};

static long long calc_str_to_int(const char *str)
{
    if (str == NULL || *str == '\0') return 0;

    bool negative = false;
    long long value = 0;
    const char *p = str;
    if (*p == '-')
    {
        negative = true;
        ++p;
    }
    else if (*p == '+')
    {
        ++p;
    }

    while (*p >= '0' && *p <= '9')
    {
        value = value * 10 + (*p - '0');
        ++p;
    }

    return negative ? -value : value;
}

static void calc_int_to_str(long long value, char *buffer, int buffer_size)
{
    if (buffer == NULL || buffer_size <= 0) return;

    if (value == 0)
    {
        strncpy(buffer, "0", (size_t)buffer_size);
        buffer[buffer_size - 1] = '\0';
        return;
    }

    bool negative = value < 0;
    unsigned long long abs_value = negative ? (unsigned long long)(-value) : (unsigned long long)value;
    char temp[32];
    int index = 0;

    while (abs_value > 0 && index < (int)sizeof(temp) - 1)
    {
        temp[index++] = (char)('0' + (abs_value % 10));
        abs_value /= 10;
    }

    int out = 0;
    if (negative && out < buffer_size - 1)
    {
        buffer[out++] = '-';
    }

    while (index > 0 && out < buffer_size - 1)
    {
        buffer[out++] = temp[--index];
    }

    buffer[out] = '\0';
}

static void calc_init()
{
    memset(&calc_state, 0, sizeof(calc_state));
    strcpy(calc_state.display, "0");
    calc_state.is_new_operand = true;
    calc_state.running = true;
}

static void calc_update_result_text(long long value)
{
    char buffer[32];
    memset(buffer, 0, sizeof(buffer));
    calc_int_to_str(value, buffer, sizeof(buffer));
    strcpy(calc_state.display, buffer);
}

static void calc_perform()
{
    calc_state.operand2 = calc_str_to_int(calc_state.display);

    switch (calc_state.operation)
    {
    case '+':
        calc_state.result = calc_state.operand1 + calc_state.operand2;
        break;
    case '-':
        calc_state.result = calc_state.operand1 - calc_state.operand2;
        break;
    case '*':
        calc_state.result = calc_state.operand1 * calc_state.operand2;
        break;
    case '/':
        if (calc_state.operand2 == 0)
        {
            strcpy(calc_state.display, "Error");
            calc_state.is_new_operand = true;
            calc_state.operation = '\0';
            return;
        }
        calc_state.result = calc_state.operand1 / calc_state.operand2;
        break;
    default:
        calc_state.result = calc_state.operand2;
        break;
    }

    calc_update_result_text(calc_state.result);
    calc_state.is_new_operand = true;
    calc_state.operation = '\0';
}

static void calc_handle_number(int num)
{
    if (calc_state.is_new_operand || strcmp(calc_state.display, "Error") == 0)
    {
        strcpy(calc_state.display, "0");
        calc_state.is_new_operand = false;
    }

    if (strlen(calc_state.display) >= 8) return;

    if (strcmp(calc_state.display, "0") == 0)
    {
        calc_state.display[0] = (char)('0' + num);
        calc_state.display[1] = '\0';
        return;
    }

    size_t len = strlen(calc_state.display);
    calc_state.display[len] = (char)('0' + num);
    calc_state.display[len + 1] = '\0';
}

static void calc_handle_operator(char op)
{
    if (strcmp(calc_state.display, "Error") == 0)
    {
        calc_init();
    }

    if (calc_state.operation != '\0' && !calc_state.is_new_operand)
    {
        calc_perform();
    }

    calc_state.operand1 = calc_str_to_int(calc_state.display);
    calc_state.operation = op;
    calc_state.is_new_operand = true;
}

static void calc_handle_backspace()
{
    if (calc_state.is_new_operand || strcmp(calc_state.display, "0") == 0 || strcmp(calc_state.display, "Error") == 0)
    {
        return;
    }

    size_t len = strlen(calc_state.display);
    if (len <= 1)
    {
        strcpy(calc_state.display, "0");
        calc_state.is_new_operand = true;
        return;
    }

    calc_state.display[len - 1] = '\0';
}

static void calc_handle_negate()
{
    if (strcmp(calc_state.display, "0") == 0 || strcmp(calc_state.display, "Error") == 0) return;

    long long value = calc_str_to_int(calc_state.display);
    calc_update_result_text(-value);
    calc_state.is_new_operand = false;
}

static const CalcButton *calc_find_button_at(int x, int y)
{
    for (UINT64 i = 0; i < sizeof(kButtons) / sizeof(kButtons[0]); ++i)
    {
        const CalcButton *button = &kButtons[i];
        if (x >= button->x && x <= button->x + button->width &&
            y >= button->y && y <= button->y + button->height)
        {
            return button;
        }
    }
    return NULL;
}

static void calc_apply_button(UINT64 button_id)
{
    if (button_id >= BTN_ZERO && button_id <= BTN_NINE)
    {
        calc_handle_number((int)(button_id - BTN_ZERO));
        return;
    }

    switch (button_id)
    {
    case BTN_ADD:
        calc_handle_operator('+');
        break;
    case BTN_SUB:
        calc_handle_operator('-');
        break;
    case BTN_MUL:
        calc_handle_operator('*');
        break;
    case BTN_DIV:
        calc_handle_operator('/');
        break;
    case BTN_EQ:
        if (calc_state.operation != '\0') calc_perform();
        break;
    case BTN_CLEAR:
        calc_init();
        break;
    case BTN_BACK:
        calc_handle_backspace();
        break;
    case BTN_NEG:
        calc_handle_negate();
        break;
    default:
        break;
    }
}

static void calc_draw_button(const CalcButton *button)
{
    xapi_CanvasFillRect(&window_canvas, button->x, button->y,
                        button->x + button->width, button->y + button->height, button->bg_color);
    xapi_CanvasStrokeRect(&window_canvas, button->x, button->y,
                          button->x + button->width, button->y + button->height, COLOR_DISPLAY_BORDER);
}

static void calc_draw_display()
{
    xapi_CanvasFillRect(&window_canvas, 20, 20, 340, 90, COLOR_DISPLAY_BG);
    xapi_CanvasStrokeRect(&window_canvas, 20, 20, 340, 90, COLOR_DISPLAY_BORDER);
}

static void calc_draw_ttf_text(int x, int y, const char *text, UINT32 size, UINT32 color)
{
    xapi_DrawText(window_handle, (UINT32)x, (UINT32)y, (char *)text, size, color);
}

static void calc_draw_ttf_button_label(const CalcButton *button)
{
    UINT64 text_width = xapi_CalcTextWidth((char *)button->label, 18);
    int text_x = button->x + (button->width - (int)text_width) / 2;
    int text_y = button->y + (button->height - 18) / 2 - 2;
    if (text_x < button->x + 6) text_x = button->x + 6;
    calc_draw_ttf_text(text_x, text_y, button->label, 18, button->text_color);
}

static void calc_draw_ttf_overlay()
{
    calc_draw_ttf_text(118, 6, "Calculator", 18, COLOR_TEXT_DARK);

    UINT64 display_width = xapi_CalcTextWidth(calc_state.display, 24);
    int display_x = 332 - (int)display_width;
    if (display_x < 28) display_x = 28;
    calc_draw_ttf_text(display_x, 38, calc_state.display, 24, COLOR_TEXT_DARK);

    for (UINT64 i = 0; i < sizeof(kButtons) / sizeof(kButtons[0]); ++i)
    {
        calc_draw_ttf_button_label(&kButtons[i]);
    }
}

static void calc_render_static()
{
    xapi_CanvasClear(&window_canvas, COLOR_BACKGROUND);
    calc_draw_display();

    for (UINT64 i = 0; i < sizeof(kButtons) / sizeof(kButtons[0]); ++i)
    {
        calc_draw_button(&kButtons[i]);
    }

    xapi_CanvasPresent(&window_canvas);
}

static void calc_render_display()
{
    calc_draw_display();
    xapi_CanvasPresentRect(&window_canvas, 20, 20, 340, 90);
    UINT64 display_width = xapi_CalcTextWidth(calc_state.display, 24);
    int display_x = 332 - (int)display_width;
    if (display_x < 28) display_x = 28;
    calc_draw_ttf_text(display_x, 38, calc_state.display, 24, COLOR_TEXT_DARK);
    xapi_RefreshPartWindow(window_handle, 20, 20, 340, 90);
}

static void calc_render_full()
{
    calc_render_static();
    calc_draw_ttf_overlay();
    xapi_RefreshWindow(window_handle);
}

static void calc_handle_char(UINT64 ch)
{
    if (ch >= '0' && ch <= '9')
    {
        calc_handle_number((int)(ch - '0'));
        return;
    }

    switch ((char)ch)
    {
    case '+':
        calc_handle_operator('+');
        break;
    case '-':
        calc_handle_operator('-');
        break;
    case '*':
        calc_handle_operator('*');
        break;
    case '/':
        calc_handle_operator('/');
        break;
    case '=':
        if (calc_state.operation != '\0') calc_perform();
        break;
    case 'c':
    case 'C':
        calc_init();
        break;
    case 'q':
    case 'Q':
        calc_state.running = false;
        break;
    default:
        break;
    }
}

static void calc_handle_special(UINT64 ch)
{
    if (ch == '\b')
    {
        calc_handle_backspace();
    }
    else if (ch == '\n')
    {
        if (calc_state.operation != '\0') calc_perform();
    }
}

int main(int argc, char *argv[], char *envp[])
{
    (void)argc;
    (void)argv;
    (void)envp;

    memset(&event_loop, 0, sizeof(event_loop));
    event_loop.message_fd = -1;
    event_loop.ipc_fd = -1;

    calc_init();

    XWINDOW window;
    memset(&window, 0, sizeof(window));
    window.width = 380;
    window.height = 480;
    window.title = (char *)"Calculator";
    window.sets = XWIN_NORMAL;

    xapi_CreateWindow(&window_handle, &window);
    xapi_SetIcon(window_handle, (char *)"/system/icon/calc.png");

    memset(&window_canvas, 0, sizeof(window_canvas));
    window_canvas.handle = window_handle;
    window_canvas.width = 380;
    window_canvas.height = 480;
    window_canvas.pixels = window_pixels;

    if (!xapi_EventLoopInit(&event_loop))
    {
        xapi_OutputSerial((char *)"calc: event fd init failed\n");
        xapi_CloseWindow(window_handle);
        return 1;
    }

    calc_render_full();

    while (calc_state.running)
    {
        XEvent event;
        memset(&event, 0, sizeof(event));
        int ready = xapi_EventLoopWait(&event_loop, NULL, 0, -1, &event);
        if (ready <= 0) continue;
        if (event.kind != XEVENT_GUI) continue;

        switch (event.gui.Type)
        {
        case MSG_LBUTTON:
        {
            const CalcButton *button = calc_find_button_at((int)event.gui.hData, (int)event.gui.lData);
            if (button != NULL)
            {
                calc_apply_button(button->id);
                calc_render_display();
            }
            break;
        }
        case MSG_CHAR:
            calc_handle_char(event.gui.lData);
            if (calc_state.running) calc_render_display();
            break;
        case MSG_SPCHAR:
            calc_handle_special(event.gui.lData);
            calc_render_display();
            break;
        case MSG_RBUTTON:
            calc_state.running = false;
            break;
        default:
            break;
        }
    }

    xapi_EventLoopClose(&event_loop);
    xapi_CloseWindow(window_handle);
    return 0;
}
