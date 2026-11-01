// Real browser implementation and real XAPI, loaded only into a cloned image.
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
#include <memory>
#include <string>
#include <vector>

#define BROWSER_APP_TESTING
#define private public
#include "../user/browser/browser_app.cpp"
#undef private

#ifndef BROWSER_PROBE_PORT
#error BROWSER_PROBE_PORT is required
#endif

namespace
{
unsigned int failures;

void check(const char *name, bool ok)
{
    char message[220];
    std::snprintf(message, sizeof(message), "BROWSER_RUNTIME %s %s\n", ok ? "PASS" : "FAIL", name);
    xapi_OutputSerial(message);
    if (!ok) ++failures;
}

std::string origin()
{
    return "http://10.0.2.2:" + std::to_string(BROWSER_PROBE_PORT);
}

__attribute__((noinline)) void throw_runtime_probe()
{
    throw 42;
}

void snapshot(BrowserApp &app, const char *name)
{
    app.invalidate_all();
    app.render();
    char message[128];
    std::snprintf(message, sizeof(message), "BROWSER_RUNTIME SNAPSHOT %s\n", name);
    xapi_OutputSerial(message);
    // Give the host monitor enough time to capture this exact rendered state.
    for (unsigned int i = 0; i < 30; ++i) xapi_Sleep(100);
}

void load(BrowserApp &app, const std::string &url)
{
    app.navigate_to(url);
    if (app.load_pending_) app.load_current_url();
    app.drain_messages();
    if (app.need_redraw_) app.render();
}

int probe()
{
    bool caught = false;
    try { throw_runtime_probe(); }
    catch (int value) { caught = value == 42; }
    check("cxx-exception-unwind", caught);
    BrowserDecodedImage guarded;
    std::string decode_error;
    const unsigned long long image_started = browser_http_now_ms();
    const bool huge_svg = browser_decode_image(
        "<svg width='10' height='10'><rect width='5' height='5' transform='rotate(1e20)'/></svg>",
        "image/svg+xml", guarded, decode_error);
    check("svg-huge-angle-bounded", browser_http_now_ms() - image_started < 3000 && (!huge_svg || !guarded.empty()));
    check("malformed-image-rejected", !browser_decode_image("not an image", "image/png", guarded, decode_error));
    BrowserApp app;
    app.initialize_window();
    check("real-window-created", app.window_ != 0);
    bool network_ready = false;
    for (unsigned int attempt = 0; attempt < 40 && !network_ready; ++attempt)
    {
        BrowserFetchResult response = browser_fetch_url(origin() + "/ready");
        network_ready = response.ok;
        if (!network_ready) xapi_Sleep(250);
    }
    check("network-ready", network_ready);
    if (!network_ready) return 1;

    load(app, origin() + "/redirect");
    check("redirect-final-port-query", app.current_url_ == origin() + "/page?via=redirect");
    check("html-document-and-visible-text", app.document_ && app.page_text_.find("Browser regression") != std::string::npos);
    check("relative-base-url", app.base_url_ == origin() + "/assets/");
    check("base-does-not-replace-history", !app.history_.empty() && app.history_.back() == app.current_url_);
    check("external-css-fetched", app.find_cached_resource(origin() + "/assets/style.css") != nullptr);
    check("svg-image-decoded", !app.image_cache_.empty() && app.image_cache_.front().image.width == 16);
    check("parser-released-after-render", browser_parser_live_allocations() == 0);
    check("reload-version-one", app.page_text_.find("version-1") != std::string::npos);
    snapshot(app, "page-top");

    std::vector<XCOLORA> outside_before(64 * 8), outside_after(outside_before.size());
    std::vector<XCOLORA> inside_before(64 * 20), inside_after(inside_before.size());
    const unsigned int clip_x = static_cast<unsigned int>(app.content_x() + 30);
    const unsigned int clip_y = static_cast<unsigned int>(app.content_y());
    xapi_ReadBufferA(app.window_, clip_x, clip_y - 8, 64, 8, outside_before.data());
    xapi_ReadBufferA(app.window_, clip_x, clip_y, 64, 20, inside_before.data());
    litehtml::font_description font_description;
    font_description.size = 16;
    litehtml::font_metrics font_metrics;
    const auto font = app.container_.create_font(font_description, nullptr, &font_metrics);
    app.container_.begin_draw(litehtml::position(app.content_x(), app.content_y(), app.content_width(), app.content_height()));
    app.container_.draw_text(app.window_, "MMMM", font, litehtml::web_color(255, 0, 0),
                             litehtml::position(clip_x, clip_y - 8, 64, 20));
    app.container_.end_draw();
    app.container_.delete_font(font);
    xapi_ReadBufferA(app.window_, clip_x, clip_y - 8, 64, 8, outside_after.data());
    xapi_ReadBufferA(app.window_, clip_x, clip_y, 64, 20, inside_after.data());
    check("text-clips-outside-pixels", !std::memcmp(outside_before.data(), outside_after.data(), outside_before.size() * sizeof(XCOLORA)));
    check("text-draws-visible-fragment", std::memcmp(inside_before.data(), inside_after.data(), inside_before.size() * sizeof(XCOLORA)) != 0);
    app.invalidate_content();
    app.render();

    std::strcpy(app.find_input_, "needle");
    app.find_len_ = 6;
    app.update_find_matches();
    check("find-four-matches", app.find_match_count_ == 4);
    bool traversal = true;
    for (int i = 0; i < 5; ++i)
    {
        app.find_next(1);
        traversal = traversal && app.find_match_index_ == i % 4;
    }
    check("find-traversal-wraps", traversal);
    app.find_next(-1);
    check("find-scrolls-html", app.find_match_index_ == 3 && app.scroll_y_ > 0);

    app.reload_current();
    app.load_current_url();
    check("reload-requests-new-content", app.page_text_.find("version-2") != std::string::npos);
    check("reload-keeps-page-address", app.current_url_ == origin() + "/page?via=redirect");
    app.navigate_to(app.current_url_ + "#tail");
    check("fragment-local-navigation", !app.load_pending_ && app.scroll_y_ > 0);
    app.scroll_y_ = std::max(0, app.scroll_content_height() - app.content_height());
    app.invalidate_content();
    app.render();
    XCOLORA pixel {};
    xapi_ReadBufferA(app.window_, app.content_x() + 30, app.content_y() + app.content_height() - 15, 1, 1, &pixel);
    check("bottom-content-not-clipped", pixel.Red == 0 && pixel.Green == 170 && pixel.Blue == 68);
    snapshot(app, "page-bottom");

    load(app, origin() + "?query=one#fragment");
    check("root-query-host-parsed", app.document_ && app.page_text_.find("root query") != std::string::npos);
    load(app, origin() + "/truncated");
    check("truncated-response-rejected", !app.document_ && app.page_text_.empty());

    // Exercise the actual toolbar command and native cancellation while the
    // local peer has started a response but is withholding its remaining body.
    app.loading_ = true;
    app.cancelled_ = false;
    app.loading_serial_ = app.navigation_serial_;
    struct CancelContext { BrowserApp *app; unsigned long long started; bool injected; }
        cancel_context {&app, browser_http_now_ms(), false};
    BrowserFetchOptions options;
    options.user_data = &cancel_context;
    options.keep_running = [](void *value) {
        auto &context = *static_cast<CancelContext *>(value);
        if (!context.injected && browser_http_now_ms() - context.started >= 200)
        {
            context.injected = true;
            context.app->enqueue_message(MSG_LBUTTON, 190, 25);
        }
        return context.app->continue_fetch();
    };
    const unsigned long long before_cancel = browser_http_now_ms();
    BrowserFetchResult cancelled = browser_fetch_url(origin() + "/slow", options);
    check("stop-cancels-native-request", cancelled.cancelled && app.cancelled_);
    check("stop-finishes-promptly", browser_http_now_ms() - before_cancel < 5000);
    app.loading_ = false;
    app.cancelled_ = false;

    bool parser_clean = true;
    for (unsigned int i = 0; i < 20; ++i)
    {
        load(app, "data:text/html,<html><body><p>repeated parse</p><table><tr><td>cell</td></tr></table></body></html>");
        parser_clean = parser_clean && app.document_ && browser_parser_live_allocations() == 0;
    }
    check("twenty-navigation-parser-baseline", parser_clean);
    load(app, origin() + "/page");
    check("navigation-after-cancel", app.document_ && app.page_text_.find("Browser regression") != std::string::npos);
    snapshot(app, "final-page");
    g_app = nullptr;
    xapi_CloseWindow(app.window_);
    return failures ? 1 : 0;
}
} // namespace

extern "C" int browser_runtime_probe(int, char **, char **) asm("_Z4mainiPPcS0_");
extern "C" int browser_runtime_probe(int, char **, char **)
{
    try
    {
        probe();
    }
    catch (const std::exception &error)
    {
        ++failures;
        xapi_OutputSerial(const_cast<char *>(error.what()));
    }
    catch (...)
    {
        ++failures;
        xapi_OutputSerial(const_cast<char *>("BROWSER_RUNTIME unknown exception\n"));
    }
    char message[128];
    std::snprintf(message, sizeof(message), "BROWSER_RUNTIME COMPLETE failures=%u\n", failures);
    xapi_OutputSerial(message);
    return failures ? 1 : 0;
}
