// Test-only observation of production application text calls. The real XAPI
// functions still render each run; this object is linked only by the QEMU audit.
#include <x3api.h>

static unsigned audit_sequence;

static void audit_quote(char *out, unsigned capacity, const char *text)
{
    unsigned used = 0;
    for (; text && *text && used + 7 < capacity; ++text)
    {
        unsigned char ch = *text;
        if (ch == '\n' || ch == '\r' || ch == '\t' || ch == '"' || ch == '\\')
        {
            out[used++] = '\\';
            out[used++] = ch == '\n' ? 'n' : ch == '\r' ? 'r' : ch == '\t' ? 't' : ch;
        }
        else if (ch >= 32) out[used++] = ch;
    }
    out[used] = 0;
}

static void audit_run(const char *kind, int x, int y, const char *text, const XTextStyle *style,
                      UINT32 color, const XTextRect *clip)
{
    XTextMetrics metrics = {};
    xapi_GetTextMetrics(style, text, &metrics);
    char quoted[2048], message[3072], rectangle[128];
    audit_quote(quoted, sizeof(quoted), text);
    if (clip)
        snprintf(rectangle, sizeof(rectangle), "[%d,%d,%d,%d]", clip->x, clip->y, clip->width, clip->height);
    else strcpy(rectangle, "null");
    snprintf(message, sizeof(message),
             "APP_TEXT_DRAW {\"sequence\":%u,\"kind\":\"%s\",\"font\":%u,\"size\":%u,"
             "\"anchor\":%u,\"x\":%d,\"y\":%d,\"reference\":[%d,%d],\"line_height\":%d,"
             "\"ink\":[%d,%d,%d,%d],\"advance\":%d,\"color\":%u,\"clip\":%s,\"text\":\"%s\"}\n",
             ++audit_sequence, kind, style->font, style->size, style->anchor, x, y,
             metrics.reference_top, metrics.reference_bottom, metrics.line_height,
             metrics.ink_left, metrics.ink_top, metrics.ink_right, metrics.ink_bottom,
             metrics.advance_x, color, rectangle, quoted);
    xapi_OutputSerial(message);
}

extern "C" void __real_xapi_DrawTextTop(HDLE, INT32, INT32, WSTR, UINT32, UINT32);
extern "C" void __wrap_xapi_DrawTextTop(HDLE handle, INT32 x, INT32 y, WSTR text, UINT32 size, UINT32 color)
{
    XTextStyle style = {XTEXT_FONT_UI, size, XTEXT_SIZE_NATIVE, XTEXT_ANCHOR_REFERENCE, XTEXT_REFERENCE_AUTO, 0};
    audit_run("top", x, y, text, &style, color, NULL);
    __real_xapi_DrawTextTop(handle, x, y, text, size, color);
}

extern "C" void __real_xapi_DrawMonoTextTop(HDLE, INT32, INT32, WSTR, UINT32);
extern "C" void __wrap_xapi_DrawMonoTextTop(HDLE handle, INT32 x, INT32 y, WSTR text, UINT32 color)
{
    XTextStyle style = {XTEXT_FONT_MONO, 10, XTEXT_SIZE_NATIVE, XTEXT_ANCHOR_REFERENCE, XTEXT_REFERENCE_AUTO, 0};
    audit_run("top", x, y, text, &style, color, NULL);
    __real_xapi_DrawMonoTextTop(handle, x, y, text, color);
}

extern "C" void __real_xapi_DrawTextInRect(HDLE, INT32, INT32, INT32, INT32, WSTR, UINT32, UINT32);
extern "C" void __wrap_xapi_DrawTextInRect(HDLE handle, INT32 x, INT32 y, INT32 width, INT32 height,
                                           WSTR text, UINT32 size, UINT32 color)
{
    XTextStyle style = {XTEXT_FONT_UI, size, XTEXT_SIZE_NATIVE, XTEXT_ANCHOR_REFERENCE, XTEXT_REFERENCE_AUTO, 0};
    XTextMetrics metrics = {};
    xapi_GetTextMetrics(&style, text, &metrics);
    XTextRect clip = {x, y, width, height};
    audit_run("rect", x + (width - metrics.ink_right + metrics.ink_left) / 2,
              y + (height - metrics.reference_bottom + metrics.reference_top) / 2, text, &style, color, &clip);
    __real_xapi_DrawTextInRect(handle, x, y, width, height, text, size, color);
}

extern "C" INT64 __real_xapi_DrawTextEx(HDLE, INT32, INT32, const char *, const XTextStyle *, UINT32,
                                        const XTextRect *);
extern "C" INT64 __wrap_xapi_DrawTextEx(HDLE handle, INT32 x, INT32 y, const char *text,
                                        const XTextStyle *style, UINT32 color, const XTextRect *clip)
{
    audit_run("ex", x, y, text, style, color, clip);
    return __real_xapi_DrawTextEx(handle, x, y, text, style, color, clip);
}

static void audit_present(const char *operation)
{
    char message[128];
    snprintf(message, sizeof(message), "APP_TEXT_PRESENT %s %u\n", operation, audit_sequence);
    xapi_OutputSerial(message);
}

extern "C" INT64 __real_xapi_EndPaint(HDLE, HDLE);
extern "C" INT64 __wrap_xapi_EndPaint(HDLE window, HDLE surface)
{
    INT64 result = __real_xapi_EndPaint(window, surface);
    audit_present("endpaint");
    return result;
}

extern "C" void __real_xapi_RefreshWindow(HDLE);
extern "C" void __wrap_xapi_RefreshWindow(HDLE handle)
{
    __real_xapi_RefreshWindow(handle);
    audit_present("refresh");
}

extern "C" void __real_SetMsgPrcor(HDLE, MsgPrcor);
static MsgPrcor audit_callback;

static void audit_receive(UINT64 type, UINT64 high, UINT64 low)
{
    if (type == MSG_LBUTTON || type == MSG_RBUTTON)
    {
        char message[160];
        snprintf(message, sizeof(message), "APP_TEXT_CLICK {\"type\":%llu,\"x\":%llu,\"y\":%llu}\n",
                 type, high, low);
        xapi_OutputSerial(message);
    }
    if (type == MSG_CRL)
    {
        char message[160];
        snprintf(message, sizeof(message), "APP_TEXT_CONTROL {\"id\":%llu,\"value\":%llu}\n", high, low);
        xapi_OutputSerial(message);
    }
    if (audit_callback) audit_callback(type, high, low);
}

extern "C" void __wrap_SetMsgPrcor(HDLE handle, MsgPrcor callback)
{
    audit_callback = callback;
    __real_SetMsgPrcor(handle, audit_receive);
    audit_present("callback-ready");
}

extern "C" UINT64 __real_xapi_UserLogin(WSTR, WSTR);
extern "C" UINT64 __wrap_xapi_UserLogin(WSTR username, WSTR password)
{
    UINT64 result = __real_xapi_UserLogin(username, password);
    char message[128];
    snprintf(message, sizeof(message), "APP_TEXT_AUTH %lld\n", (long long)result);
    xapi_OutputSerial(message);
    return result;
}

extern "C" void __real_xapi_DrawPicture(HDLE, UINT32, UINT32, UINT32, UINT32, WSTR);
extern "C" void __wrap_xapi_DrawPicture(HDLE handle, UINT32 x, UINT32 y, UINT32 width, UINT32 height, WSTR path)
{
    char quoted[512], message[768];
    audit_quote(quoted, sizeof(quoted), path);
    snprintf(message, sizeof(message),
             "APP_TEXT_IMAGE {\"x\":%u,\"y\":%u,\"width\":%u,\"height\":%u,\"path\":\"%s\"}\n",
             x, y, width, height, quoted);
    xapi_OutputSerial(message);
    __real_xapi_DrawPicture(handle, x, y, width, height, path);
}

extern "C" UINT64 __real_xapi_UserCreateFirst(WSTR, WSTR);
extern "C" UINT64 __wrap_xapi_UserCreateFirst(WSTR username, WSTR password)
{
    UINT64 result = __real_xapi_UserCreateFirst(username, password);
    char message[128];
    snprintf(message, sizeof(message), "APP_TEXT_CREATE %lld\n", (long long)result);
    xapi_OutputSerial(message);
    return result;
}

extern "C" UINT64 __real_xapi_PutTextInputBox(HDLE, UINT64, UINT64, UINT64, WSTR);
extern "C" UINT64 __wrap_xapi_PutTextInputBox(HDLE handle, UINT64 x, UINT64 y, UINT64 width, WSTR text)
{
    UINT64 result = __real_xapi_PutTextInputBox(handle, x, y, width, text);
    char message[256];
    snprintf(message, sizeof(message), "APP_TEXT_INPUT {\"id\":%llu,\"x\":%llu,\"y\":%llu,\"width\":%llu}\n",
             result, x, y, width);
    xapi_OutputSerial(message);
    return result;
}
