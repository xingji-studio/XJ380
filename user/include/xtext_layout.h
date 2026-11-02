#pragma once

#include <x3api.h>

// Application layout uses the same metrics as rasterization. In particular, a
// terminal row is a font line box, while a control label uses the reference box.
static inline XTextStyle xtext_style(UINT32 font, UINT32 size, UINT32 anchor)
{
    XTextStyle style = {font, size, XTEXT_SIZE_NATIVE, anchor, XTEXT_REFERENCE_AUTO, 0};
    return style;
}

static inline XTextMetrics xtext_metrics(UINT32 font, UINT32 size, const char *text = NULL)
{
    XTextStyle style = xtext_style(font, size, XTEXT_ANCHOR_REFERENCE);
    XTextMetrics metrics = {};
    if (xapi_GetTextMetrics(&style, text, &metrics) < 0)
    {
        metrics.ascent = size + size / 2;
        metrics.descent = size / 2;
        metrics.line_height = metrics.ascent + metrics.descent;
        metrics.reference_top = -metrics.ascent;
        metrics.reference_bottom = 0;
        metrics.ch_width = size;
    }
    return metrics;
}

static inline int xtext_reference_y(int top, int height, UINT32 font, UINT32 size)
{
    XTextMetrics metrics = xtext_metrics(font, size);
    return top + (height - (metrics.reference_bottom - metrics.reference_top)) / 2;
}

static inline int xtext_reference_position(UINT32 font, UINT32 size, const char *text, UINT32 byte_offset)
{
    XTextStyle style = xtext_style(font, size, XTEXT_ANCHOR_REFERENCE);
    XTextMetrics metrics = xtext_metrics(font, size, text);
    INT32 position = metrics.advance_x;
    xapi_GetTextPosition(&style, text, byte_offset, &position);
    // Reference-top drawing places the first visible pixel at the supplied x.
    // Translate the logical pen returned by the caret API to that same origin.
    return position - metrics.ink_left;
}

static inline void xtext_draw_ui_row(HDLE handle, int x, int top, int height, char *text, UINT32 size, UINT32 color)
{
    xapi_DrawTextTop(handle, x, xtext_reference_y(top, height, XTEXT_FONT_UI, size), text, size, color);
}

static inline void xtext_draw_mono_row(HDLE handle, int x, int top, int height, char *text, UINT32 color)
{
    xapi_DrawMonoTextTop(handle, x, xtext_reference_y(top, height, XTEXT_FONT_MONO, 10), text, color);
}

struct XTextMonoCell
{
    int width;
    int height;
    int baseline;
};

static inline const XTextMonoCell &xtext_mono_cell()
{
    static XTextMonoCell cell = {};
    if (cell.height == 0)
    {
        XTextMetrics metrics = xtext_metrics(XTEXT_FONT_MONO, 10);
        cell.width = metrics.ch_width > 0 ? metrics.ch_width : 9;
        cell.height = metrics.line_height;
        if (cell.height < metrics.ascent + metrics.descent) cell.height = metrics.ascent + metrics.descent;
        if (cell.height < 1) cell.height = 20;
        cell.baseline = metrics.ascent + (cell.height - metrics.ascent - metrics.descent) / 2;
    }
    return cell;
}

static inline void xtext_draw_mono_line(HDLE handle, int x, int top, const char *text, UINT32 color)
{
    XTextStyle style = xtext_style(XTEXT_FONT_MONO, 10, XTEXT_ANCHOR_BASELINE);
    xapi_DrawTextEx(handle, x, top + xtext_mono_cell().baseline, text, &style, color, NULL);
}
