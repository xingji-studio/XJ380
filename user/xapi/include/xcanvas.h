#pragma once

#include "xguiapi.h"

typedef struct XCanvas
{
    HDLE handle;
    UINT32 width;
    UINT32 height;
    XCOLORA *pixels;
} XCanvas;

bool xapi_CanvasInit(XCanvas *canvas, HDLE handle);
void xapi_CanvasDestroy(XCanvas *canvas);

void xapi_CanvasClear(XCanvas *canvas, UINT32 color);
void xapi_CanvasDrawPoint(XCanvas *canvas, UINT32 x, UINT32 y, UINT32 color);
void xapi_CanvasDrawLine(XCanvas *canvas, int x1, int y1, int x2, int y2, UINT32 color);
void xapi_CanvasFillRect(XCanvas *canvas, int x1, int y1, int x2, int y2, UINT32 color);
void xapi_CanvasStrokeRect(XCanvas *canvas, int x1, int y1, int x2, int y2, UINT32 color);
void xapi_CanvasDrawChar(XCanvas *canvas, int x, int y, char ch, UINT32 color);
void xapi_CanvasDrawText(XCanvas *canvas, int x, int y, const char *text, UINT32 color);

void xapi_CanvasWrite(XCanvas *canvas);
void xapi_CanvasPresent(XCanvas *canvas);
void xapi_CanvasWriteRect(XCanvas *canvas, int x1, int y1, int x2, int y2);
void xapi_CanvasPresentRect(XCanvas *canvas, int x1, int y1, int x2, int y2);
