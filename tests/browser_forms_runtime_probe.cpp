// Drive production controls, layout, XAPI clipboard/IME and HTTP in a cloned image.
#include "browser_fetch.h"
#include "browser_http_bridge.h"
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
#include <map>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

#define BROWSER_APP_TESTING
#define private public
#include "../user/browser/browser_app.cpp"
#undef private

#ifndef BROWSER_FORMS_PORT
#error BROWSER_FORMS_PORT is required
#endif

static XImeContext last_form_ime {};
extern "C" unsigned long long xapi_UserLogin(char *username, char *password);
extern "C" XImeResult __real_xapi_ImeSetContext(const XImeContext *context);
extern "C" XImeResult __wrap_xapi_ImeSetContext(const XImeContext *context)
{
    if (context != nullptr) last_form_ime = *context;
    return __real_xapi_ImeSetContext(context);
}

namespace
{
unsigned int failures;
const std::string query = "星际工作室 +&";

void check(const char *name, bool ok)
{
    char message[240];
    std::snprintf(message, sizeof(message), "BROWSER_FORMS %s %s\n", ok ? "PASS" : "FAIL", name);
    xapi_OutputSerial(message);
    if (!ok) ++failures;
}

std::string origin()
{
    return "http://10.0.2.2:" + std::to_string(BROWSER_FORMS_PORT);
}

void tick(BrowserApp &app)
{
    app.drain_messages();
    if (app.load_pending_) app.load_current_url();
    app.pump_resources();
    if (app.need_redraw_) app.render();
    xapi_Sleep(1);
}

void settle(BrowserApp &app)
{
    const auto begin = browser_http_now_ms();
    while ((app.load_pending_ || app.resources_pending()) && browser_http_now_ms() - begin < 15000) tick(app);
    app.drain_messages();
    if (app.need_redraw_) app.render();
    check("navigation-settled", !app.loading_ && !app.load_pending_ && !app.resources_pending());
}

void load(BrowserApp &app, const std::string &url)
{
    app.navigate_to(url);
    settle(app);
}

void snapshot(BrowserApp &app, const char *name)
{
    if (app.need_redraw_) app.render();
    char message[160];
    std::snprintf(message, sizeof(message), "BROWSER_FORMS SNAPSHOT %s\n", name);
    xapi_OutputSerial(message);
    // The host captures the composed display while the guest holds this page.
    for (unsigned int i = 0; i < 25; ++i) xapi_Sleep(100);
}

litehtml::element::ptr element(BrowserApp &app, const char *selector)
{
    return app.document_ && app.document_->root() ? app.document_->root()->select_one(selector) : nullptr;
}

std::string value(BrowserApp &app, const char *selector = "#kw")
{
    const auto control = element(app, selector);
    return control ? control->get_attr("value", "") : std::string();
}

bool click_element(BrowserApp &app, const litehtml::element::ptr &control)
{
    if (!control) return false;
    auto box = control->get_placement();
    // Inline anchors can have no box of their own; their laid out text is the
    // actual hit target and still routes through the anchor's normal event path.
    std::vector<litehtml::element::ptr> pending(control->children().begin(), control->children().end());
    while ((box.width <= 0 || box.height <= 0) && !pending.empty())
    {
        const auto node = pending.back();
        pending.pop_back();
        box = node->get_placement();
        pending.insert(pending.end(), node->children().begin(), node->children().end());
    }
    if (box.width <= 0 || box.height <= 0) { check("control-has-visible-layout", false); return false; }
    if (box.y < app.scroll_y_ || box.bottom() >= app.scroll_y_ + app.content_height())
    {
        app.scroll_y_ = std::max(0, static_cast<int>(box.y) - 20);
        app.clamp_scroll();
        app.invalidate_content();
        app.render();
    }
    const int x = app.content_x() + static_cast<int>(box.x + std::min(12.0f, box.width / 2));
    const int y = app.content_y() + static_cast<int>(box.y + box.height / 2) - app.scroll_y_;
    app.enqueue_message(MSG_MOVE, x, y);
    app.enqueue_message(MSG_LBUTTON, x, y);
    app.drain_messages();
    return true;
}

bool click(BrowserApp &app, const char *selector)
{
    const auto control = element(app, selector);
    if (!control) { check(selector, false); return false; }
    return click_element(app, control);
}

void type_utf8(BrowserApp &app, const std::string &text)
{
    for (std::size_t offset = 0; offset < text.size();)
    {
        const auto bytes = ime_utf8_scalar_bytes(text.data() + offset, text.size() - offset);
        if (!bytes) { check("test-input-is-valid-utf8", false); return; }
        unsigned long long packed = 0;
        std::memcpy(&packed, text.data() + offset, bytes);
        // Identical packed UTF-8 character message used for committed IME text.
        app.enqueue_message(MSG_CHAR, 0, packed);
        offset += bytes;
    }
    app.drain_messages();
}

void select_all(BrowserApp &app)
{
    app.enqueue_message(MSG_KEYDOWN, 0, BROWSER_KEY_HOME);
    app.enqueue_message(MSG_KEYDOWN, 0, BROWSER_KEY_SHIFT);
    app.enqueue_message(MSG_KEYDOWN, 0, BROWSER_KEY_END);
    app.enqueue_message(MSG_KEYUP, 0, BROWSER_KEY_SHIFT);
    app.drain_messages();
}

void edit_and_paste(BrowserApp &app)
{
    click(app, "#kw");
    const auto box = element(app, "#kw")->get_placement();
    check("page-input-registers-native-ime", last_form_ime.window == app.window_ &&
          last_form_ime.control > 2 && (last_form_ime.flags & XIME_CONTEXT_ENABLED) &&
          last_form_ime.caret_x >= box.x && last_form_ime.caret_x < box.right() &&
          last_form_ime.caret_y >= app.content_y() && last_form_ime.caret_y < app.window_height_);
    type_utf8(app, "星际测试");
    check("chinese-commit-to-page-input", value(app) == "星际测试");
    app.enqueue_message(MSG_SPCHAR, 0, '\b');
    app.drain_messages();
    check("backspace-removes-one-unicode-scalar", value(app) == "星际测");
    select_all(app);
    type_utf8(app, "星际工作室");
    check("shift-selection-replaces-chinese-text", value(app) == "星际工作室");

    // Exercise the kernel clipboard request and actual MSG_PASTE delivery.
    select_all(app);
    const auto revision = xapi_ClipboardSetText(query.data(), query.size());
    const auto requested = xapi_RequestPaste(app.window_, last_form_ime.control);
    char clipboard_state[240];
    std::snprintf(clipboard_state, sizeof(clipboard_state),
                  "BROWSER_FORMS CLIPBOARD revision=%lld request=%lld window=%llu control=%llu\n",
                  static_cast<long long>(revision), static_cast<long long>(requested), app.window_,
                  static_cast<unsigned long long>(last_form_ime.control));
    xapi_OutputSerial(clipboard_state);
    check("native-clipboard-paste-request", revision >= 0 && requested >= 0);
    const auto started = browser_http_now_ms();
    while (value(app) != query && browser_http_now_ms() - started < 2500) tick(app);
    check("native-paste-preserves-chinese-and-url-specials", value(app) == query);
    if (value(app) != query)
    {
        // Keep the clipboard failure above, then independently exercise the
        // remaining navigation checks through the regular character messages.
        select_all(app);
        type_utf8(app, query);
    }
    snapshot(app, "forms-input");
}

void local_probe(BrowserApp &app)
{
    bool ready = false;
    for (unsigned int attempt = 0; attempt < 60 && !ready; ++attempt)
    {
        const auto response = browser_fetch_url(origin() + "/ready");
        ready = response.ok;
        if (!ready) xapi_Sleep(250);
    }
    check("network-ready", ready);
    if (!ready) return;
    load(app, origin() + "/");
    check("search-form-visible", bool(element(app, "#kw")) && bool(element(app, "#su")));
    if (!element(app, "#kw")) return;
    edit_and_paste(app);

    app.enqueue_message(MSG_SPCHAR, 0, '\n');
    app.drain_messages();
    check("enter-submits-get-navigation", app.load_pending_);
    settle(app);
    check("redirect-cookie-search-results", app.current_url_.find(origin() + "/results?") == 0 &&
          app.page_text_.find("Search results page 1") != std::string::npos && value(app) == query);
    snapshot(app, "forms-results");
    if (click(app, "#result")) settle(app);
    check("result-link-opens-article", app.current_url_ == origin() + "/article" &&
          app.page_text_.find("Article opened") != std::string::npos);
    snapshot(app, "forms-article");
    app.execute_command(BrowserCommand::Back);
    settle(app);
    check("back-restores-results-query", app.page_text_.find("Search results page 1") != std::string::npos &&
          value(app) == query);
    if (click(app, "#next")) settle(app);
    check("pagination-opens-second-results-page", app.current_url_.find("pn=10") != std::string::npos &&
          app.page_text_.find("Search results page 2") != std::string::npos && value(app) == query);
    snapshot(app, "forms-page-two");

    app.execute_command(BrowserCommand::Back);
    settle(app);
    app.execute_command(BrowserCommand::Back);
    settle(app);
    check("back-restores-edited-home-input", app.current_url_ == origin() + "/" && value(app) == query);
    if (!element(app, "#kw")) return;
    click(app, "#kw");
    select_all(app);
    type_utf8(app, "第二次搜索");
    app.enqueue_message(MSG_SPCHAR, 0, '\t');
    app.drain_messages();
    check("tab-focuses-submit-control", app.input_mode_ == BrowserInputMode::Page && !(last_form_ime.flags & XIME_CONTEXT_ENABLED));
    click(app, "#su");
    check("submit-button-queues-get", app.load_pending_);
    settle(app);
    check("second-search-completes", app.page_text_.find("Search results page 1") != std::string::npos &&
          value(app) == "第二次搜索");
    check("parser-allocations-released", browser_parser_live_allocations() == 0);
}

#ifdef BROWSER_FORMS_LIVE
void live_probe(BrowserApp &app)
{
#ifdef BROWSER_FORMS_LIVE_HTTP
    load(app, "http://www.baidu.com/");
#else
    load(app, "https://www.baidu.com/");
#endif
    char message[2048];
    if (!app.document_ || !element(app, "#kw"))
    {
        const auto *response = app.find_cached_resource(app.current_url_);
        const bool script_required = response && find_case_insensitive(response->body, "<script") != std::string::npos;
        std::snprintf(message, sizeof(message),
                      "BROWSER_FORMS LIVE %s url=%s status=%d bytes=%llu error=%lld tls=%u detail=%s\n",
                      script_required ? "script-required" : "unavailable", app.current_url_.c_str(),
                      response ? response->status_code : 0,
                      static_cast<unsigned long long>(response ? response->body.size() : 0),
                      app.failure_code_, app.failure_tls_, app.failure_detail_.c_str());
        xapi_OutputSerial(message);
        if (response && response->body.size() <= 768)
        {
            std::string diagnostic = response->body;
            for (char &ch : diagnostic) if (static_cast<unsigned char>(ch) < 32) ch = ' ';
            std::snprintf(message, sizeof(message), "BROWSER_FORMS LIVE response-body %s\n", diagnostic.c_str());
            xapi_OutputSerial(message);
        }
        snapshot(app, "baidu-unavailable");
        // Exercise the alternate URL supplied by the site's noscript markup as
        // an explicit navigation. Product HTTPS redirect policy stays intact.
        const bool alternate = response && response->body.find("http://www.baidu.com/") != std::string::npos;
        if (!alternate) return;
        xapi_OutputSerial(const_cast<char *>("BROWSER_FORMS LIVE explicit-http-alternate\n"));
        load(app, "http://www.baidu.com/");
        if (!app.document_ || !element(app, "#kw"))
        {
            xapi_OutputSerial(const_cast<char *>("BROWSER_FORMS LIVE http-alternate-unavailable\n"));
            snapshot(app, "baidu-http-unavailable");
            return;
        }
    }
    click(app, "#kw");
    select_all(app);
    type_utf8(app, "星际工作室");
    check("live-baidu-chinese-input", value(app) == "星际工作室");
    snapshot(app, "baidu-input");
    app.enqueue_message(MSG_SPCHAR, 0, '\n');
    app.drain_messages();
    check("live-baidu-get-submitted", app.load_pending_);
    settle(app);
    const auto url = app.current_url_;
    const auto text = app.page_text_;
    const bool challenge = url.find("wappass.baidu.com") != std::string::npos ||
        url.find("captcha") != std::string::npos || text.find("百度安全验证") != std::string::npos ||
        text.find("安全验证") != std::string::npos || text.find("完成验证") != std::string::npos;
    const bool results = !app.page_failed_ && app.document_ && !challenge &&
        url.find("baidu.com/s?") != std::string::npos &&
        (element(app, "#content_left") || element(app, "#page") || element(app, ".result"));
    std::snprintf(message, sizeof(message), "BROWSER_FORMS LIVE %s url=%s bytes=%llu error=%lld\n",
                  challenge ? "challenge" : results ? "results" : app.page_failed_ ? "network-failure" : "unconfirmed",
                  url.c_str(), static_cast<unsigned long long>(text.size()), app.failure_code_);
    xapi_OutputSerial(message);
    snapshot(app, challenge ? "baidu-challenge" : "baidu-response");
    if (!results) return;

    auto first_result = element(app, "#content_left h3 a");
    if (!first_result) first_result = element(app, ".result h3 a");
    if (!first_result || !click_element(app, first_result))
    {
        xapi_OutputSerial(const_cast<char *>("BROWSER_FORMS LIVE result-link-unavailable\n"));
        return;
    }
    settle(app);
    const bool opened_result = app.document_ && !app.page_failed_ && app.current_url_ != url;
    std::snprintf(message, sizeof(message), "BROWSER_FORMS LIVE result-link-%s url=%s\n",
                  opened_result ? "opened" : "failed", app.current_url_.c_str());
    xapi_OutputSerial(message);
    snapshot(app, "baidu-result-link");
    app.execute_command(BrowserCommand::Back);
    settle(app);
    if (!app.document_) return;
    litehtml::element::ptr next;
    for (const auto &anchor : app.document_->root()->select_all("a"))
    {
        std::string label;
        anchor->get_text(label);
        if (label.find("下一页") != std::string::npos && *anchor->get_attr("href", ""))
        {
            next = anchor;
            break;
        }
    }
    if (!next || !click_element(app, next))
    {
        xapi_OutputSerial(const_cast<char *>("BROWSER_FORMS LIVE pagination-unavailable\n"));
        return;
    }
    settle(app);
    const bool paged = app.document_ && !app.page_failed_ && app.current_url_ != url &&
        app.current_url_.find("baidu.com/s?") != std::string::npos;
    std::snprintf(message, sizeof(message), "BROWSER_FORMS LIVE pagination-%s url=%s\n",
                  paged ? "opened" : "failed", app.current_url_.c_str());
    xapi_OutputSerial(message);
    snapshot(app, "baidu-page-two");
    if (opened_result && paged) xapi_OutputSerial(const_cast<char *>("BROWSER_FORMS LIVE complete\n"));
}
#endif
} // namespace

extern "C" int browser_forms_probe(int, char **, char **) asm("_Z4mainiPPcS0_");
extern "C" int browser_forms_probe(int, char **, char **)
{
    try
    {
        check("authenticate-disposable-user",
              static_cast<long long>(xapi_UserLogin(const_cast<char *>("browserprobe"),
                                                   const_cast<char *>("FormsProbe123"))) == 0);
        BrowserApp app;
        app.initialize_window();
        check("native-window-created", app.window_ != 0);
        local_probe(app);
#ifdef BROWSER_FORMS_LIVE
        live_probe(app);
#endif
        g_app = nullptr;
        browser_http_close_idle();
        xapi_CloseWindow(app.window_);
    }
    catch (const std::exception &error)
    {
        ++failures;
        xapi_OutputSerial(const_cast<char *>(error.what()));
    }
    catch (...) { ++failures; }
    char message[128];
    std::snprintf(message, sizeof(message), "BROWSER_FORMS COMPLETE failures=%u\n", failures);
    xapi_OutputSerial(message);
    return failures ? 1 : 0;
}
