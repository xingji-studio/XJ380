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
#include <chrono>
#include <map>

// Only access control changes in the harness; every tested implementation is
// compiled directly from the production source, including the real renderer.
#define private public
#include "../user/browser/browser_app.cpp"
#undef private

static std::string response_body = "<html><body>first version</body></html>";
static std::string response_charset;
static unsigned requests;
static bool stop_on_fetch;
static std::map<std::string, BrowserFetchResult> routed_responses;
static std::vector<std::string> request_urls;
enum class FetchAction { None, FindNext, Supersede, Stop, Throw };
static FetchAction fetch_action;
static std::string action_url;
static const std::string successor_url = "https://example.test/successor";
struct DrawCall { HDLE target; unsigned x, y, width, height; };
static std::vector<DrawCall> rectangles, writes;
static XImeContext last_ime {};
static unsigned int text_measurements = 0, marker_draws = 0;

BrowserFetchResult browser_fetch_url(const std::string &url, const BrowserFetchOptions &options)
{
    ++requests;
    request_urls.push_back(url);
    BrowserFetchResult result;
    if (fetch_action != FetchAction::None && url == action_url && g_app != nullptr)
    {
        const auto action = fetch_action;
        fetch_action = FetchAction::None;
        if (action == FetchAction::Throw) throw std::runtime_error("injected resource failure");
        if (action == FetchAction::Stop) g_app->enqueue_message(MSG_LBUTTON, g_app->chrome_layout().reload.x + 16, g_app->chrome_layout().reload.y + 16);
        if (action == FetchAction::FindNext)
        {
            g_app->enqueue_message(MSG_LBUTTON, g_app->chrome_layout().find_next.x + 14, g_app->chrome_layout().find_next.y + 16);
            g_app->enqueue_message(MSG_SPCHAR, 0, BROWSER_KEY_F3);
        }
        if (action == FetchAction::Supersede)
        {
            g_app->enqueue_message(MSG_LBUTTON, g_app->chrome_layout().address_text.x + 10, g_app->chrome_layout().address_text.y + 5);
            for (const unsigned char ch : successor_url) g_app->enqueue_message(MSG_CHAR, 0, ch);
            g_app->enqueue_message(MSG_SPCHAR, 0, '\n');
        }
    }
    if (stop_on_fetch && g_app != nullptr) g_app->enqueue_message(MSG_LBUTTON, g_app->chrome_layout().reload.x + 16, g_app->chrome_layout().reload.y + 16);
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
    if (routed_responses.count(url)) return routed_responses.at(url);
    return result;
}

struct BrowserFetchTask::Impl
{
    std::string url;
    BrowserFetchOptions options;
    BrowserFetchResult response;
    unsigned polls = 0;
    bool finished = false, started = false;
};
BrowserFetchTask::BrowserFetchTask(const std::string &url, const BrowserFetchOptions &options) : impl_(new Impl)
{
    impl_->url = url;
    impl_->options = options;
}
BrowserFetchTask::~BrowserFetchTask() = default;
bool BrowserFetchTask::poll(bool allow_start)
{
    if (impl_->finished) return true;
    if (!allow_start && !impl_->started) return false;
    impl_->started = true;
    if (impl_->url.find("slow-image") != std::string::npos && ++impl_->polls < 5) return false;
    impl_->response = browser_fetch_url(impl_->url, impl_->options);
    impl_->finished = true;
    return true;
}
bool BrowserFetchTask::active() const { return impl_->started && !impl_->finished; }
bool BrowserFetchTask::done() const { return impl_->finished; }
void BrowserFetchTask::cancel() { impl_->finished = true; impl_->response.cancelled = true; }
const BrowserFetchResult &BrowserFetchTask::result() const { return impl_->response; }
BrowserFetchResult BrowserFetchTask::take_result() { return std::move(impl_->response); }

bool browser_decode_image(const std::string &data, const std::string &, BrowserDecodedImage &image, std::string &)
{
    if (data != "image-fixture") return false;
    image.width = 32; image.height = 64;
    image.pixels.assign(32 * 64, XCOLORA{255, 255, 255, 255});
    return true;
}

extern "C" unsigned long long browser_http_now_ms()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}
extern "C" void browser_http_close_idle() {}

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
extern "C" void xapi_DrawText(HDLE, unsigned, unsigned, WSTR text, unsigned, unsigned)
{
    if (std::strstr(text, "marker")) ++marker_draws;
}
extern "C" void xapi_DrawSWText(HDLE, unsigned, unsigned, WSTR, unsigned) {}
extern "C" unsigned long long xapi_CalcTextWidth(WSTR text, unsigned)
{
    ++text_measurements;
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
extern "C" XImeResult xapi_ImeSetContext(const XImeContext *context) { last_ime = *context; return 0; }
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

static void test_stop_after_page_load(BrowserApp &app)
{
    g_app = &app;
    response_body = "<html><body>committed page</body></html>";
    app.navigate_to("https://example.test/after-load");
    app.load_current_url();
    assert(!app.loading_ && !app.load_pending_);
    const auto document = app.document_;
    stop_on_fetch = true;
    const auto stopped = app.fetch_resource("https://example.test/lazy-image.svg");
    stop_on_fetch = false;
    assert(stopped.cancelled && app.cancelled_ && app.active_fetches_ == 0);
    assert(app.document_ == document && !app.command_enabled(BrowserCommand::Stop));
    const unsigned int before = requests;
    // Rendering the remainder of the stopped page must not start more requests.
    assert(app.fetch_resource("https://example.test/another-image.svg").cancelled);
    assert(requests == before);
    app.navigate_to("https://example.test/after-stop");
    app.load_current_url();
    assert(!app.cancelled_ && app.document_ && app.current_url_ == "https://example.test/after-stop");
    g_app = nullptr;
}

static BrowserFetchResult fixture_response(const std::string &url, const std::string &type, const std::string &body)
{
    BrowserFetchResult result;
    result.ok = true; result.status_code = 200; result.final_url = url;
    result.content_type = type; result.body = body;
    return result;
}

static void settle_resources(BrowserApp &app)
{
    for (unsigned int i = 0; i < 80 && app.resources_pending(); ++i)
    {
        app.drain_messages();
        app.pump_resources();
        if (app.need_redraw_) app.render();
    }
    assert(!app.resources_pending());
}

static void test_progressive_resources(BrowserApp &app)
{
    const std::string origin = "https://progress.test";
    g_app = &app;
    routed_responses.clear(); request_urls.clear();
    response_body = "<html><head><link rel='stylesheet' href='/critical.css'>"
                    "<script type='module' src='/unsupported.js'></script>"
                    "<script defer src='/deferred.js'></script></head><body><p>first screen</p>"
                    "<img src='/slow-image.png' width='32' height='64'></body></html>";
    routed_responses[origin + "/critical.css"] = fixture_response(origin + "/critical.css", "text/css", "p{color:red}");
    routed_responses[origin + "/deferred.js"] = fixture_response(origin + "/deferred.js", "text/javascript",
        "document.write('<p>deferred literal</p>');");
    routed_responses[origin + "/slow-image.png"] = fixture_response(origin + "/slow-image.png", "image/png", "image-fixture");
    app.navigate_to(origin + "/page");
    app.load_current_url();
    assert(app.document_ && app.page_text_.find("first screen") != std::string::npos);
    assert(app.page_text_.find("deferred literal") == std::string::npos);
    assert(app.image_cache_.empty() || !app.find_cached_image(origin + "/slow-image.png"));
    assert(std::find(request_urls.begin(), request_urls.end(), origin + "/slow-image.png") == request_urls.end());
    assert(std::find(request_urls.begin(), request_urls.end(), origin + "/unsupported.js") == request_urls.end());
    assert(app.command_enabled(BrowserCommand::Stop));
    app.render(); // Initial paint is complete before the slow image request.
    settle_resources(app);
    assert(app.page_text_.find("deferred literal") != std::string::npos);
    const auto *image = app.find_cached_image(origin + "/slow-image.png");
    assert(image && !image->failed && image->image.width == 32 && image->image.height == 64);
    assert(!app.command_enabled(BrowserCommand::Stop));

    // An explicit fresh resource can be reused by another navigation, while a
    // manual reload still requests new bytes.
    auto cached = fixture_response(origin + "/cached.css", "text/css", "p{color:blue}");
    cached.cache_control = "public, max-age=300";
    cached.cache_age = 301;
    assert(resource_expiration(cached) == 0);
    cached.cache_age = 0;
    cached.cache_vary_star = true;
    assert(resource_expiration(cached) == 0);
    cached.cache_vary_star = false;
    app.store_cached_resource(origin + "/cached.css", cached);
    response_body = "<html><head><link rel='stylesheet' href='/cached.css'></head><body>cached page</body></html>";
    const auto before = request_urls.size();
    app.navigate_to(origin + "/next"); app.load_current_url(); settle_resources(app);
    assert(std::find(request_urls.begin() + before, request_urls.end(), origin + "/cached.css") == request_urls.end());
    app.reload_current(); app.load_current_url(); settle_resources(app);
    assert(std::find(request_urls.begin() + before, request_urls.end(), origin + "/cached.css") != request_urls.end());

    response_body = "<html><body>stop target<img src='/slow-image-two.png'></body></html>";
    app.navigate_to(origin + "/stop"); app.load_current_url(); app.render();
    assert(app.resources_pending());
    app.pump_resources(); // Start a real queue task before stopping.
    app.stop_loading();
    const auto stopped_requests = requests;
    for (unsigned int i = 0; i < 8; ++i) app.pump_resources();
    assert(requests == stopped_requests && !app.resources_pending());
    routed_responses.clear();
    g_app = nullptr;
}

static void test_cache_bounds()
{
    BrowserApp app;
    const std::size_t mib = 1024 * 1024;
    auto response = fixture_response("https://cache.test/a", "text/plain", std::string(4 * mib, 'a'));
    app.store_cached_resource("https://cache.test/a", response);
    response.body.assign(8 * mib, 'b');
    app.store_cached_resource("https://cache.test/b", response);
    response.body.assign(4 * mib, 'c');
    app.store_cached_resource("https://cache.test/c", response);
    response.body.assign(8 * mib, 'd');
    app.store_cached_resource("https://cache.test/a", response);
    std::size_t bytes = 0;
    for (const auto &entry : app.resource_cache_) bytes += entry.result.body.size();
    assert(bytes == 12 * mib && app.resource_cache_.size() == 2);
    // Replacing an entry is also valid when the source is the cache itself.
    app.store_cached_resource(app.resource_cache_.back().url, app.resource_cache_.back().result);
    response.body.assign(17 * mib, 'e');
    app.store_cached_resource("https://cache.test/a", response);
    assert(app.resource_cache_.size() == 1 && app.resource_cache_.front().url == "https://cache.test/c");

    response.body.clear(); response.status_code = 404;
    for (unsigned int i = 0; i < 130; ++i)
    {
        ++app.navigation_serial_;
        app.decode_image_resource("https://cache.test/missing-" + std::to_string(i), response);
    }
    assert(app.image_cache_.size() == 64 && app.image_sizes_.size() == 128);
}

static void test_modern_chrome()
{
    BrowserApp app;
    app.window_ = 1;
    const auto before = requests;
    app.render();
    assert(app.content_y() == 56 && !app.find_visible_ && app.input_len_ == 0 && requests == before);
    response_body = "<html><body><p>needle marker needle marker</p><div style='height:1000px'></div></body></html>";
    const std::string url = "https://modern.test/page";
    app.navigate_to(url); app.load_current_url();
    const auto document = app.document_;
    assert(document && app.page_secure_ && !app.page_failed_);
    assert(app.handle_scrollbar_click(app.scrollbar_x() + 6, app.window_height_ - 1));
    assert(app.scroll_y_ == app.scroll_content_height() - app.content_height());
    assert(app.handle_scrollbar_click(app.scrollbar_x() + 6, app.content_y()));
    assert(app.scroll_y_ == 0);
    const auto search = app.chrome_layout().search;
    app.process_pointer_click(search.x + 16, search.y + 16);
    assert(app.find_visible_ && app.input_mode_ == BrowserInputMode::Find);
    std::strcpy(app.find_input_, "needle");
    app.find_len_ = app.find_cursor_ = app.find_anchor_ = 6;
    app.update_find_matches();
    app.update_ime_context();
    assert(last_ime.control == 2 && last_ime.caret_x < app.chrome_layout().find_text.right());
    const auto next = app.chrome_layout().find_next;
    assert(app.command_at(next.x + 12, next.y + 12) == BrowserCommand::FindNext);
    app.process_pointer_click(next.x + 12, next.y + 12);
    assert(app.find_match_index_ == 0);
    app.execute_command(BrowserCommand::Menu);
    assert(!app.find_visible_ && app.popup_ == BrowserPopup::Menu);
    assert(last_ime.flags == 0);
    app.invalidate_all(); app.render();
    assert(app.chrome_canvas_.area() == app.chrome_layout().popup);
    const auto text = app.page_text_;
    marker_draws = 0;
    app.execute_command(BrowserCommand::ToggleTheme);
    app.render();
    assert(app.dark_theme_ && app.document_ == document && app.page_text_ == text && marker_draws == 0);
    app.focus_url(true);
    app.handle_message(MSG_KEYDOWN, 0, BROWSER_KEY_HOME);
    assert(app.input_cursor_ == 0 && app.input_anchor_ == 0);
    app.update_ime_context();
    assert(last_ime.control == 1 && last_ime.caret_x == app.chrome_layout().address_text.x + 3);
    app.execute_command(BrowserCommand::FocusFind);
    app.handle_message(MSG_SPCHAR, 0, 128);
    assert(!app.find_visible_ && app.input_mode_ == BrowserInputMode::None && last_ime.flags == 0);

    BrowserFetchResult failure;
    failure.error_code = -104; failure.attempts = 3; failure.error = "reset by peer";
    routed_responses["https://modern.test/failure"] = failure;
    app.navigate_to("https://modern.test/failure"); app.load_current_url(); app.render();
    assert(app.page_failed_ && !app.page_secure_ && app.failure_attempts_ == 3 && !app.failure_details_open_);
    app.execute_command(BrowserCommand::ErrorDetails);
    assert(app.failure_details_open_);
    app.execute_command(BrowserCommand::Back);
    app.load_current_url();
    assert(!app.page_failed_ && app.current_url_ == url && app.document_);
    app.update_retry_status(failure, {BrowserRetryStatus::Phase::Waiting, 2, 3, 2000});
    assert(app.notice_visible() && app.network_notice_.find("2/3") != std::string::npos);
    assert(app.notice_painted_ && app.notice_backdrop_.valid);
    const auto banner = app.chrome_layout().banner;
    app.network_notice_.clear();
    marker_draws = 0;
    writes.clear();
    app.invalidate_header();
    assert(app.continue_fetch());
    assert(!app.notice_painted_ && !app.notice_backdrop_.valid && marker_draws == 0);
    assert(std::any_of(writes.begin(), writes.end(), [banner](const auto &write) {
        return write.x == static_cast<unsigned>(banner.x) && write.y == static_cast<unsigned>(banner.y) &&
               write.width == static_cast<unsigned>(banner.w) && write.height == static_cast<unsigned>(banner.h);
    }));
    app.update_retry_status(failure, {BrowserRetryStatus::Phase::Waiting, 2, 3, 2000});
    app.execute_command(BrowserCommand::DismissNotice); app.render();
    assert(!app.notice_visible());
    app.update_retry_status(failure, {BrowserRetryStatus::Phase::Waiting, 2, 3, 1000});
    assert(!app.notice_visible());
    app.execute_command(BrowserCommand::Menu); app.render();
    assert(app.chrome_backdrop_.valid);
    app.navigate_to("https://queued.test/page");
    assert(!app.chrome_backdrop_.valid && app.page_host() == "queued.test" && last_ime.flags == 0);
    routed_responses.clear();

    BrowserApp resized;
    resized.window_ = 1;
    for (const auto size : {std::pair<int, int>{1, 1}, {120, 48}, {320, 240}, {640, 480}, {1024, 720}})
    {
        resized.handle_message(MSG_RESIZE, size.first, size.second);
        writes.clear(); rectangles.clear();
        resized.render();
        for (const auto &write : writes)
            assert(write.x + write.width <= static_cast<unsigned>(size.first) &&
                   write.y + write.height <= static_cast<unsigned>(size.second));
        for (const auto &rect : rectangles)
            assert(rect.x + rect.width < static_cast<unsigned>(size.first) &&
                   rect.y + rect.height < static_cast<unsigned>(size.second));
    }
    std::string address = "https://modern.test/";
    for (unsigned int i = 0; i < 800; ++i) address += "中文";
    text_measurements = 0;
    const auto view = browser_ui::input_view(address.c_str(), address.size(), address.size(), 200);
    assert(text_measurements < 64);
    assert(!view.text.empty() && view.first > 0 && view.caret <= 200);
    assert(ime_utf8_valid(view.text.c_str(), view.text.size() + 1));
}

int main()
{
    BrowserApp app;
    app.window_ = 1;
    test_scripts(app);
    test_navigation_find_cache(app);
    test_load_rollback(app);
    test_stop_after_page_load(app);
    test_progressive_resources(app);
    test_cache_bounds();
    test_clip(app);
    test_event_queue(app);
    test_modern_chrome();
    assert(browser_parser_live_allocations() == 0);
}
