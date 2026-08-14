#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <xapi.h>

#include "doomgeneric.h"
#include "doomkeys.h"

#define DOOM_WIDTH          640
#define DOOM_HEIGHT         400
#define DOOM_KEY_QUEUE_SIZE 128

typedef struct doom_key_event
{
    unsigned char key;
    unsigned char pressed;
} doom_key_event;

static HDLE                  doom_window;
static UINT64                doom_window_width;
static UINT64                doom_window_height;
static XCOLORA              *doom_frame;
static doom_key_event        doom_key_queue[DOOM_KEY_QUEUE_SIZE];
static volatile unsigned int doom_key_read;
static volatile unsigned int doom_key_write;

static int doom_windowed_mode(int argc, char **argv)
{
    for (int i = 1; i < argc; ++i)
    {
        if (argv[i] != NULL && strcmp(argv[i], "-windowed") == 0) return 1;
    }
    return 0;
}

static unsigned char doom_translate_key(UINT64 value)
{
    switch (value)
    {
    case XKEY_ESC: return KEY_ESCAPE;
    case XKEY_BACKSPACE: return KEY_BACKSPACE;
    case XKEY_TAB: return KEY_TAB;
    case XKEY_ENTER: return KEY_ENTER;
    case XKEY_SHIFT: return KEY_RSHIFT;
    case XKEY_CTRL: return KEY_FIRE;
    case XKEY_ALT: return KEY_LALT;
    case XKEY_SPACE: return KEY_USE;
    case XKEY_F1: return KEY_F1;
    case XKEY_F2: return KEY_F2;
    case XKEY_F3: return KEY_F3;
    case XKEY_F4: return KEY_F4;
    case XKEY_F5: return KEY_F5;
    case XKEY_F6: return KEY_F6;
    case XKEY_F7: return KEY_F7;
    case XKEY_F8: return KEY_F8;
    case XKEY_F9: return KEY_F9;
    case XKEY_F10: return KEY_F10;
    case XKEY_F11: return KEY_F11;
    case XKEY_F12: return KEY_F12;
    case XKEY_HOME: return KEY_HOME;
    case XKEY_UP: return KEY_UPARROW;
    case XKEY_PAGE_UP: return KEY_PGUP;
    case XKEY_LEFT: return KEY_LEFTARROW;
    case XKEY_RIGHT: return KEY_RIGHTARROW;
    case XKEY_END: return KEY_END;
    case XKEY_DOWN: return KEY_DOWNARROW;
    case XKEY_PAGE_DOWN: return KEY_PGDN;
    case XKEY_INSERT: return KEY_INS;
    case XKEY_DELETE: return KEY_DEL;
    default:
        if (value >= 'A' && value <= 'Z') return (unsigned char)(value - 'A' + 'a');
        if (value >= 32 && value <= 126) return (unsigned char)value;
        if (value == '\n' || value == '\r') return KEY_ENTER;
        return 0;
    }
}

static void doom_queue_key(unsigned char key, unsigned char pressed)
{
    if (key == 0) return;

    unsigned int next = (doom_key_write + 1) % DOOM_KEY_QUEUE_SIZE;
    if (next == doom_key_read) doom_key_read = (doom_key_read + 1) % DOOM_KEY_QUEUE_SIZE;

    doom_key_queue[doom_key_write].key     = key;
    doom_key_queue[doom_key_write].pressed = pressed;
    doom_key_write                         = next;
}

static void doom_push_key(UINT64 type, UINT64 value)
{
    doom_queue_key(doom_translate_key(value), type == MSG_KEYDOWN);
}

static void doom_message(UINT64 type, UINT64 h_data, UINT64 l_data)
{
    (void)h_data;
    if (type == MSG_KEYDOWN || type == MSG_KEYUP) { doom_push_key(type, l_data); }
    else if (type == MSG_LBUTTON)
    {
        doom_queue_key(KEY_FIRE, 1);
        doom_queue_key(KEY_FIRE, 0);
    }
    else if (type == MSG_RBUTTON)
    {
        doom_queue_key(KEY_USE, 1);
        doom_queue_key(KEY_USE, 0);
    }
}

void doom_xj380_prepare_window(int argc, char **argv)
{
    XWINDOW window;
    window.width  = DOOM_WIDTH;
    window.height = DOOM_HEIGHT;
    window.title  = (char *)"DOOM - Freedoom";
    window.sets   = doom_windowed_mode(argc, argv) ? XWIN_NORMAL : XWIN_FULL_SCR;

    xapi_CreateWindow(&doom_window, &window);
    if (doom_window == 0) abort();
    xapi_GetWindowSize(doom_window, &doom_window_width, &doom_window_height);
    if (doom_window_width == 0 || doom_window_height == 0) abort();
    SetMsgPrcor(doom_window, doom_message);

    doom_frame = (XCOLORA *)calloc((size_t)doom_window_width * (size_t)doom_window_height, sizeof(XCOLORA));
    if (doom_frame == NULL) abort();
}

void DG_Init(void) {}

static void doom_clear_frame(void)
{
    size_t count = (size_t)doom_window_width * (size_t)doom_window_height;
    for (size_t i = 0; i < count; ++i)
    {
        doom_frame[i].Red   = 0;
        doom_frame[i].Green = 0;
        doom_frame[i].Blue  = 0;
        doom_frame[i].Alpha = 0xff;
    }
}

void DG_DrawFrame(void)
{
    unsigned int draw_width  = (unsigned int)doom_window_width;
    unsigned int draw_height = (unsigned int)(draw_width * DOOM_HEIGHT / DOOM_WIDTH);
    if (draw_height > doom_window_height)
    {
        draw_height = (unsigned int)doom_window_height;
        draw_width  = draw_height * DOOM_WIDTH / DOOM_HEIGHT;
    }
    unsigned int origin_x = ((unsigned int)doom_window_width - draw_width) / 2;
    unsigned int origin_y = ((unsigned int)doom_window_height - draw_height) / 2;

    doom_clear_frame();
    for (unsigned int y = 0; y < draw_height; ++y)
    {
        unsigned int source_y = y * DOOM_HEIGHT / draw_height;
        XCOLORA     *row      = doom_frame + (origin_y + y) * doom_window_width + origin_x;
        for (unsigned int x = 0; x < draw_width; ++x)
        {
            unsigned int source_x = x * DOOM_WIDTH / draw_width;
            uint32_t     source   = DG_ScreenBuffer[source_y * DOOM_WIDTH + source_x];
            XCOLORA      color;
            color.Red   = (UINT8)((source >> 16) & 0xff);
            color.Green = (UINT8)((source >> 8) & 0xff);
            color.Blue  = (UINT8)(source & 0xff);
            color.Alpha = 0xff;

            row[x] = color;
        }
    }

    xapi_WriteBufferA(doom_window, 0, 0, (UINT32)doom_window_width, (UINT32)doom_window_height, doom_frame);
    xapi_RefreshWindow(doom_window);
}

void DG_SleepMs(uint32_t ms)
{
    xapi_Sleep(ms);
}

uint32_t DG_GetTicksMs(void)
{
    return (uint32_t)(xapi_GetTimeNano() / 1000000ULL);
}

int DG_GetKey(int *pressed, unsigned char *key)
{
    if (doom_key_read == doom_key_write) return 0;

    doom_key_event event = doom_key_queue[doom_key_read];
    doom_key_read        = (doom_key_read + 1) % DOOM_KEY_QUEUE_SIZE;
    *pressed             = event.pressed;
    *key                 = event.key;
    return 1;
}

void DG_SetWindowTitle(const char *title)
{
    if (doom_window != 0) xapi_SetWindowTitle(doom_window, (char *)title);
}

void doom_xj380_close_window(void)
{
    if (doom_window == 0) return;
    xapi_CloseWindow(doom_window);
    doom_window = 0;
}
