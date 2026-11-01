#include "browser_fetch.h"
#include "browser_image_decode.h"
#include "browser_platform.h"
#include "browser_events.h"
#include "browser_parser_memory.h"
#include <litehtml.h>
#include <litehtml/url.h>
#include "../include/xapi_json.h"
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <memory>
#include <string>
#include <vector>
#include <cassert>
#include <stdexcept>
#include <thread>

// Only access control changes in the harness; every tested implementation is
// compiled directly from the production source, including the real renderer.
#define private public
#include "../user/browser/browser_app.cpp"
#undef private

static std::string response_body = "<html><body>first version</body></html>";
static std::string response_charset;
static unsigned requests;
static bool stop_on_fetch;
enum class FetchAction { None, FindNext, Supersede, Stop, Throw };
static FetchAction fetch_action;
static std::string action_url;
static const std::string successor_url = "https://example.test/successor";
struct DrawCall { HDLE target; unsigned x, y, width, height; };
static std::vector<DrawCall> rectangles, writes;

BrowserFetchResult browser_fetch_url(const std::string &url, const BrowserFetchOptions &options)
{
    ++requests;
    BrowserFetchResult result;
    if (fetch_action != FetchAction::None && url == action_url && g_app != nullptr)
    {
        const auto action = fetch_action;
        fetch_action = FetchAction::None;
        if (action == FetchAction::Throw) throw std::runtime_error("injected resource failure");
        if (action == FetchAction::Stop) g_app->enqueue_message(MSG_LBUTTON, 190, 25);
        if (action == FetchAction::FindNext)
        {
            g_app->enqueue_message(MSG_LBUTTON, BROWSER_WIDTH - 30, 64);
            g_app->enqueue_message(MSG_SPCHAR, 0, BROWSER_KEY_F3);
        }
        if (action == FetchAction::Supersede)
        {
            g_app->enqueue_message(MSG_LBUTTON, BROWSER_INPUT_X + 10, BROWSER_INPUT_Y + 5);
            for (const unsigned char ch : successor_url) g_app->enqueue_message(MSG_CHAR, 0, ch);
            g_app->enqueue_message(MSG_SPCHAR, 0, '\n');
        }
    }
    if (stop_on_fetch && g_app != nullptr) g_app->enqueue_message(MSG_LBUTTON, 190, 25);
    if (options.keep_running && !options.keep_running(options.user_data))
    {
        result.cancelled = true;
        return result;
    }
    result.ok = true;
    result.status_code = 200;
    result.final_url = url;
    result.content_type = "text/html";
    result.charset = response_charset;
    result.body = response_body;
    return result;
}

bool browser_decode_image(const std::string &, const std::string &, BrowserDecodedImage &, std::string &) { return false; }

extern "C" void xapi_GetCurrentUser(BrowserUserInfo *user) { std::memset(user, 0, sizeof(*user)); }
extern "C" int xapi_parseJson(const char *, xapi_JsonDocument *) { return XAPI_JSON_PARSE_SYNTAX_ERROR; }
extern "C" void xapi_freeJsonDocument(xapi_JsonDocument *) {}
extern "C" xapi_JsonValue *xapi_jsonObjectGet(const xapi_JsonValue *, const char *) { return nullptr; }
extern "C" void xj380_reset_permission_prompts() {}
extern "C" void xapi_CreateWindow(HDLE *window, XWINDOW *) { *window = 1; }
extern "C" void xapi_SetWindowTitle(HDLE, WSTR) {}
extern "C" void xapi_CloseWindow(HDLE) {}
extern "C" void xapi_SetIcon(HDLE, WSTR) {}
extern "C" void xapi_GetWindowSize(HDLE, unsigned long long *width, unsigned long long *height)
{
    *width = BROWSER_WIDTH;
    *height = BROWSER_HEIGHT;
}
extern "C" void xapi_DrawRect(HDLE target, unsigned x1, unsigned y1, unsigned x2, unsigned y2, unsigned, bool)
{
    rectangles.push_back({target, x1, y1, x2 - x1, y2 - y1});
}
extern "C" void xapi_DrawLine(HDLE, unsigned, unsigned, unsigned, unsigned, unsigned) {}
extern "C" void xapi_DrawText(HDLE, unsigned, unsigned, WSTR, unsigned, unsigned) {}
extern "C" void xapi_DrawSWText(HDLE, unsigned, unsigned, WSTR, unsigned) {}
extern "C" unsigned long long xapi_CalcTextWidth(WSTR text, unsigned)
{
    unsigned long long width = 0;
    for (const auto *p = reinterpret_cast<const unsigned char *>(text); *p; ++p)
        if ((*p & 0xc0) != 0x80) width += 8;
    return width;
}
extern "C" void xapi_WriteBufferA(HDLE target, unsigned x, unsigned y, unsigned width, unsigned height, XCOLORA *)
{
    writes.push_back({target, x, y, width, height});
}
extern "C" void xapi_ReadBufferA(HDLE, unsigned, unsigned, unsigned width, unsigned height, XCOLORA *pixels)
{
    std::fill(pixels, pixels + static_cast<std::size_t>(width) * height, XCOLORA{1, 2, 3, 255});
}
extern "C" long long xapi_BeginPaint(HDLE, unsigned, unsigned) { return 77; }
extern "C" void xapi_CancelPaint(HDLE, HDLE) {}
extern "C" void xapi_RefreshWindow(HDLE) {}
extern "C" void xapi_RefreshPartWindow(HDLE, unsigned, unsigned, unsigned, unsigned) {}
extern "C" void xapi_OutputSerial(WSTR) {}
extern "C" void xapi_Sleep(unsigned long long) { std::this_thread::yield(); }
extern "C" void SetMsgPrcor(HDLE, MsgPrcor) {}
extern "C" XImeResult xapi_ImeSetContext(const XImeContext *) { return 0; }
extern "C" XClipResult xapi_ClipboardAttach(XClipU64, XClipU32, XClipU32) { return 0; }
extern "C" XClipResult xapi_GetPasteInfo(XClipU64, XClipInfo *) { return -1; }
extern "C" XClipResult xapi_ReadPaste(XClipU64, XClipU32, void *, XClipU64) { return -1; }
extern "C" XClipResult xapi_FinishPaste(XClipU64, XClipU32) { return 0; }
extern "C" XClipResult xapi_ClipboardSetText(const char *, XClipU64) { return 0; }

static void test_scripts(BrowserApp &app)
{
    BrowserPreparedDocument comment, conditional, unicode, mixed;
    assert(app.run_script_compat("// document.write('comment');", "https://example.test/page", comment).empty());
    assert(app.run_script_compat("if(false){location.href='https://wrong.test/';}", "https://example.test/page", conditional).empty());
    assert(conditional.redirect_url.empty());
    assert(app.run_script_compat("document.write('\\u4e2d\\u6587\\ud83d\\ude00');", "https://example.test/page", unicode) == "中文😀");
    assert(app.run_script_compat("document.write('partial'); unknown();", "https://example.test/page", mixed).empty());
    assert(mixed.document_writes == 0);
    BrowserPreparedDocument redirect;
    app.run_script_compat("location.href='next';", "https://example.test/dir/page", redirect);
    assert(redirect.redirect_url == "https://example.test/dir/next");

    for (const char *inert : {
             "<html><body><!-- <script>document.write('bad');</script> --></body></html>",
             "<html><body><textarea><script>document.write('bad');</script></textarea></body></html>",
             "<html><body><template><script>location.href='https://wrong.test/';</script></template></body></html>"})
    {
        BrowserFetchResult response;
        response.ok = true;
        response.content_type = "text/html";
        response.body = inert;
        const auto prepared = app.prepare_document_html(response);
        assert(prepared.document_writes == 0 && prepared.redirect_url.empty());
    }
    const auto narrow = wrap_text_for_width("中文", 1);
    assert(narrow.size() == 2 && narrow[0] == "中" && narrow[1] == "文");
}

static void test_navigation_find_cache(BrowserApp &app)
{
    response_body = "<html><head><base href='/assets/'></head><body><p>cat cat</p>"
                    "<p style='display:none'>cat</p><div style='height:1200px'></div><p id='bottom'>cat cat</p></body></html>";
    app.navigate_to("https://example.test:8443/dir/page");
    app.load_current_url();
    assert(app.document_);
    assert(app.current_url_ == "https://example.test:8443/dir/page");
    assert(app.history_.back() == app.current_url_);
    assert(app.base_url_ == "https://example.test:8443/assets/");
    std::strcpy(app.find_input_, "cat");
    app.find_len_ = 3;
    app.update_find_matches();
    assert(app.find_match_count_ == 4);
    for (int i = 0; i < 6; ++i)
    {
        app.find_next(1);
        assert(app.find_match_index_ == i % 4);
        if (i % 4 >= 2) assert(app.scroll_y_ > 0);
    }
    const auto before_anchor = requests;
    app.navigate_to(app.current_url_ + "#bottom");
    assert(!app.load_pending_);
    assert(requests == before_anchor && app.scroll_y_ > 0);

    response_body = "<html><body>second version</body></html>";
    const auto before_reload = requests;
    app.reload_current();
    app.load_current_url();
    assert(requests == before_reload + 1);
    assert(app.page_text_.find("second version") != std::string::npos);
    assert(app.page_text_.find("cat") == std::string::npos);

    // The server supplies only an HTML meta declaration, not a transport charset.
    response_body = "<html><head><meta charset='gbk'></head><body>\xd6\xd0\xce\xc4</body></html>";
    app.navigate_to("https://example.test/chinese");
    app.load_current_url();
    assert(app.page_text_.find("中文") != std::string::npos);

    const auto published = app.current_url_;
    const auto history_count = app.history_.size();
    stop_on_fetch = true;
    g_app = &app;
    app.navigate_to("https://example.test/slow");
    app.load_current_url();
    assert(!app.loading_ && !app.load_pending_);
    assert(app.current_url_ == published && app.history_.size() == history_count);
    stop_on_fetch = false;
    g_app = nullptr;
}

static void test_clip(BrowserApp &app)
{
    app.container_.set_viewport(app.content_width(), app.content_height());
    // Reproduce the production draw clip setup, then call the actual callbacks.
    const litehtml::position clip(app.content_x(), app.content_y(), app.content_width(), app.content_height());
    app.container_.begin_draw(clip);
    rectangles.clear();
    app.container_.fill_rect(1, litehtml::position(20, 650, 100, 20), 0xffffffff);
    assert(rectangles.size() == 1 && rectangles.back().y == 650);
    app.container_.end_draw();
    app.container_.begin_draw(litehtml::position(10, 10, 30, 30));
    litehtml::font_description description;
    description.size = 16;
    const auto font = app.container_.create_font(description, nullptr, nullptr);
    writes.clear();
    app.container_.draw_text(1, "long text", font, {}, litehtml::position(-5, 15, 100, 20));
    assert(!writes.empty());
    for (const auto &write : writes)
        assert(write.target == 1 && write.x >= 10 && write.y >= 10 && write.x + write.width <= 40 && write.y + write.height <= 40);
    app.container_.delete_font(font);
    app.container_.end_draw();
}

static void test_load_rollback(BrowserApp &app)
{
    g_app = &app;
    response_body = "<html><body><p>cat cat cat cat</p><div style='height:1000px'></div></body></html>";
    app.navigate_to("https://example.test/committed");
    app.load_current_url();
    std::strcpy(app.find_input_, "cat");
    app.find_len_ = 3;
    app.update_find_matches();
    app.find_next(1);
    // The old match count is nonzero while its vector is in LoadScope. Find
    // events pumped during fetch must not index the moved-from vector or DOM.
    fetch_action = FetchAction::FindNext;
    action_url = "https://example.test/find-during-load";
    app.navigate_to(action_url);
    app.load_current_url();
    assert(app.document_ && app.find_match_count_ == 4);

    for (const auto action : {FetchAction::Stop, FetchAction::Supersede, FetchAction::Throw})
    {
        // Start each abort case from a complete stable document.
        fetch_action = FetchAction::None;
        response_body = "<html><body>stable document</body></html>";
        app.navigate_to("https://example.test/stable");
        app.load_current_url();
        const auto old_document = app.document_;
        const auto old_address = app.current_url_;
        const auto old_text = app.page_text_;
        const auto old_history = app.history_;
        response_body = "<html><head><link rel='stylesheet' href='abort-style.css'></head><body>candidate</body></html>";
        fetch_action = action;
        action_url = "https://example.test/abort-style.css";
        app.navigate_to("https://example.test/candidate");
        app.load_current_url();
        assert(app.document_ == old_document && app.current_url_ == old_address);
        assert(app.page_text_ == old_text && app.history_ == old_history);
        assert(!app.loading_ && browser_parser_live_allocations() == 0);
        if (action == FetchAction::Supersede)
        {
            assert(app.load_pending_ && app.pending_url_ == successor_url);
            response_body = "<html><body>successor document</body></html>";
            app.load_current_url();
            assert(app.current_url_ == successor_url && app.page_text_.find("successor") != std::string::npos);
        }
        else assert(!app.load_pending_);
    }
    g_app = nullptr;
}

static void test_event_queue(BrowserApp &app)
{
    BrowserEventQueue queue;
    std::thread writer([&queue]() {
        for (unsigned i = 0; i < 10000; ++i)
            while (!queue.push({MSG_CHAR, i, 'a'})) std::this_thread::yield();
    });
    for (unsigned i = 0; i < 10000; ++i)
    {
        BrowserEvent event;
        while (!queue.pop(event)) std::this_thread::yield();
        assert(event.type == MSG_CHAR && event.high == i && event.low == 'a');
    }
    writer.join();
    app.focus_find(true);
    std::strcpy(app.find_input_, "");
    app.find_len_ = app.find_cursor_ = app.find_anchor_ = 0;
    std::thread producer([&app]() {
        for (unsigned i = 0; i < 100; ++i) app.enqueue_message(MSG_CHAR, 0, 'x');
    });
    producer.join();
    // No application state changes on the producer/message thread.
    assert(app.find_len_ == 0);
    app.drain_messages();
    assert(app.find_len_ == 100);
}

int main()
{
    BrowserApp app;
    app.window_ = 1;
    test_scripts(app);
    test_navigation_find_cache(app);
    test_load_rollback(app);
    test_clip(app);
    test_event_queue(app);
    assert(browser_parser_live_allocations() == 0);
}
