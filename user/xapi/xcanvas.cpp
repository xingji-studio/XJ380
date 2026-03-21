#include "./include/xcanvas.h"
#include "./include/xcanvas_font.h"

static XCOLORA xcanvas_color(UINT32 color)
{
    XCOLORA out;
    out.Red = (UINT8)((color >> 24) & 0xFF);
    out.Green = (UINT8)((color >> 16) & 0xFF);
    out.Blue = (UINT8)((color >> 8) & 0xFF);
    out.Alpha = (UINT8)(color & 0xFF);
    return out;
}

static void xcanvas_swap_int(int *a, int *b)
{
    int tmp = *a;
    *a = *b;
    *b = tmp;
}

static bool xcanvas_clip_rect(const XCanvas *canvas, int *x1, int *y1, int *x2, int *y2)
{
    if (canvas == NULL || canvas->pixels == NULL || canvas->width == 0 || canvas->height == 0) return false;

    if (*x1 > *x2) xcanvas_swap_int(x1, x2);
    if (*y1 > *y2) xcanvas_swap_int(y1, y2);

    if (*x2 < 0 || *y2 < 0) return false;
    if (*x1 >= (int)canvas->width || *y1 >= (int)canvas->height) return false;

    if (*x1 < 0) *x1 = 0;
    if (*y1 < 0) *y1 = 0;
    if (*x2 >= (int)canvas->width) *x2 = (int)canvas->width - 1;
    if (*y2 >= (int)canvas->height) *y2 = (int)canvas->height - 1;
    return true;
}

bool xapi_CanvasInit(XCanvas *canvas, HDLE handle)
{
    if (canvas == NULL || handle == 0) return false;

    memset(canvas, 0, sizeof(*canvas));
    UINT64 width = 0;
    UINT64 height = 0;
    xapi_GetWindowSize(handle, &width, &height);
    if (width == 0 || height == 0) return false;

    canvas->pixels = (XCOLORA *)malloc((size_t)(width * height * sizeof(XCOLORA)));
    if (canvas->pixels == NULL) return false;

    canvas->handle = handle;
    canvas->width = (UINT32)width;
    canvas->height = (UINT32)height;
    xapi_CanvasClear(canvas, 0x000000FF);
    return true;
}

void xapi_CanvasDestroy(XCanvas *canvas)
{
    if (canvas == NULL) return;
    if (canvas->pixels != NULL) free(canvas->pixels);
    memset(canvas, 0, sizeof(*canvas));
}

void xapi_CanvasClear(XCanvas *canvas, UINT32 color)
{
    if (canvas == NULL || canvas->pixels == NULL) return;

    XCOLORA fill = xcanvas_color(color);
    UINT32 count = canvas->width * canvas->height;
    for (UINT32 i = 0; i < count; ++i)
    {
        canvas->pixels[i] = fill;
    }
}

void xapi_CanvasDrawPoint(XCanvas *canvas, UINT32 x, UINT32 y, UINT32 color)
{
    if (canvas == NULL || canvas->pixels == NULL) return;
    if (x >= canvas->width || y >= canvas->height) return;

    canvas->pixels[y * canvas->width + x] = xcanvas_color(color);
}

void xapi_CanvasDrawLine(XCanvas *canvas, int x1, int y1, int x2, int y2, UINT32 color)
{
    if (canvas == NULL || canvas->pixels == NULL) return;

    int dx = x2 - x1;
    if (dx < 0) dx = -dx;
    int sx = x1 < x2 ? 1 : -1;

    int dy = y2 - y1;
    if (dy < 0) dy = -dy;
    dy = -dy;
    int sy = y1 < y2 ? 1 : -1;

    int err = dx + dy;
    for (;;)
    {
        if (x1 >= 0 && y1 >= 0 && x1 < (int)canvas->width && y1 < (int)canvas->height)
        {
            canvas->pixels[y1 * canvas->width + x1] = xcanvas_color(color);
        }

        if (x1 == x2 && y1 == y2) break;

        int e2 = err * 2;
        if (e2 >= dy)
        {
            err += dy;
            x1 += sx;
        }
        if (e2 <= dx)
        {
            err += dx;
            y1 += sy;
        }
    }
}

void xapi_CanvasFillRect(XCanvas *canvas, int x1, int y1, int x2, int y2, UINT32 color)
{
    if (!xcanvas_clip_rect(canvas, &x1, &y1, &x2, &y2)) return;

    XCOLORA fill = xcanvas_color(color);
    for (int y = y1; y <= y2; ++y)
    {
        XCOLORA *row = canvas->pixels + y * canvas->width;
        for (int x = x1; x <= x2; ++x)
        {
            row[x] = fill;
        }
    }
}

void xapi_CanvasStrokeRect(XCanvas *canvas, int x1, int y1, int x2, int y2, UINT32 color)
{
    if (canvas == NULL || canvas->pixels == NULL) return;

    xapi_CanvasDrawLine(canvas, x1, y1, x2, y1, color);
    xapi_CanvasDrawLine(canvas, x1, y2, x2, y2, color);
    xapi_CanvasDrawLine(canvas, x1, y1, x1, y2, color);
    xapi_CanvasDrawLine(canvas, x2, y1, x2, y2, color);
}

void xapi_CanvasDrawChar(XCanvas *canvas, int x, int y, char ch, UINT32 color)
{
    if (canvas == NULL || canvas->pixels == NULL) return;

    unsigned int glyph = (unsigned char)ch;
    const unsigned char *font = &kXCanvasFont8x16[glyph * 16];
    XCOLORA fg = xcanvas_color(color);

    for (int row = 0; row < 16; ++row)
    {
        unsigned char bits = font[row];
        int py = y + row;
        if (py < 0 || py >= (int)canvas->height) continue;

        for (int col = 0; col < 8; ++col)
        {
            if (((bits << col) & 0x80u) == 0) continue;
            int px = x + col;
            if (px < 0 || px >= (int)canvas->width) continue;
            canvas->pixels[py * canvas->width + px] = fg;
        }
    }
}

void xapi_CanvasDrawText(XCanvas *canvas, int x, int y, const char *text, UINT32 color)
{
    if (canvas == NULL || canvas->pixels == NULL || text == NULL) return;

    int pen_x = x;
    int pen_y = y;
    for (const char *p = text; *p; ++p)
    {
        if (*p == '\n')
        {
            pen_x = x;
            pen_y += 16;
            continue;
        }

        xapi_CanvasDrawChar(canvas, pen_x, pen_y, *p, color);
        pen_x += 8;
    }
}

void xapi_CanvasWrite(XCanvas *canvas)
{
    if (canvas == NULL || canvas->pixels == NULL) return;
    xapi_WriteBufferA(canvas->handle, 0, 0, canvas->width, canvas->height, canvas->pixels);
}

void xapi_CanvasPresent(XCanvas *canvas)
{
    if (canvas == NULL || canvas->pixels == NULL) return;
    xapi_CanvasWrite(canvas);
    xapi_RefreshWindow(canvas->handle);
}

void xapi_CanvasWriteRect(XCanvas *canvas, int x1, int y1, int x2, int y2)
{
    if (!xcanvas_clip_rect(canvas, &x1, &y1, &x2, &y2)) return;

    UINT32 width = (UINT32)(x2 - x1 + 1);
    for (int y = y1; y <= y2; ++y)
    {
        XCOLORA *row = canvas->pixels + y * canvas->width + x1;
        xapi_WriteBufferA(canvas->handle, (UINT32)x1, (UINT32)y, width, 1, row);
    }
}

void xapi_CanvasPresentRect(XCanvas *canvas, int x1, int y1, int x2, int y2)
{
    if (!xcanvas_clip_rect(canvas, &x1, &y1, &x2, &y2)) return;

    xapi_CanvasWriteRect(canvas, x1, y1, x2, y2);
    xapi_RefreshPartWindow(canvas->handle, (UINT32)x1, (UINT32)y1, (UINT32)x2, (UINT32)y2);
}
