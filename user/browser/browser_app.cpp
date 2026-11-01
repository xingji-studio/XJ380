#include "browser_fetch.h"
#include "browser_resources.h"
#include "browser_http_bridge.h"
#include "browser_image_decode.h"
#include "browser_platform.h"
#include "browser_events.h"
#include "browser_parser_memory.h"
#include "browser_html_scripts.h"
#include "browser_url.h"
#include <litehtml.h>
#include <litehtml/url.h>
#include "../../include/xapi_json.h"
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
#include "../xapi/include/ime_utf8.h"
#include "../xapi/include/xime.h"
#include "../../include/user/settings.h"
#include "../xapi/include/xclipboard.h"

namespace
{

constexpr int BROWSER_WIDTH = 1024;
constexpr int BROWSER_HEIGHT = 720;
constexpr int BROWSER_LOOP_SLEEP_MS = 16;
constexpr int BROWSER_HEADER_HEIGHT = 102;
constexpr int BROWSER_MARGIN = 14;
constexpr int BROWSER_INPUT_X = 252;
constexpr int BROWSER_INPUT_Y = 16;
constexpr int BROWSER_INPUT_HEIGHT = 28;
constexpr int BROWSER_FIND_X = 252;
constexpr int BROWSER_FIND_Y = 52;
constexpr int BROWSER_FIND_HEIGHT = 24;
constexpr int BROWSER_SCROLLBAR_WIDTH = 14;
constexpr int BROWSER_SCROLLBAR_MIN_THUMB = 32;
constexpr int BROWSER_SCROLL_STEP = 48;
constexpr int BROWSER_TEXT_LINE_HEIGHT = 20;
constexpr unsigned char BROWSER_KEY_F3 = 139;
constexpr unsigned char BROWSER_KEY_SHIFT           = 133;
constexpr unsigned char BROWSER_KEY_HOME            = 151;
constexpr unsigned char BROWSER_KEY_LEFT            = 154;
constexpr unsigned char BROWSER_KEY_RIGHT           = 155;
constexpr unsigned char BROWSER_KEY_END             = 156;
constexpr bool BROWSER_ENABLE_LITEHTML = true;
constexpr const char *BROWSER_USER_CSS =
    "table{font-size:12px;line-height:16px;border-collapse:collapse;}"
    "td,th{font-size:12px;line-height:16px;padding:2px 4px;}";

constexpr std::uint32_t COLOR_BG = 0xe7ecefff;
constexpr std::uint32_t COLOR_PANEL = 0xfafaf9ff;
constexpr std::uint32_t COLOR_HEADER = 0x16324fff;
constexpr std::uint32_t COLOR_INPUT = 0xffffffff;
constexpr std::uint32_t COLOR_TEXT = 0x1f2933ff;
constexpr std::uint32_t COLOR_MUTED = 0xc7d2daff;
constexpr std::uint32_t COLOR_STATUS = 0xb8f2e6ff;
constexpr std::uint32_t COLOR_ERROR = 0xc1121fff;
constexpr std::uint32_t COLOR_LINK = 0x1976d2ff;
constexpr std::uint32_t COLOR_BUTTON = 0x244766ff;
constexpr std::uint32_t COLOR_BUTTON_DISABLED = 0x50667aff;
constexpr std::uint32_t COLOR_HIGHLIGHT = 0xffe08aff;

struct BrowserUserInfo
{
    char name[64];
    int  user_type;
};

extern "C" {
int           open(const char *path, int flags, ...);
void          xj380_reset_permission_prompts(void);
void          xapi_GetCurrentUser(BrowserUserInfo *user_info);
}

static int g_browser_language = XJ380_LANGUAGE_ZH_CN;

static int browser_normalize_language(int language)
{
    return language == XJ380_LANGUAGE_EN_US ? XJ380_LANGUAGE_EN_US : XJ380_LANGUAGE_ZH_CN;
}

static int browser_read_language()
{
    BrowserUserInfo user {};
    xapi_GetCurrentUser(&user);
    if (user.name[0] == '\0') {
        return XJ380_LANGUAGE_ZH_CN;
    }

    char path[256];
    std::snprintf(path, sizeof(path), "/users/%s/settings.json", user.name);

    int fd = open(path, 0);
    if (fd < 0) {
        return XJ380_LANGUAGE_ZH_CN;
    }

    int language = XJ380_LANGUAGE_ZH_CN;
    char *json_text = static_cast<char *>(std::malloc(65536));
    if (json_text != nullptr) {
        std::size_t json_length = 0;
        while (json_length < 65535) {
            int got = read(fd, json_text + json_length, 65535 - json_length);
            if (got <= 0) break;
            json_length += static_cast<std::size_t>(got);
        }
        json_text[json_length] = '\0';
        if (json_length > 0) {
            xapi_JsonDocument document{};
            if (xapi_parseJson(json_text, &document) == XAPI_JSON_PARSE_OK && document.root != nullptr &&
                document.root->type == XAPI_JSON_VALUE_OBJECT) {
                xapi_JsonValue *value = xapi_jsonObjectGet(document.root, "language");
                if (value != nullptr && value->type == XAPI_JSON_VALUE_NUMBER) {
                    language = static_cast<int>(value->as.numberValue);
                }
            }
            xapi_freeJsonDocument(&document);
        }
        std::free(json_text);
    }

    close(fd);
    return browser_normalize_language(language);
}

static char *browser_tr(const char *zh_cn, const char *en_us)
{
    return (char *)(browser_normalize_language(g_browser_language) == XJ380_LANGUAGE_EN_US ? en_us : zh_cn);
}

static std::uint32_t litehtml_color(const litehtml::web_color &color)
{
    return xj380_rgba(color.red, color.green, color.blue, color.alpha);
}

static std::string lower_copy(const std::string &value)
{
    std::string lowered = value;
    for (char &ch : lowered) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return lowered;
}

static std::string trim_copy(const std::string &value)
{
    std::size_t start = 0;
    while (start < value.size() && std::isspace(static_cast<unsigned char>(value[start])) != 0) {
        ++start;
    }

    std::size_t end = value.size();
    while (end > start && std::isspace(static_cast<unsigned char>(value[end - 1])) != 0) {
        --end;
    }

    return value.substr(start, end - start);
}

static std::string shorten_url_for_log(const std::string &url)
{
    constexpr std::size_t kMaxLogUrlBytes = 120;
    if (url.size() <= kMaxLogUrlBytes) {
        return url;
    }
    return url.substr(0, kMaxLogUrlBytes) + "...";
}

static void log_line(const std::string &text)
{
    char buffer[512];
    std::snprintf(buffer, sizeof(buffer), "browser: %s\n", text.c_str());
    xapi_OutputSerial(buffer);
}

static std::size_t find_case_insensitive(const std::string &text, const std::string &needle, std::size_t start = 0)
{
    if (needle.empty() || start >= text.size()) {
        return std::string::npos;
    }

    auto it = std::search(text.begin() + static_cast<std::ptrdiff_t>(start),
                          text.end(),
                          needle.begin(),
                          needle.end(),
                          [](char lhs, char rhs) {
                              return std::tolower(static_cast<unsigned char>(lhs)) ==
                                     std::tolower(static_cast<unsigned char>(rhs));
                          });
    if (it == text.end()) {
        return std::string::npos;
    }
    return static_cast<std::size_t>(it - text.begin());
}

static void erase_tag_block(std::string &html, const char *tag_name)
{
    const std::string open_tag = std::string("<") + tag_name;
    const std::string close_tag = std::string("</") + tag_name;

    std::size_t cursor = 0;
    while (cursor < html.size()) {
        const std::size_t open_pos = find_case_insensitive(html, open_tag, cursor);
        if (open_pos == std::string::npos) {
            break;
        }

        const std::size_t close_pos = find_case_insensitive(html, close_tag, open_pos + open_tag.size());
        if (close_pos == std::string::npos) {
            html.erase(open_pos);
            break;
        }

        const std::size_t close_end = html.find('>', close_pos);
        if (close_end == std::string::npos) {
            html.erase(open_pos);
            break;
        }

        html.erase(open_pos, close_end - open_pos + 1);
        cursor = open_pos;
    }
}

static void erase_tag_markers(std::string &html, const char *tag_name)
{
    const std::string open_tag = std::string("<") + tag_name;
    const std::string close_tag = std::string("</") + tag_name;

    std::size_t cursor = 0;
    while (cursor < html.size()) {
        const std::size_t open_pos = find_case_insensitive(html, open_tag, cursor);
        if (open_pos == std::string::npos) {
            break;
        }
        const std::size_t open_end = html.find('>', open_pos);
        if (open_end == std::string::npos) {
            break;
        }
        html.erase(open_pos, open_end - open_pos + 1);
        cursor = open_pos;
    }

    cursor = 0;
    while (cursor < html.size()) {
        const std::size_t close_pos = find_case_insensitive(html, close_tag, cursor);
        if (close_pos == std::string::npos) {
            break;
        }
        const std::size_t close_end = html.find('>', close_pos);
        if (close_end == std::string::npos) {
            break;
        }
        html.erase(close_pos, close_end - close_pos + 1);
        cursor = close_pos;
    }
}

static std::string escape_html_text(const std::string &text)
{
    std::string escaped;
    escaped.reserve(text.size());
    for (unsigned char ch : text) {
        switch (ch) {
        case '&':
            escaped += "&amp;";
            break;
        case '<':
            escaped += "&lt;";
            break;
        case '>':
            escaped += "&gt;";
            break;
        case '"':
            escaped += "&quot;";
            break;
        default:
            if (ch == '\r') {
                continue;
            }
            escaped.push_back(static_cast<char>(ch));
            break;
        }
    }
    return escaped;
}

static int hex_value(char ch)
{
    if (ch >= '0' && ch <= '9') {
        return ch - '0';
    }
    if (ch >= 'a' && ch <= 'f') {
        return ch - 'a' + 10;
    }
    if (ch >= 'A' && ch <= 'F') {
        return ch - 'A' + 10;
    }
    return -1;
}

static std::size_t skip_js_space(const std::string &text, std::size_t pos)
{
    while (pos < text.size() && std::isspace(static_cast<unsigned char>(text[pos])) != 0) {
        ++pos;
    }
    return pos;
}

static bool decode_js_string_literal(const std::string &text,
                                     std::size_t start,
                                     std::string &value,
                                     std::size_t &next)
{
    value.clear();
    if (start >= text.size()) {
        return false;
    }

    const char quote = text[start];
    if (quote != '"' && quote != '\'' && quote != '`') {
        return false;
    }

    std::size_t pos = start + 1;
    while (pos < text.size()) {
        const char ch = text[pos++];
        if (ch == quote) {
            next = pos;
            return true;
        }
        if (ch != '\\') {
            if (quote == '`' && ch == '$' && pos < text.size() && text[pos] == '{') {
                return false;
            }
            value.push_back(ch);
            continue;
        }
        if (pos >= text.size()) {
            return false;
        }

        const char escaped = text[pos++];
        switch (escaped) {
        case '\\':
        case '\'':
        case '"':
        case '`':
            value.push_back(escaped);
            break;
        case 'n':
            value.push_back('\n');
            break;
        case 'r':
            value.push_back('\r');
            break;
        case 't':
            value.push_back('\t');
            break;
        case 'x':
            if (text.size() - pos < 2)
            {
                return false;
            } else {
                const int hi = hex_value(text[pos]);
                const int lo = hex_value(text[pos + 1]);
                if (hi < 0 || lo < 0) {
                    return false;
                }
                value.push_back(static_cast<char>((hi << 4) | lo));
                pos += 2;
            }
            break;
        case 'u': {
            auto read_unit = [&](unsigned &unit) {
                if (text.size() - pos < 4) return false;
                unit = 0;
                for (int i = 0; i < 4; ++i)
                {
                    int digit = hex_value(text[pos++]);
                    if (digit < 0) return false;
                    unit = (unit << 4) | static_cast<unsigned>(digit);
                }
                return true;
            };
            unsigned cp;
            if (!read_unit(cp)) return false;
            if (cp >= 0xd800 && cp <= 0xdbff)
            {
                if (text.size() - pos < 6 || text[pos] != '\\' || text[pos + 1] != 'u') return false;
                pos += 2;
                unsigned low;
                if (!read_unit(low) || low < 0xdc00 || low > 0xdfff) return false;
                cp = 0x10000 + ((cp - 0xd800) << 10) + low - 0xdc00;
            } else if (cp >= 0xdc00 && cp <= 0xdfff) return false;
            if (cp <= 0x7f) value.push_back(static_cast<char>(cp));
            else if (cp <= 0x7ff) {
                value.push_back(static_cast<char>(0xc0 | (cp >> 6)));
                value.push_back(static_cast<char>(0x80 | (cp & 63)));
            } else {
                if (cp > 0xffff) value.push_back(static_cast<char>(0xf0 | (cp >> 18)));
                value.push_back(static_cast<char>((cp > 0xffff ? 0x80 : 0xe0) |
                                                  ((cp >> 12) & (cp > 0xffff ? 63 : 15))));
                value.push_back(static_cast<char>(0x80 | ((cp >> 6) & 63)));
                value.push_back(static_cast<char>(0x80 | (cp & 63)));
            }
            break;
        }
        default:
            value.push_back(escaped);
            break;
        }
    }

    return false;
}

static bool parse_js_string_expression(const std::string &text,
                                       std::size_t start,
                                       std::string &value,
                                       std::size_t &next)
{
    value.clear();
    std::size_t pos = skip_js_space(text, start);

    std::string part;
    std::size_t part_end = pos;
    if (!decode_js_string_literal(text, pos, part, part_end)) {
        return false;
    }

    value += part;
    pos = skip_js_space(text, part_end);
    while (pos < text.size() && text[pos] == '+') {
        pos = skip_js_space(text, pos + 1);
        if (!decode_js_string_literal(text, pos, part, part_end)) {
            return false;
        }
        value += part;
        pos = skip_js_space(text, part_end);
    }

    next = pos;
    return true;
}

static bool is_executable_script_type(const std::string &type)
{
    const std::string lowered = lower_copy(trim_copy(type));
    if (lowered.empty()) {
        return true;
    }
    return lowered.find("javascript") != std::string::npos ||
           lowered.find("ecmascript") != std::string::npos ||
           lowered == "text/jscript";
}

// The compatibility grammar is deliberately limited to complete, literal-only
// programs. Unknown syntax rejects the whole program before any effect occurs.
static bool skip_script_space(const std::string &source, std::size_t &pos)
{
    while (pos < source.size())
    {
        if (std::isspace(static_cast<unsigned char>(source[pos]))) { ++pos; continue; }
        if (source.compare(pos, 2, "//") == 0)
        {
            pos = source.find('\n', pos + 2);
            if (pos == std::string::npos) pos = source.size();
            continue;
        }
        if (source.compare(pos, 2, "/*") == 0)
        {
            const auto end = source.find("*/", pos + 2);
            if (end == std::string::npos) return false;
            pos = end + 2;
            continue;
        }
        break;
    }
    return true;
}

struct BrowserPreparedDocument
{
    bool        fallback_used = false;
    std::string html;
    std::string redirect_url;
    std::string title_override;
    int         script_blocks = 0;
    int         scripts_with_effect = 0;
    int         document_writes = 0;
    int         external_scripts = 0;
};

enum class BrowserInputMode
{
    Url,
    Find,
};

enum class BrowserNavReason
{
    Normal,
    History,
    Reload,
};

enum class BrowserCommand
{
    None,
    Back,
    Forward,
    Reload,
    Stop,
    FocusUrl,
    FocusFind,
    FindPrev,
    FindNext,
};

struct BrowserButton
{
    BrowserCommand command = BrowserCommand::None;
    int            x1 = 0;
    int            y1 = 0;
    int            x2 = 0;
    int            y2 = 0;
    const char    *label = "";
};

static void set_html_title(std::string &html, const std::string &title)
{
    if (title.empty()) {
        return;
    }

    const std::string escaped = escape_html_text(title);
    const std::size_t title_pos = find_case_insensitive(html, "<title");
    if (title_pos != std::string::npos) {
        const std::size_t title_open_end = html.find('>', title_pos);
        const std::size_t title_close_pos = find_case_insensitive(html, "</title", title_open_end == std::string::npos ? title_pos : title_open_end + 1);
        if (title_open_end != std::string::npos && title_close_pos != std::string::npos) {
            html.replace(title_open_end + 1, title_close_pos - title_open_end - 1, escaped);
            return;
        }
    }

    const std::string title_tag = "<title>" + escaped + "</title>";
    const std::size_t head_pos = find_case_insensitive(html, "<head");
    if (head_pos != std::string::npos) {
        const std::size_t head_end = html.find('>', head_pos);
        if (head_end != std::string::npos) {
            html.insert(head_end + 1, title_tag);
            return;
        }
    }

    html.insert(0, "<head>" + title_tag + "</head>");
}

static bool percent_decode(const std::string &input, std::string &output)
{
    output.clear();
    output.reserve(input.size());

    for (std::size_t i = 0; i < input.size(); ++i) {
        const char ch = input[i];
        if (ch == '%') {
            if (i + 2 >= input.size()) {
                return false;
            }
            const int hi = hex_value(input[i + 1]);
            const int lo = hex_value(input[i + 2]);
            if (hi < 0 || lo < 0) {
                return false;
            }
            output.push_back(static_cast<char>((hi << 4) | lo));
            i += 2;
            continue;
        }
        output.push_back(ch);
    }
    return true;
}

static int base64_value(char ch)
{
    if (ch >= 'A' && ch <= 'Z') {
        return ch - 'A';
    }
    if (ch >= 'a' && ch <= 'z') {
        return ch - 'a' + 26;
    }
    if (ch >= '0' && ch <= '9') {
        return ch - '0' + 52;
    }
    if (ch == '+') {
        return 62;
    }
    if (ch == '/') {
        return 63;
    }
    return -1;
}

static bool decode_base64(const std::string &input, std::string &output)
{
    output.clear();
    output.reserve((input.size() * 3) / 4);

    unsigned int accum = 0;
    int bits = 0;
    for (char ch : input) {
        if (std::isspace(static_cast<unsigned char>(ch)) != 0) {
            continue;
        }
        if (ch == '=') {
            break;
        }
        const int value = base64_value(ch);
        if (value < 0) {
            return false;
        }

        accum = (accum << 6) | value;
        bits += 6;
        while (bits >= 8) {
            bits -= 8;
            output.push_back(static_cast<char>((accum >> bits) & 0xff));
        }
    }
    return true;
}

static bool decode_data_url(const std::string &url, BrowserFetchResult &result)
{
    const std::string lowered = lower_copy(url);
    if (lowered.rfind("data:", 0) != 0) {
        return false;
    }

    const std::size_t comma = url.find(',');
    if (comma == std::string::npos) {
        result.ok = false;
        result.error = browser_tr("data URL 无效", "Invalid data URL");
        return true;
    }

    const std::string meta = url.substr(5, comma - 5);
    const std::string payload = url.substr(comma + 1);
    const std::string lowered_meta = lower_copy(meta);
    const bool is_base64 = lowered_meta.find(";base64") != std::string::npos;

    std::string decoded;
    const bool ok = is_base64 ? decode_base64(payload, decoded) : percent_decode(payload, decoded);
    if (!ok) {
        result.ok = false;
        result.error = is_base64 ? browser_tr("data URL base64 无效", "Invalid data URL base64") :
                                   browser_tr("data URL 转义无效", "Invalid data URL escaping");
        return true;
    }

    std::string content_type = "text/plain;charset=US-ASCII";
    if (!meta.empty()) {
        const std::size_t semi = meta.find(';');
        const std::string explicit_type = trim_copy(meta.substr(0, semi));
        if (!explicit_type.empty()) {
            content_type = explicit_type;
        }
    }

    result.ok = true;
    result.status_code = 200;
    result.final_url = url;
    result.content_type = content_type;
    result.body = std::move(decoded);
    return true;
}

static bool looks_like_html(const BrowserFetchResult &response)
{
    const std::string content_type = lower_copy(response.content_type);
    if (content_type.find("text/html") != std::string::npos ||
        content_type.find("application/xhtml+xml") != std::string::npos) {
        return true;
    }

    const std::size_t probe_len = std::min<std::size_t>(response.body.size(), 1024);
    const std::string probe = response.body.substr(0, probe_len);
    return find_case_insensitive(probe, "<html") != std::string::npos ||
           find_case_insensitive(probe, "<!doctype html") != std::string::npos ||
           find_case_insensitive(probe, "<body") != std::string::npos;
}

static std::string build_fallback_document(const std::string &title,
                                           const std::string &message,
                                           const std::string &excerpt)
{
    std::string html;
    html.reserve(excerpt.size() + 512);
    html += "<html><head><meta charset=\"utf-8\"><title>";
    html += escape_html_text(title);
    html += "</title></head><body style=\"font-family:sans-serif;background:#fafaf9;color:#1f2933;padding:24px;\">";
    html += "<h1 style=\"font-size:24px;margin:0 0 12px 0;\">";
    html += escape_html_text(title);
    html += "</h1><p style=\"margin:0 0 16px 0;\">";
    html += escape_html_text(message);
    html += "</p><pre style=\"white-space:pre-wrap;word-break:break-word;background:#ffffff;border:1px solid #c7d2da;padding:12px;\">";
    html += escape_html_text(excerpt);
    html += "</pre></body></html>";
    return html;
}

static std::string decode_basic_entities(const std::string &text)
{
    std::string decoded;
    decoded.reserve(text.size());

    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] != '&') {
            decoded.push_back(text[i]);
            continue;
        }

        if (text.compare(i, 5, "&amp;") == 0) {
            decoded.push_back('&');
            i += 4;
        } else if (text.compare(i, 4, "&lt;") == 0) {
            decoded.push_back('<');
            i += 3;
        } else if (text.compare(i, 4, "&gt;") == 0) {
            decoded.push_back('>');
            i += 3;
        } else if (text.compare(i, 6, "&quot;") == 0) {
            decoded.push_back('"');
            i += 5;
        } else if (text.compare(i, 5, "&#39;") == 0) {
            decoded.push_back('\'');
            i += 4;
        } else if (text.compare(i, 6, "&nbsp;") == 0) {
            decoded.push_back(' ');
            i += 5;
        } else {
            decoded.push_back('&');
        }
    }

    return decoded;
}

static std::string html_to_text(std::string html)
{
    erase_tag_block(html, "script");
    erase_tag_block(html, "style");
    erase_tag_markers(html, "noscript");

    std::string text;
    text.reserve(html.size());

    bool in_tag = false;
    bool last_was_space = false;
    for (std::size_t i = 0; i < html.size(); ++i) {
        const char ch = html[i];

        if (!in_tag && ch == '<') {
            const std::size_t tag_end = html.find('>', i);
            const std::size_t tag_text_start = i + 1;
            const std::size_t tag_text_len = (tag_end == std::string::npos ? html.size() : tag_end) - tag_text_start;
            const std::string tag = lower_copy(trim_copy(html.substr(tag_text_start, tag_text_len)));
            const bool closing_tag = !tag.empty() && tag.front() == '/';
            const std::size_t tag_name_start = closing_tag ? 1 : 0;
            std::size_t tag_name_end = tag_name_start;
            while (tag_name_end < tag.size() &&
                   std::isspace(static_cast<unsigned char>(tag[tag_name_end])) == 0 &&
                   tag[tag_name_end] != '/' &&
                   tag[tag_name_end] != '>') {
                ++tag_name_end;
            }
            const std::string tag_name = tag.substr(tag_name_start, tag_name_end - tag_name_start);

            if (tag_name == "br" || tag_name == "p" || tag_name == "div" || tag_name == "li" ||
                tag_name == "h1" || tag_name == "h2" || tag_name == "h3" || tag_name == "hr" ||
                tag_name == "table" || tag_name == "tr") {
                if (text.empty() || text.back() != '\n') {
                    text.push_back('\n');
                }
                last_was_space = false;
            }
            if (!closing_tag && (tag_name == "td" || tag_name == "th")) {
                if (!text.empty() && text.back() != '\n' && text.back() != '\t') {
                    text.push_back('\t');
                }
                last_was_space = false;
            }

            in_tag = true;
            continue;
        }

        if (in_tag) {
            if (ch == '>') {
                in_tag = false;
            }
            continue;
        }

        if (ch == '\r') {
            continue;
        }
        if (ch == '\n' || ch == '\t') {
            if (!text.empty() && text.back() != '\n') {
                text.push_back('\n');
            }
            last_was_space = false;
            continue;
        }
        if (std::isspace(static_cast<unsigned char>(ch)) != 0) {
            if (!last_was_space && !text.empty() && text.back() != '\n') {
                text.push_back(' ');
                last_was_space = true;
            }
            continue;
        }

        text.push_back(ch);
        last_was_space = false;
    }

    return decode_basic_entities(text);
}

static std::vector<std::string> wrap_text_for_width(const std::string &text, int pixel_width)
{
    std::vector<std::string> lines;
    std::string current_line;

    const auto flush_line = [&]() {
        lines.push_back(current_line);
        current_line.clear();
    };

    std::size_t cursor = 0;
    while (cursor <= text.size()) {
        std::size_t line_end = text.find('\n', cursor);
        const bool explicit_break = line_end != std::string::npos;
        const std::string raw_line = explicit_break ? text.substr(cursor, line_end - cursor) : text.substr(cursor);

        if (raw_line.empty()) {
            lines.emplace_back();
        } else {
            std::size_t start = 0;
            while (start < raw_line.size()) {
                while (start < raw_line.size() && raw_line[start] == ' ') {
                    ++start;
                }
                if (start >= raw_line.size()) {
                    break;
                }

                std::size_t end = start;
                std::string candidate;
                std::size_t last_fit = start;

                while (end <= raw_line.size()) {
                    const std::string part = raw_line.substr(start, end - start);
                    const unsigned long long width = xapi_CalcTextWidth(const_cast<char *>(part.c_str()), 16);
                    if (width > static_cast<unsigned long long>(pixel_width) && !candidate.empty()) {
                        break;
                    }
                    if (width <= static_cast<unsigned long long>(pixel_width)) {
                        candidate = part;
                        last_fit = end;
                    }

                    std::size_t next_space = raw_line.find(' ', end);
                    if (next_space == std::string::npos) {
                        end = raw_line.size();
                    } else if (next_space == end) {
                        ++end;
                    } else {
                        end = next_space;
                    }

                    if (end >= raw_line.size()) {
                        const std::string tail = raw_line.substr(start);
                        const unsigned long long tail_width = xapi_CalcTextWidth(const_cast<char *>(tail.c_str()), 16);
                        if (tail_width <= static_cast<unsigned long long>(pixel_width)) {
                            candidate = tail;
                            last_fit = raw_line.size();
                        }
                        break;
                    }
                }

                if (candidate.empty()) {
                    const std::size_t first_end = start + std::max<std::size_t>(
                        1, ime_utf8_scalar_bytes(raw_line.data() + start, raw_line.size() - start));
                    std::size_t hard_end = first_end;
                    while (hard_end <= raw_line.size()) {
                        const std::string part = raw_line.substr(start, hard_end - start);
                        const unsigned long long width = xapi_CalcTextWidth(const_cast<char *>(part.c_str()), 16);
                        if (width > static_cast<unsigned long long>(pixel_width) && hard_end > first_end)
                        {
                            hard_end = ime_utf8_previous(raw_line.data(), hard_end);
                            break;
                        }
                        if (hard_end == raw_line.size()) {
                            break;
                        }
                        hard_end += std::max<std::size_t>(
                            1, ime_utf8_scalar_bytes(raw_line.data() + hard_end, raw_line.size() - hard_end));
                    }
                    candidate = raw_line.substr(start, hard_end - start);
                    last_fit = hard_end;
                }

                current_line = trim_copy(candidate);
                flush_line();
                start = last_fit;
            }
        }

        if (!explicit_break) {
            break;
        }
        cursor = line_end + 1;
    }

    if (lines.empty()) {
        lines.emplace_back(browser_tr("没有内容。", "No content."));
    }

    return lines;
}

class BrowserApp;

class BrowserContainer final : public litehtml::document_container
{
public:
    explicit BrowserContainer(BrowserApp &app) : app_(app) {}

    litehtml::uint_ptr create_font(const litehtml::font_description &descr,
                                   const litehtml::document *,
                                   litehtml::font_metrics *fm) override;
    void delete_font(litehtml::uint_ptr hFont) override;
    litehtml::pixel_t text_width(const char *text, litehtml::uint_ptr hFont) override;
    void draw_text(litehtml::uint_ptr hdc,
                   const char *text,
                   litehtml::uint_ptr hFont,
                   litehtml::web_color color,
                   const litehtml::position &pos) override;
    litehtml::pixel_t pt_to_px(float pt) const override { return pt * 96.0f / 72.0f; }
    litehtml::pixel_t get_default_font_size() const override { return 16.0f; }
    const char *get_default_font_name() const override { return "sans"; }
    void draw_list_marker(litehtml::uint_ptr hdc, const litehtml::list_marker &marker) override;
    void load_image(const char *src, const char *baseurl, bool redraw_on_ready) override;
    void get_image_size(const char *src, const char *baseurl, litehtml::size &sz) override;
    void draw_image(litehtml::uint_ptr hdc,
                    const litehtml::background_layer &layer,
                    const std::string &url,
                    const std::string &base_url) override;
    void draw_solid_fill(litehtml::uint_ptr hdc, const litehtml::background_layer &layer, const litehtml::web_color &color) override;
    void draw_linear_gradient(litehtml::uint_ptr hdc,
                              const litehtml::background_layer &layer,
                              const litehtml::background_layer::linear_gradient &gradient) override;
    void draw_radial_gradient(litehtml::uint_ptr hdc,
                              const litehtml::background_layer &layer,
                              const litehtml::background_layer::radial_gradient &gradient) override;
    void draw_conic_gradient(litehtml::uint_ptr hdc,
                             const litehtml::background_layer &layer,
                             const litehtml::background_layer::conic_gradient &gradient) override;
    void draw_borders(litehtml::uint_ptr hdc, const litehtml::borders &borders, const litehtml::position &draw_pos, bool root) override;

    void set_caption(const char *caption) override;
    void set_base_url(const char *base_url) override;
    void link(const std::shared_ptr<litehtml::document> &, const litehtml::element::ptr &) override {}
    void on_anchor_click(const char *url, const litehtml::element::ptr &) override;
    void on_mouse_event(const litehtml::element::ptr &, litehtml::mouse_event) override {}
    void set_cursor(const char *) override {}
    void transform_text(litehtml::string &text, litehtml::text_transform tt) override;
    void import_css(litehtml::string &text, const litehtml::string &url, litehtml::string &baseurl) override;
    void set_clip(const litehtml::position &pos, const litehtml::border_radiuses &) override;
    void del_clip() override;
    void get_viewport(litehtml::position &viewport) const override { viewport = viewport_; }
    litehtml::element::ptr create_element(const char *, const litehtml::string_map &, const std::shared_ptr<litehtml::document> &) override
    {
        return nullptr;
    }

    void get_media_features(litehtml::media_features &media) const override;
    void get_language(litehtml::string &language, litehtml::string &culture) const override;

    void begin_draw(const litehtml::position &clip) { clip_stack_.clear(); clip_stack_.push_back(clip); }
    void end_draw() { clip_stack_.clear(); }
    void set_viewport(int width, int height)
    {
        viewport_.x = 0;
        viewport_.y = 0;
        viewport_.width = static_cast<float>(width);
        viewport_.height = static_cast<float>(height);
    }

private:
    struct FontHandle
    {
        int                    size = 16;
        litehtml::font_metrics metrics {};
    };

    BrowserApp                &app_;
    litehtml::position         viewport_;
    std::vector<litehtml::position> clip_stack_;

    litehtml::position current_clip() const;
    void fill_rect(HDLE hdc, const litehtml::position &pos, std::uint32_t color) const;
    void stroke_border(HDLE hdc,
                       float x1,
                       float y1,
                       float x2,
                       float y2,
                       float width,
                       std::uint32_t color) const;
    void blit_image(HDLE hdc,
                    const BrowserDecodedImage &image,
                    const litehtml::position &dest,
                    const litehtml::position &clip) const;
};

class BrowserApp
{
public:
    BrowserApp() : container_(*this)
    {
        g_browser_language = browser_read_language();
        std::snprintf(url_input_, sizeof(url_input_), "%s", "http://neverssl.com/");
        input_len_ = static_cast<int>(std::strlen(url_input_));
        input_cursor_ = input_len_;
        std::snprintf(status_, sizeof(status_), "%s", browser_tr("就绪", "Ready"));
    }

    int run();
    void initialize_window();
    void open_initial_url(const char *url) { if (url && *url) navigate_to(url); }
    void handle_message(unsigned long long type, unsigned long long hData, unsigned long long lData);
    void request_navigation(const std::string &url);
    void set_title(const std::string &title);
    void set_base_url(const std::string &url)
    {
        if (!base_url_set_ && !url.empty())
        {
            base_url_set_ = true;
            base_url_ = browser_resolve_url(loading_ ? loading_document_url_ : current_url_, url);
        }
    }
    void enqueue_message(unsigned long long type, unsigned long long high, unsigned long long low);
    void drain_messages(bool during_fetch = false);
    bool continue_fetch();
    const std::string &base_url() const { return base_url_; }
    std::string resolve_url(const std::string &url, const std::string &base_url) const;
    BrowserFetchResult fetch_resource(const std::string &url);
    const BrowserDecodedImage *load_image_resource(const std::string &url);
    void invalidate_view() { invalidate_content(); }

private:
    friend class BrowserContainer;
    struct CachedResource
    {
        std::string        url;
        BrowserFetchResult result;
        unsigned int serial = 0;
        unsigned long long expires = 0;
    };

    struct CachedImage
    {
        std::string         url;
        BrowserDecodedImage image;
        bool                failed = false;
        unsigned int serial = 0;
        unsigned long long expires = 0;
    };
    struct ImageSize
    {
        std::string url;
        int width = 0, height = 0;
        unsigned int failed_serial = ~0U;
    };

    struct DeferredScript
    {
        std::string url, base, marker;
        bool applied = false;
    };
    BrowserResourceQueue resource_jobs_;
    std::vector<std::string> image_decode_queue_;
    std::vector<DeferredScript> deferred_scripts_;
    std::string prepared_html_;
    unsigned int resource_serial_ = 0, document_serial_ = 0, css_import_count_ = 0;
    bool force_reload_ = false, resource_failed_ = false, processing_resources_ = false;
    bool rebuild_pending_ = false;
    std::string resource_error_, retry_notice_url_;
    BrowserEventQueue      events_;
    bool                   base_url_set_ = false;
    bool                   loading_ = false;
    bool                   cancelled_ = false;
    unsigned int           active_fetches_ = 0;
    unsigned int           loading_serial_ = 0;
    int                    pending_history_index_ = -1;
    bool                   deferred_resize_ = false;
    unsigned long long     resize_width_ = 0, resize_height_ = 0;
    HDLE                   window_ = 0;
    BrowserContainer       container_;
    litehtml::document::ptr document_;
    std::string            base_url_;
    std::string            loading_document_url_;
    std::string            pending_url_;
    std::string            page_title_;
    bool                   need_redraw_ = true;
    bool                   frame_dirty_ = true;
    bool                   header_dirty_ = true;
    bool                   content_dirty_ = true;
    bool                   load_pending_ = false;
    bool                   startup_guard_ = true;
    bool                   suppress_history_record_ = false;
    BrowserNavReason       pending_nav_reason_ = BrowserNavReason::Normal;
    BrowserInputMode       input_mode_ = BrowserInputMode::Url;
    int                    window_width_ = BROWSER_WIDTH;
    int                    window_height_ = BROWSER_HEIGHT;
    int                    scroll_y_ = 0;
    int                    text_content_height_ = 0;
    unsigned int           navigation_serial_ = 0;
    char                   url_input_[4096] {};
    int                    input_len_ = 0;
    int                    input_cursor_ = 0;
    int                         input_anchor_ = 0;
    bool                        shift_down_   = false;
    char                   find_input_[128] {};
    int                    find_len_ = 0;
    int                    find_cursor_ = 0;
    int                         find_anchor_      = 0;
    int                    find_match_index_ = -1;
    int                    find_match_count_ = 0;
    char                   status_[128] {};
    std::string            network_notice_;
    std::string            hovered_url_;
    std::string            page_text_;
    std::string            current_url_;
    std::vector<std::string> history_;
    int                    history_index_ = -1;
    std::vector<std::string> text_lines_;
    std::vector<CachedResource> resource_cache_;
    std::vector<CachedImage> image_cache_;
    std::vector<ImageSize> image_sizes_;

    void invalidate_header() { header_dirty_ = true; need_redraw_ = true; }
    void invalidate_content() { content_dirty_ = true; need_redraw_ = true; }
    void invalidate_all() { frame_dirty_ = true; header_dirty_ = true; content_dirty_ = true; need_redraw_ = true; }
    void load_current_url();
    void reset_resource_jobs();
    bool resources_pending() const;
    bool enqueue_resource(const std::string &url, unsigned int kind, unsigned int priority = 10);
    const BrowserFetchResult *resource_response(const std::string &url) const;
    void pump_resources(bool update_document = true);
    bool wait_stylesheets(unsigned int serial);
    void decode_image_resource(const std::string &url, const BrowserFetchResult &response);
    void rebuild_resource_document(bool recreate);
    void prioritize_visible_images();
    void render();
    void render_frame();
    void render_header();
    void render_content();
    void refresh_content_view();
    void set_status(const std::string &text);
    void update_retry_status(const BrowserFetchResult &failure, const BrowserRetryStatus &retry);
    void prepare_text_view(const BrowserFetchResult &response);
    BrowserPreparedDocument prepare_document_html(const BrowserFetchResult &response);
    std::string run_script_compat(const std::string &script_source,
                                  const std::string &script_base_url,
                                  BrowserPreparedDocument &prepared);
    const BrowserFetchResult *find_cached_resource(const std::string &url) const;
    void store_cached_resource(const std::string &url, const BrowserFetchResult &result);
    const CachedImage *find_cached_image(const std::string &url) const;
    const ImageSize *find_image_size(const std::string &url) const;
    int  input_right() const { return window_width_ - BROWSER_MARGIN - 152; }
    int  find_right() const { return window_width_ - BROWSER_MARGIN - 152; }
    int  content_x() const { return BROWSER_MARGIN; }
    int  content_y() const { return BROWSER_HEADER_HEIGHT + BROWSER_MARGIN; }
    int  content_width() const { return std::max(1, window_width_ - BROWSER_MARGIN * 2 - BROWSER_SCROLLBAR_WIDTH); }
    int  content_height() const { return std::max(1, window_height_ - content_y() - BROWSER_MARGIN); }
    int  scrollbar_x() const { return content_x() + content_width(); }
    int  scroll_content_height() const;
    void clamp_scroll();
    void draw_scrollbar();
    bool handle_scrollbar_click(int x, int y);
    bool hit_content_area(int x, int y) const;
    bool hit_url_input(int x, int y) const;
    bool hit_find_input(int x, int y) const;
    BrowserCommand command_at(int x, int y) const;
    bool command_enabled(BrowserCommand command) const;
    void execute_command(BrowserCommand command);
    void navigate_to(const std::string &url, BrowserNavReason reason = BrowserNavReason::Normal);
    void record_history(const std::string &url);
    void go_history(int delta);
    void reload_current();
    void stop_loading();
    void update_ime_context();
    void focus_url(bool select_all);
    void focus_find(bool select_all);
    void insert_char(uint64_t packed);
    bool                      replace_input(const char *text, size_t bytes);
    void backspace_input();
    void update_find_matches();
    void find_next(int direction);
    struct TextRun { std::size_t offset, bytes; litehtml::position box; unsigned font_size; };
    std::vector<TextRun> text_runs_;
    std::vector<std::size_t> find_matches_;
    void collect_text(const litehtml::element::ptr &element);
    void scroll_to_fragment(const std::string &url);
    void draw_find_highlights();
    std::string clipped_tail_for_width(const std::string &text, int width) const;
    int  text_width_px(const std::string &text, unsigned int size) const;
    void draw_text_clipped(int x, int y, int width, const std::string &text, std::uint32_t color);
    void draw_input_text(int x, int y, int width, const std::string &text, std::uint32_t color);
    void draw_button(const BrowserButton &button);
    std::string href_from_element(litehtml::element::const_ptr element) const;
    void process_pointer_move(int x, int y);
    void process_pointer_click(int x, int y);
};

static BrowserApp *g_app = nullptr;

void BrowserApp::enqueue_message(unsigned long long type, unsigned long long high, unsigned long long low)
{
    const BrowserEvent event {type, high, low};
    while (!events_.push(event))
    {
        if (type == MSG_MOVE) return; // Motion is disposable; keyboard/paste ownership is not.
        xapi_Sleep(1);
    }
}

void BrowserApp::drain_messages(bool during_fetch)
{
    BrowserEvent event;
    unsigned processed = 0;
    while (processed++ < 256 && events_.pop(event))
    {
        if (during_fetch)
        {
            const auto command = event.type == MSG_LBUTTON
                                     ? command_at(static_cast<int>(event.high), static_cast<int>(event.low))
                                     : BrowserCommand::None;
            if (command == BrowserCommand::FindNext || command == BrowserCommand::FindPrev ||
                (event.type == MSG_SPCHAR && (static_cast<unsigned char>(event.low) == BROWSER_KEY_F3 ||
                 (static_cast<char>(event.low) == '\n' && input_mode_ == BrowserInputMode::Find)))) continue;
            // Resource callbacks may run inside litehtml parsing/drawing. Never
            // reenter the document while pumping input to cancel network I/O.
            if (event.type == MSG_RESIZE)
            {
                deferred_resize_ = true;
                resize_width_ = event.high;
                resize_height_ = event.low;
                continue;
            }
            if (event.type == MSG_MOVE || event.type == MSG_ROLLER ||
                (event.type == MSG_LBUTTON && static_cast<int>(event.low) >= content_y())) continue;
        }
        handle_message(event.type, event.high, event.low);
    }
    if (!during_fetch && deferred_resize_)
    {
        deferred_resize_ = false;
        handle_message(MSG_RESIZE, resize_width_, resize_height_);
    }
}

bool BrowserApp::continue_fetch()
{
    drain_messages(true);
    return !cancelled_ && (!loading_ || loading_serial_ == navigation_serial_);
}

litehtml::position BrowserContainer::current_clip() const
{
    if (clip_stack_.empty()) {
        return viewport_;
    }
    return clip_stack_.back();
}

void BrowserContainer::fill_rect(HDLE hdc, const litehtml::position &pos, std::uint32_t color) const
{
    litehtml::position clipped = pos.intersect(current_clip());
    if (clipped.width <= 0 || clipped.height <= 0) {
        return;
    }

    xapi_DrawRect(hdc,
                  static_cast<std::uint32_t>(clipped.x),
                  static_cast<std::uint32_t>(clipped.y),
                  static_cast<std::uint32_t>(clipped.right()),
                  static_cast<std::uint32_t>(clipped.bottom()),
                  color,
                  true);
}

void BrowserContainer::stroke_border(HDLE hdc,
                                     float x1,
                                     float y1,
                                     float x2,
                                     float y2,
                                     float width,
                                     std::uint32_t color) const
{
    if (width <= 0.0f || x2 <= x1 || y2 <= y1) {
        return;
    }

    litehtml::position rect(x1, y1, x2 - x1, y2 - y1);
    fill_rect(hdc, rect, color);
}

litehtml::uint_ptr BrowserContainer::create_font(const litehtml::font_description &descr,
                                                 const litehtml::document *,
                                                 litehtml::font_metrics *fm)
{
    FontHandle *font = new FontHandle();
    font->size = static_cast<int>(std::clamp(descr.size, 10.0f, 256.0f));
    font->metrics.font_size = static_cast<float>(font->size);
    font->metrics.height = static_cast<float>(font->size + 4);
    font->metrics.ascent = static_cast<float>(font->size);
    font->metrics.descent = 4.0f;
    font->metrics.x_height = static_cast<float>(font->size * 2 / 3);
    font->metrics.ch_width = static_cast<float>(xapi_CalcTextWidth(const_cast<char *>("0"), static_cast<std::uint32_t>(font->size)));
    font->metrics.draw_spaces = true;
    font->metrics.sub_shift = 2.0f;
    font->metrics.super_shift = 2.0f;

    if (fm != nullptr) {
        *fm = font->metrics;
    }
    return reinterpret_cast<litehtml::uint_ptr>(font);
}

void BrowserContainer::delete_font(litehtml::uint_ptr hFont)
{
    delete reinterpret_cast<FontHandle *>(hFont);
}

litehtml::pixel_t BrowserContainer::text_width(const char *text, litehtml::uint_ptr hFont)
{
    FontHandle *font = reinterpret_cast<FontHandle *>(hFont);
    if (text == nullptr || font == nullptr) {
        return 0;
    }
    return static_cast<float>(xapi_CalcTextWidth(const_cast<char *>(text), static_cast<std::uint32_t>(font->size)));
}

void BrowserContainer::draw_text(litehtml::uint_ptr hdc,
                                 const char *text,
                                 litehtml::uint_ptr hFont,
                                 litehtml::web_color color,
                                 const litehtml::position &pos)
{
    FontHandle *font = reinterpret_cast<FontHandle *>(hFont);
    if (text == nullptr || font == nullptr) {
        return;
    }

    litehtml::position clip = current_clip();
    if (!clip.does_intersect(&pos)) {
        return;
    }

    const int left = static_cast<int>(std::ceil(clip.x));
    const int top = static_cast<int>(std::ceil(clip.y));
    const int right = static_cast<int>(std::floor(clip.right()));
    const int bottom = static_cast<int>(std::floor(clip.bottom()));
    const int x = static_cast<int>(std::floor(pos.x)), y = static_cast<int>(std::floor(pos.y));
    const int width = static_cast<int>(xapi_CalcTextWidth(const_cast<char *>(text), font->size));
    const int height = font->size + 4;
    if (x >= left && y >= top && x + width <= right && y + height <= bottom)
    {
        xapi_DrawText(hdc, x, y, const_cast<char *>(text), font->size, litehtml_color(color));
        return;
    }
    unsigned long long window_width = 0, window_height = 0;
    xapi_GetWindowSize(hdc, &window_width, &window_height);
    if (window_width == 0 || window_height == 0) return;
    const long long token =
        xapi_BeginPaint(hdc, static_cast<unsigned>(window_width), static_cast<unsigned>(window_height));
    if (token < 0) return; // A missing scratch surface must never draw outside the clip.
    struct ScratchScope
    {
        HDLE window, surface;
        ~ScratchScope() { xapi_CancelPaint(window, surface); }
    } scratch {hdc, static_cast<HDLE>(token)};
    int cursor = x;
    const std::string value(text);
    for (std::size_t offset = 0; offset < value.size() && cursor < right;)
    {
        const auto bytes = ime_utf8_scalar_bytes(value.data() + offset, value.size() - offset);
        if (!bytes) break;
        const std::string glyph = value.substr(offset, bytes);
        const int advance = static_cast<int>(xapi_CalcTextWidth(const_cast<char *>(glyph.c_str()), font->size));
        const int gx = std::max(left, cursor), gy = std::max(top, y);
        const int gw = std::min(right, cursor + advance) - gx;
        const int gh = std::min(bottom, y + height) - gy;
        if (gw > 0 && gh > 0 && advance > 0 && static_cast<unsigned>(advance) < window_width &&
            static_cast<unsigned>(height) < window_height) {
            xapi_DrawRect(scratch.surface, 0, 0, advance, height, 0, true);
            xapi_DrawText(scratch.surface, 0, 0, const_cast<char *>(glyph.c_str()), font->size, litehtml_color(color));
            std::vector<XCOLORA> pixels(static_cast<std::size_t>(gw) * gh), background(pixels.size());
            xapi_ReadBufferA(scratch.surface, gx - cursor, gy - y, gw, gh, pixels.data());
            xapi_ReadBufferA(hdc, gx, gy, gw, gh, background.data());
            for (std::size_t i = 0; i < pixels.size(); ++i)
            {
                const unsigned alpha = pixels[i].Alpha;
                auto blend = [&](unsigned foreground, unsigned back) {
                    return static_cast<unsigned char>((foreground * alpha + back * (255 - alpha) + 127) / 255);
                };
                background[i].Red = blend(pixels[i].Red, background[i].Red);
                background[i].Green = blend(pixels[i].Green, background[i].Green);
                background[i].Blue = blend(pixels[i].Blue, background[i].Blue);
            }
            xapi_WriteBufferA(hdc, gx, gy, gw, gh, background.data());
        }
        cursor += advance;
        offset += bytes;
    }
}

void BrowserContainer::draw_list_marker(litehtml::uint_ptr hdc, const litehtml::list_marker &marker)
{
    litehtml::position pos(marker.pos.x, marker.pos.y, 10.0f, 10.0f);
    fill_rect(static_cast<HDLE>(hdc), pos, litehtml_color(marker.color));
}

void BrowserContainer::load_image(const char *src, const char *baseurl, bool redraw_on_ready)
{
    const std::string resolved = app_.resolve_url(src == nullptr ? std::string() : std::string(src),
                                                  baseurl == nullptr ? std::string() : std::string(baseurl));
    if (resolved.empty()) {
        return;
    }

    if (app_.load_image_resource(resolved) != nullptr && redraw_on_ready) {
        app_.invalidate_view();
    }
}

void BrowserContainer::get_image_size(const char *src, const char *baseurl, litehtml::size &sz)
{
    sz.width = 0;
    sz.height = 0;

    const std::string resolved = app_.resolve_url(src == nullptr ? std::string() : std::string(src),
                                                  baseurl == nullptr ? std::string() : std::string(baseurl));
    if (resolved.empty()) {
        return;
    }

    if (const auto *known = app_.find_image_size(resolved))
        if (known->width > 0 && known->height > 0)
        {
            sz.width = static_cast<float>(known->width);
            sz.height = static_cast<float>(known->height);
            return;
        }
    const BrowserDecodedImage *image = app_.load_image_resource(resolved);
    if (image == nullptr || image->empty()) {
        sz.width = 32;
        sz.height = 32;
        return;
    }

    sz.width = static_cast<float>(image->width);
    sz.height = static_cast<float>(image->height);
}

void BrowserContainer::draw_image(litehtml::uint_ptr hdc,
                                  const litehtml::background_layer &layer,
                                  const std::string &url,
                                  const std::string &base_url)
{
    const std::string resolved = app_.resolve_url(url, base_url);
    if (resolved.empty()) {
        return;
    }

    const BrowserDecodedImage *image = app_.load_image_resource(resolved);
    if (image == nullptr || image->empty()) {
        return;
    }

    litehtml::position dest = layer.origin_box;
    if (dest.width <= 0 || dest.height <= 0) {
        dest = layer.border_box;
    }

    litehtml::position clip = layer.clip_box.intersect(current_clip());
    blit_image(static_cast<HDLE>(hdc), *image, dest, clip);
}

void BrowserContainer::blit_image(HDLE hdc,
                                  const BrowserDecodedImage &image,
                                  const litehtml::position &dest,
                                  const litehtml::position &clip) const
{
    if (image.empty() || dest.width <= 0 || dest.height <= 0 || clip.width <= 0 || clip.height <= 0) {
        return;
    }

    const int left = std::max(static_cast<int>(std::floor(dest.x)), static_cast<int>(std::floor(clip.x)));
    const int top = std::max(static_cast<int>(std::floor(dest.y)), static_cast<int>(std::floor(clip.y)));
    const int right = std::min(static_cast<int>(std::ceil(dest.right())), static_cast<int>(std::ceil(clip.right())));
    const int bottom = std::min(static_cast<int>(std::ceil(dest.bottom())), static_cast<int>(std::ceil(clip.bottom())));
    if (right <= left || bottom <= top) {
        return;
    }

    const std::size_t draw_width = static_cast<std::size_t>(right - left);
    const std::size_t draw_height = static_cast<std::size_t>(bottom - top);
    std::vector<XCOLORA> buffer(draw_width * draw_height);

    for (std::size_t y = 0; y < draw_height; ++y) {
        const float sample_y = ((static_cast<float>(top) + static_cast<float>(y) + 0.5f) - dest.y) / dest.height;
        int src_y = static_cast<int>(sample_y * static_cast<float>(image.height));
        src_y = std::clamp(src_y, 0, image.height - 1);

        for (std::size_t x = 0; x < draw_width; ++x) {
            const float sample_x = ((static_cast<float>(left) + static_cast<float>(x) + 0.5f) - dest.x) / dest.width;
            int src_x = static_cast<int>(sample_x * static_cast<float>(image.width));
            src_x = std::clamp(src_x, 0, image.width - 1);
            buffer[y * draw_width + x] = image.pixels[static_cast<std::size_t>(src_y) * static_cast<std::size_t>(image.width) +
                                                     static_cast<std::size_t>(src_x)];
        }
    }

    xapi_WriteBufferA(hdc,
                      static_cast<unsigned int>(left),
                      static_cast<unsigned int>(top),
                      static_cast<unsigned int>(draw_width),
                      static_cast<unsigned int>(draw_height),
                      buffer.data());
}

void BrowserContainer::draw_solid_fill(litehtml::uint_ptr hdc,
                                       const litehtml::background_layer &layer,
                                       const litehtml::web_color &color)
{
    fill_rect(static_cast<HDLE>(hdc), layer.border_box, litehtml_color(color));
}

void BrowserContainer::draw_linear_gradient(litehtml::uint_ptr hdc,
                                            const litehtml::background_layer &layer,
                                            const litehtml::background_layer::linear_gradient &gradient)
{
    if (!gradient.color_points.empty()) {
        draw_solid_fill(hdc, layer, gradient.color_points.front().color);
    }
}

void BrowserContainer::draw_radial_gradient(litehtml::uint_ptr hdc,
                                            const litehtml::background_layer &layer,
                                            const litehtml::background_layer::radial_gradient &gradient)
{
    if (!gradient.color_points.empty()) {
        draw_solid_fill(hdc, layer, gradient.color_points.front().color);
    }
}

void BrowserContainer::draw_conic_gradient(litehtml::uint_ptr hdc,
                                           const litehtml::background_layer &layer,
                                           const litehtml::background_layer::conic_gradient &gradient)
{
    if (!gradient.color_points.empty()) {
        draw_solid_fill(hdc, layer, gradient.color_points.front().color);
    }
}

void BrowserContainer::draw_borders(litehtml::uint_ptr hdc,
                                    const litehtml::borders &borders,
                                    const litehtml::position &draw_pos,
                                    bool)
{
    const HDLE handle = static_cast<HDLE>(hdc);
    stroke_border(handle, draw_pos.x, draw_pos.y, draw_pos.right(), draw_pos.y + borders.top.width, borders.top.width, litehtml_color(borders.top.color));
    stroke_border(handle, draw_pos.x, draw_pos.bottom() - borders.bottom.width, draw_pos.right(), draw_pos.bottom(), borders.bottom.width, litehtml_color(borders.bottom.color));
    stroke_border(handle, draw_pos.x, draw_pos.y, draw_pos.x + borders.left.width, draw_pos.bottom(), borders.left.width, litehtml_color(borders.left.color));
    stroke_border(handle, draw_pos.right() - borders.right.width, draw_pos.y, draw_pos.right(), draw_pos.bottom(), borders.right.width, litehtml_color(borders.right.color));
}

void BrowserContainer::set_caption(const char *caption)
{
    app_.set_title(caption == nullptr ? std::string() : std::string(caption));
}

void BrowserContainer::set_base_url(const char *base_url)
{
    app_.set_base_url(base_url == nullptr ? std::string() : std::string(base_url));
}

void BrowserContainer::on_anchor_click(const char *url, const litehtml::element::ptr &)
{
    if (url == nullptr || *url == '\0') {
        return;
    }

    app_.request_navigation(app_.resolve_url(url, app_.base_url()));
}

void BrowserContainer::import_css(litehtml::string &text, const litehtml::string &url, litehtml::string &baseurl)
{
    text.clear();

    if (url.empty()) {
        return;
    }

    std::string resolve_base = baseurl.empty() ? app_.base_url() : baseurl;
    if (resolve_base.empty()) {
        resolve_base = app_.base_url();
    }

    const std::string resolved = browser_resolve_url(resolve_base, url);
    if (++app_.css_import_count_ > 64)
    {
        app_.resource_failed_ = true;
        app_.network_notice_ = browser_tr("CSS 导入超过限制", "CSS import limit exceeded");
        return;
    }
    const BrowserFetchResult *response = app_.resource_response(resolved);
    if (!response)
    {
        app_.enqueue_resource(resolved, BrowserStylesheet, 0);
        return;
    }
    if (!response->ok || response->status_code < 200 || response->status_code >= 300) return;
    text = response->body;
    baseurl = response->final_url.empty() ? resolved : response->final_url;
}

void BrowserContainer::transform_text(litehtml::string &text, litehtml::text_transform tt)
{
    switch (tt) {
    case litehtml::text_transform_uppercase:
        for (char &ch : text) {
            ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
        }
        break;
    case litehtml::text_transform_lowercase:
        for (char &ch : text) {
            ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        }
        break;
    case litehtml::text_transform_capitalize: {
        bool capitalize = true;
        for (char &ch : text) {
            if (std::isspace(static_cast<unsigned char>(ch)) != 0) {
                capitalize = true;
            } else if (capitalize) {
                ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
                capitalize = false;
            }
        }
        break;
    }
    default:
        break;
    }
}

void BrowserContainer::set_clip(const litehtml::position &pos, const litehtml::border_radiuses &)
{
    clip_stack_.push_back(pos.intersect(current_clip()));
}

void BrowserContainer::del_clip()
{
    if (!clip_stack_.empty()) {
        clip_stack_.pop_back();
    }
}

void BrowserContainer::get_media_features(litehtml::media_features &media) const
{
    media.type = litehtml::media_type_screen;
    media.width = viewport_.width;
    media.height = viewport_.height;
    media.device_width = viewport_.width;
    media.device_height = viewport_.height;
    media.color = 8;
    media.color_index = 256;
    media.monochrome = 0;
    media.resolution = 96.0f;
}

void BrowserContainer::get_language(litehtml::string &language, litehtml::string &culture) const
{
    if (g_browser_language == XJ380_LANGUAGE_EN_US) {
        language = "en";
        culture = "US";
    } else {
        language = "zh";
        culture = "CN";
    }
}

void BrowserApp::set_title(const std::string &title)
{
    page_title_ = title;
    invalidate_header();
}

void BrowserApp::set_status(const std::string &text)
{
    std::snprintf(status_, sizeof(status_), "%s", text.c_str());
    invalidate_header();
}

std::string BrowserApp::run_script_compat(const std::string &source,
                                          const std::string &document_base,
                                          BrowserPreparedDocument &prepared)
{
    if (source.size() > 256 * 1024) return {};
    struct Operation { int kind; std::string value; };
    std::vector<Operation> operations;
    std::size_t pos = 0, total = 0;
    while (true)
    {
        if (!skip_script_space(source, pos)) return {};
        if (pos == source.size()) break;
        if (source[pos] == ';') { ++pos; continue; }
        const char *names[] = {"document.writeln", "document.write", "document.title",
                              "window.location.replace", "location.replace", "window.location.assign",
                              "location.assign", "window.location.href", "location.href", "window.location"};
        int found = -1;
        for (int i = 0; i < 10; ++i)
        {
            const std::size_t n = std::strlen(names[i]);
            if (source.compare(pos, n, names[i]) == 0) { found = i; pos += n; break; }
        }
        if (found < 0 || !skip_script_space(source, pos)) return {};
        const bool call = found < 2 || (found >= 3 && found <= 6);
        if (pos == source.size() || source[pos++] != (call ? '(' : '=')) return {};
        std::string value;
        if (!parse_js_string_expression(source, pos, value, pos)) return {};
        if (!skip_script_space(source, pos)) return {};
        if (call && (pos == source.size() || source[pos++] != ')')) return {};
        if (!skip_script_space(source, pos)) return {};
        if (pos < source.size() && source[pos] != ';') return {};
        total += value.size();
        if (total > 256 * 1024) return {};
        operations.push_back({found, std::move(value)});
    }
    std::string output;
    for (const auto &op : operations)
    {
        if (op.kind < 2)
        {
            output += op.value;
            if (op.kind == 0) output += '\n';
            ++prepared.document_writes;
        } else if (op.kind == 2) prepared.title_override = op.value;
        else { prepared.redirect_url = resolve_url(op.value, document_base); break; }
    }
    return output;
}

BrowserPreparedDocument BrowserApp::prepare_document_html(const BrowserFetchResult &response)
{
    BrowserPreparedDocument prepared;

    if (!looks_like_html(response)) {
        prepared.fallback_used = true;
        return prepared;
    }

    constexpr std::size_t kMaxHtmlBytes = 256 * 1024;
    if (response.body.size() > kMaxHtmlBytes) { prepared.fallback_used = true; return prepared; }
    std::string html = response.body;
    const auto discovered = browser_html_scripts(html);
    const std::string page_base = base_url_;
    if (discovered.has_base)
    {
        base_url_ = browser_resolve_url(page_base, discovered.base_href);
        base_url_set_ = true;
    }
    std::string output;
    output.reserve(html.size());
    std::size_t cursor = 0;
    for (const auto &script : discovered.scripts)
    {
        if (script.begin < cursor) continue;
        output.append(html, cursor, script.begin - cursor);
        ++prepared.script_blocks;
        if (is_executable_script_type(script.type))
        {
            const std::string script_base_url =
                discovered.has_base && discovered.base_begin < script.begin ? base_url_ : page_base;
            std::string script_source = html.substr(script.content_begin, script.content_end - script.content_begin);
            const std::string &src = script.src;
            if (!src.empty() && (script.async || script.defer))
            {
                const std::string resolved = resolve_url(src, script_base_url);
                if (!resolved.empty())
                {
                    DeferredScript pending;
                    pending.url = resolved;
                    pending.base = script_base_url;
                    pending.marker = "<!--xj380-deferred-" + std::to_string(navigation_serial_) + "-" +
                        std::to_string(deferred_scripts_.size()) + "-->";
                    while (html.find(pending.marker) != std::string::npos) pending.marker.insert(4, "x");
                    output += pending.marker;
                    deferred_scripts_.push_back(std::move(pending));
                    enqueue_resource(resolved, BrowserScript, 20);
                }
                cursor = script.end;
                continue;
            }
            if (!src.empty()) {
                const std::string resolved = resolve_url(src, script_base_url);
                if (!resolved.empty()) {
                    BrowserFetchResult script_response = fetch_resource(resolved);
                    if (script_response.ok) {
                        script_source = script_response.body;
                        ++prepared.external_scripts;
                    } else {
                        log_line("脚本加载失败：" + shorten_url_for_log(resolved) + " 错误=" + script_response.error);
                        script_source.clear();
                    }
                }
            }

            const int writes_before = prepared.document_writes;
            const bool had_redirect = !prepared.redirect_url.empty();
            const bool had_title = !prepared.title_override.empty();
            std::string injected = run_script_compat(script_source, script_base_url, prepared);
            if (!injected.empty() ||
                prepared.document_writes != writes_before ||
                (!had_redirect && !prepared.redirect_url.empty()) ||
                (!had_title && !prepared.title_override.empty())) {
                ++prepared.scripts_with_effect;
            }
            output += injected;
        }

        cursor = script.end;
    }
    output.append(html, cursor, html.size() - cursor);
    html.swap(output);
    erase_tag_markers(html, "noscript");

    if (html.size() > kMaxHtmlBytes) {
        prepared.fallback_used = true;
        return prepared;
    }

    if (!prepared.title_override.empty()) {
        set_html_title(html, prepared.title_override);
    }

    if (find_case_insensitive(html, "<html") == std::string::npos &&
        find_case_insensitive(html, "<body") == std::string::npos) {
        html = build_fallback_document(browser_tr("HTML 片段", "HTML Fragment"),
                                       browser_tr("响应不是完整 HTML 文档，已使用简化包装进行渲染。",
                                                  "The response is not a full HTML document, so it was rendered in a simplified wrapper."),
                                       html);
    }

    prepared.html = std::move(html);
    return prepared;
}

std::string BrowserApp::resolve_url(const std::string &url, const std::string &base_url) const
{
    const std::string trimmed = trim_copy(url);
    if (trimmed.empty()) {
        return std::string();
    }
    if (lower_copy(trimmed).rfind("data:", 0) == 0) {
        return trimmed;
    }

    std::string resolve_base = trim_copy(base_url);
    if (resolve_base.empty()) {
        resolve_base = base_url_.empty() ? std::string() : base_url_;
    }

    const std::string final_url = browser_resolve_url(resolve_base, trimmed);
    const std::string scheme = lower_copy(final_url.substr(0, final_url.find(':')));
    if (scheme != "http" && scheme != "https") {
        return std::string();
    }
    return final_url;
}

static unsigned long long resource_expiration(const BrowserFetchResult &response)
{
    if (response.cache_vary_star) return 0;
    const std::string control = lower_copy(response.cache_control);
    if (control.find("no-store") != std::string::npos || control.find("no-cache") != std::string::npos) return 0;
    std::size_t pos = 0;
    while (pos < control.size())
    {
        const auto end = control.find(',', pos);
        const auto field = trim_copy(control.substr(pos, end == std::string::npos ? end : end - pos));
        if (field.compare(0, 8, "max-age=") == 0)
        {
            std::string value = trim_copy(field.substr(8));
            if (value.size() >= 2 && value.front() == '"' && value.back() == '"')
                value = value.substr(1, value.size() - 2);
            unsigned long long seconds = 0;
            if (value.empty()) return 0;
            for (char ch : value)
            {
                if (ch < '0' || ch > '9') return 0;
                seconds = std::min(3600ULL, seconds * 10 + static_cast<unsigned>(ch - '0'));
            }
            const auto now = browser_http_now_ms();
            return now == ~0ULL || response.cache_age >= seconds ? 0 :
                now + (seconds - response.cache_age) * 1000;
        }
        if (end == std::string::npos) break;
        pos = end + 1;
    }
    return 0;
}

const BrowserFetchResult *BrowserApp::find_cached_resource(const std::string &url) const
{
    for (const CachedResource &entry : resource_cache_) {
        const unsigned int serial = loading_ ? loading_serial_ : document_serial_;
        if (entry.url == url && (entry.serial == serial ||
            (!force_reload_ && entry.expires > browser_http_now_ms()))) {
            return &entry.result;
        }
    }
    return nullptr;
}

void BrowserApp::store_cached_resource(const std::string &url, const BrowserFetchResult &result)
{
    constexpr std::size_t kMaxCacheBytes = 16 * 1024 * 1024;
    CachedResource entry;
    entry.url = url;
    entry.serial = navigation_serial_;
    entry.expires = resource_expiration(result);
    const bool cacheable = result.body.size() <= kMaxCacheBytes;
    if (cacheable) entry.result = result;

    // Replacements share the insertion budget. Copy first so the input may
    // safely refer to an existing entry, then discard its previous bytes.
    resource_cache_.erase(std::remove_if(resource_cache_.begin(), resource_cache_.end(),
                                        [&](const CachedResource &item) { return item.url == entry.url; }),
                          resource_cache_.end());
    if (!cacheable) return;
    std::size_t cached_bytes = entry.result.body.size();
    for (const auto &item : resource_cache_) cached_bytes += item.result.body.size();
    while (!resource_cache_.empty() && cached_bytes > kMaxCacheBytes)
    {
        cached_bytes -= resource_cache_.front().result.body.size();
        resource_cache_.erase(resource_cache_.begin());
    }
    constexpr std::size_t kMaxCachedResources = 24;
    if (resource_cache_.size() >= kMaxCachedResources) {
        resource_cache_.erase(resource_cache_.begin());
    }

    resource_cache_.push_back(std::move(entry));
}

const BrowserApp::CachedImage *BrowserApp::find_cached_image(const std::string &url) const
{
    for (const CachedImage &entry : image_cache_) {
        const unsigned int serial = loading_ ? loading_serial_ : document_serial_;
        if (entry.url == url && (entry.serial == serial ||
            (!force_reload_ && entry.expires > browser_http_now_ms()))) {
            return &entry;
        }
    }
    return nullptr;
}

const BrowserApp::ImageSize *BrowserApp::find_image_size(const std::string &url) const
{
    for (const auto &item : image_sizes_) if (item.url == url) return &item;
    return nullptr;
}

void BrowserApp::update_retry_status(const BrowserFetchResult &failure, const BrowserRetryStatus &retry)
{
    const std::string reason = browser_fetch_error_message(failure.error_code, failure.tls_failure,
                                                          g_browser_language == XJ380_LANGUAGE_EN_US);
    char notice[512];
    if (retry.phase == BrowserRetryStatus::Phase::Waiting)
    {
        std::snprintf(notice, sizeof(notice),
                      browser_tr("%s；%u 秒后重试（第 %u/%u 次尝试）",
                                 "%s; retrying in %u s (attempt %u/%u)"),
                      reason.c_str(), (retry.remaining_ms + 999) / 1000, retry.attempt, retry.max_attempts);
        set_status(browser_tr("等待重试", "Retry pending"));
    }
    else
    {
        std::snprintf(notice, sizeof(notice), browser_tr("%s；正在重试（第 %u/%u 次尝试）",
                                                       "%s; retrying (attempt %u/%u)"),
                      reason.c_str(), retry.attempt, retry.max_attempts);
        set_status(browser_tr("正在重试", "Retrying"));
        log_line(std::string(notice) + " " + failure.error);
    }
    network_notice_ = notice;
    // Fetch callbacks can run during parsing/drawing. Only repaint the
    // toolbar here; document operations remain on the outer call stack.
    render_header();
    // Flush recorded damage, which includes the window decoration offset.
    // RefreshPartWindow uses sheet coordinates and would miss the last row.
    xapi_RefreshWindow(window_);
}

BrowserFetchResult BrowserApp::fetch_resource(const std::string &url)
{
    if (const BrowserFetchResult *cached = find_cached_resource(url)) {
        return *cached;
    }

    BrowserFetchResult inline_result;
    if (decode_data_url(url, inline_result)) {
        if (inline_result.ok) {
            store_cached_resource(url, inline_result);
        }
        return inline_result;
    }

    if (cancelled_)
    {
        inline_result.cancelled = true;
        inline_result.error_code = -125;
        inline_result.error = inline_result.error_summary = browser_fetch_error_message(-125, 0);
        return inline_result;
    }
    struct FetchScope
    {
        unsigned int &count;
        bool active = true;
        explicit FetchScope(unsigned int &value) : count(value) { ++count; }
        void finish()
        {
            if (active) --count;
            active = false;
        }
        ~FetchScope() { finish(); }
    } fetch_scope {active_fetches_};
    struct FetchContext
    {
        BrowserApp *app;
        unsigned serial;
        std::string previous_status;
        bool retrying = false;
    } context {this, navigation_serial_, status_};
    BrowserFetchOptions options;
    options.keep_running = [](void *value) {
        auto &context = *static_cast<FetchContext *>(value);
        return context.app->continue_fetch() && context.serial == context.app->navigation_serial_;
    };
    options.retry_status = [](const BrowserFetchResult &failure, const BrowserRetryStatus &retry, void *value) {
        auto &context = *static_cast<FetchContext *>(value);
        auto &app = *context.app;
        if (context.serial != app.navigation_serial_ || app.cancelled_) return;
        context.retrying = true;
        app.update_retry_status(failure, retry);
    };
    options.user_data = &context;
    BrowserFetchResult result = browser_fetch_url(url, options);
    fetch_scope.finish();
    if (context.serial == navigation_serial_ && !result.cancelled)
    {
        if (context.retrying) set_status(context.previous_status);
        if (result.ok && context.retrying)
        {
            network_notice_.clear();
            invalidate_header();
        }
        else if (!result.ok)
        {
            network_notice_ = browser_tr("资源加载失败：", "Resource failed: ") +
                browser_fetch_error_message(result.error_code, result.tls_failure,
                                            g_browser_language == XJ380_LANGUAGE_EN_US);
            invalidate_header();
        }
        if (context.retrying || !result.ok)
        {
            render_header();
            xapi_RefreshWindow(window_);
        }
    }
    else if (cancelled_)
    {
        render_header();
        xapi_RefreshWindow(window_);
    }
    if (result.ok && result.status_code >= 200 && result.status_code < 300)
    {
        const std::string cache_key = result.final_url.empty() ? url : result.final_url;
        store_cached_resource(cache_key, result);
        if (cache_key != url) {
            store_cached_resource(url, result);
        }
    }
    return result;
}

void BrowserApp::reset_resource_jobs()
{
    resource_serial_ = navigation_serial_;
    image_decode_queue_.clear();
    rebuild_pending_ = false;
    resource_error_.clear();
    retry_notice_url_.clear();
    BrowserFetchOptions options;
    options.user_data = this;
    options.keep_running = [](void *value) {
        const auto &app = *static_cast<BrowserApp *>(value);
        return !app.cancelled_ && app.resource_serial_ == app.navigation_serial_;
    };
    options.retry_status = [](const BrowserFetchResult &failure, const BrowserRetryStatus &retry, void *value) {
        auto &app = *static_cast<BrowserApp *>(value);
        if (!app.cancelled_ && app.resource_serial_ == app.navigation_serial_)
        {
            app.retry_notice_url_ = failure.final_url;
            app.update_retry_status(failure, retry);
        }
    };
    resource_jobs_.reset(options, decode_data_url);
}

bool BrowserApp::resources_pending() const
{
    if (resource_serial_ != navigation_serial_) return false;
    if (resource_jobs_.pending() || !image_decode_queue_.empty() || rebuild_pending_) return true;
    for (const auto &script : deferred_scripts_) if (!script.applied) return true;
    return false;
}

bool BrowserApp::enqueue_resource(const std::string &url, unsigned int kind, unsigned int priority)
{
    if (url.empty() || cancelled_ || resource_serial_ != navigation_serial_) return false;
    if (const auto *cached = find_cached_resource(url)) return resource_jobs_.provide(url, *cached, kind, priority);
    if (kind & BrowserImage) resource_jobs_.refetch_image(url);
    if (resource_jobs_.enqueue(url, kind, priority)) return true;
    resource_failed_ = true;
    network_notice_ = browser_tr("页面资源超过数量限制", "Page resource limit exceeded");
    invalidate_header();
    return false;
}

const BrowserFetchResult *BrowserApp::resource_response(const std::string &url) const
{
    if (const auto *cached = find_cached_resource(url)) return cached;
    if (resource_serial_ == navigation_serial_)
        if (const auto *job = resource_jobs_.find(url))
            if (job->finished) return &job->response;
    return nullptr;
}

void BrowserApp::prioritize_visible_images()
{
    if (!document_ || !document_->root()) return;
    auto visit = [&](auto &&self, const litehtml::element::ptr &element) -> void {
        if (!element) return;
        const auto placement = element->get_placement();
        if (placement.bottom() >= scroll_y_ && placement.y <= scroll_y_ + content_height() * 2)
        {
            const char *src = element->get_attr("src");
            if (src)
            {
                const auto url = resolve_url(src, base_url_);
                if (const auto *job = resource_jobs_.find(url))
                    if (job->kind & BrowserImage) resource_jobs_.enqueue(url, BrowserImage, 2);
            }
        }
        for (const auto &child : element->children()) self(self, child);
    };
    visit(visit, document_->root());
}

bool BrowserApp::wait_stylesheets(unsigned int serial)
{
    while (resource_jobs_.pending(BrowserStylesheet))
    {
        if (!continue_fetch() || serial != navigation_serial_) return false;
        pump_resources(false);
        xapi_Sleep(1);
    }
    return continue_fetch() && serial == navigation_serial_ && !cancelled_;
}

void BrowserApp::rebuild_resource_document(bool recreate)
{
    if (!document_ || prepared_html_.empty()) return;
    const int old_scroll = scroll_y_, old_match = find_match_index_;
    std::size_t anchor = 0;
    int delta = 0;
    bool anchored = false;
    for (const auto &run : text_runs_)
        if (run.box.bottom() > old_scroll)
        {
            anchor = run.offset;
            delta = old_scroll - static_cast<int>(run.box.y);
            anchored = true;
            break;
        }
    if (recreate)
    {
        css_import_count_ = 0;
        BrowserParserScope parser;
        litehtml::estring html(prepared_html_);
        html.encoding = litehtml::encoding::utf_8;
        html.confidence = litehtml::confidence::certain;
        auto candidate = litehtml::document::createFromString(html, &container_, litehtml::master_css, BROWSER_USER_CSS);
        if (resource_jobs_.pending(BrowserStylesheet)) { rebuild_pending_ = true; return; }
        if (!candidate) return;
        document_ = std::move(candidate);
    }
    container_.set_viewport(content_width(), content_height());
    document_->render(static_cast<float>(content_width()));
    page_text_.clear();
    text_runs_.clear();
    collect_text(document_->root());
    update_find_matches();
    if (old_match >= 0 && old_match < find_match_count_) find_match_index_ = old_match;
    scroll_y_ = old_scroll;
    if (anchored)
        for (const auto &run : text_runs_)
            if (run.offset >= anchor)
            {
                scroll_y_ = static_cast<int>(run.box.y) + delta;
                break;
            }
    clamp_scroll();
    prioritize_visible_images();
    invalidate_content();
}

void BrowserApp::pump_resources(bool update_document)
{
    if (processing_resources_ || cancelled_ || resource_serial_ != navigation_serial_) return;
    processing_resources_ = true;
    struct PumpScope { bool &flag; ~PumpScope() { flag = false; } } scope {processing_resources_};
    const auto serial = navigation_serial_;
    const bool was_pending = resources_pending();
    bool resized = false, recreate = false;
    for (const auto *job : resource_jobs_.poll())
    {
        if (serial != navigation_serial_ || cancelled_) return;
        const auto &response = job->response;
        if (retry_notice_url_ == job->url || (!response.final_url.empty() && retry_notice_url_ == response.final_url))
        {
            retry_notice_url_.clear();
            network_notice_ = resource_error_;
            set_status(browser_tr("正在加载资源", "Loading resources"));
        }
        if (response.ok && response.status_code >= 200 && response.status_code < 300)
        {
            store_cached_resource(job->url, response);
            if (!response.final_url.empty() && response.final_url != job->url)
                store_cached_resource(response.final_url, response);
        }
        else if (!response.cancelled)
        {
            resource_failed_ = true;
            network_notice_ = browser_tr("资源加载失败：", "Resource failed: ") +
                browser_fetch_error_message(response.error_code, response.tls_failure,
                                            g_browser_language == XJ380_LANGUAGE_EN_US);
            if (response.ok) network_notice_ = "HTTP " + std::to_string(response.status_code) + " " + job->url;
            resource_error_ = network_notice_;
            log_line(network_notice_ + " " + response.error);
            invalidate_header();
        }
        if (job->kind & BrowserImage) image_decode_queue_.push_back(job->url);
        if ((job->kind & BrowserStylesheet) && document_ && !loading_) recreate = true;
    }
    if (!update_document || loading_) return;
    // Decode at most one image per turn. No engine callback can enter here.
    if (!image_decode_queue_.empty())
    {
        const auto url = std::move(image_decode_queue_.front());
        image_decode_queue_.erase(image_decode_queue_.begin());
        const auto *previous = find_image_size(url);
        const int width = previous ? previous->width : 0, height = previous ? previous->height : 0;
        if (const auto *job = resource_jobs_.find(url)) decode_image_resource(url, job->response);
        resource_jobs_.release_body(url);
        const auto *current = find_image_size(url);
        resized = current && current->width > 0 && (current->width != width || current->height != height);
        invalidate_content();
    }
    // Deferred literal compatibility programs retain source order. Unknown
    // programs still have no effects; module scripts were rejected before IO.
    for (auto &script : deferred_scripts_)
    {
        if (script.applied) continue;
        const auto *job = resource_jobs_.find(script.url);
        if (!job) { script.applied = true; continue; }
        if (!job->finished) break;
        BrowserPreparedDocument effects;
        const auto output = job->response.ok ? run_script_compat(job->response.body, script.base, effects) : std::string();
        const auto marker = prepared_html_.find(script.marker);
        if (marker != std::string::npos) prepared_html_.replace(marker, script.marker.size(), output);
        script.applied = true;
        if (!effects.title_override.empty()) set_html_title(prepared_html_, effects.title_override);
        if (!output.empty() || !effects.title_override.empty()) recreate = true;
        if (!effects.redirect_url.empty()) { navigate_to(effects.redirect_url); return; }
    }
    if (rebuild_pending_ && !resource_jobs_.pending(BrowserStylesheet)) { recreate = true; rebuild_pending_ = false; }
    if ((resized || recreate) && document_) rebuild_resource_document(recreate);
    if (serial != navigation_serial_ || cancelled_) return;
    if (was_pending && !resources_pending())
    {
        if (!resource_failed_) network_notice_.clear();
        set_status(resource_failed_ ? browser_tr("部分资源失败", "Partial load") : browser_tr("已加载", "Loaded"));
    }
}

const BrowserDecodedImage *BrowserApp::load_image_resource(const std::string &url)
{
    if (url.empty()) return nullptr;
    if (const auto *known = find_image_size(url))
        if (known->failed_serial == navigation_serial_) return nullptr;
    if (const auto *cached = find_cached_image(url)) return cached->failed ? nullptr : &cached->image;
    enqueue_resource(url, BrowserImage);
    // Keep a previous decoded image visible while a reload validates its bytes.
    for (const auto &entry : image_cache_)
        if (entry.url == url && !entry.failed) return &entry.image;
    return nullptr;
}

void BrowserApp::decode_image_resource(const std::string &url, const BrowserFetchResult &response)
{
    auto remember = [&](int width, int height, bool failed) {
        auto item = std::find_if(image_sizes_.begin(), image_sizes_.end(), [&](const ImageSize &value) {
            return value.url == url;
        });
        if (item == image_sizes_.end())
        {
            if (image_sizes_.size() >= 128) image_sizes_.erase(image_sizes_.begin());
            image_sizes_.push_back({url, width, height, failed ? navigation_serial_ : ~0U});
        }
        else
        {
            item->width = width; item->height = height;
            item->failed_serial = failed ? navigation_serial_ : ~0U;
        }
    };
    CachedImage entry;
    entry.url = url;
    entry.serial = navigation_serial_;
    entry.expires = resource_expiration(response);
    auto previous = std::find_if(image_cache_.begin(), image_cache_.end(), [&](const CachedImage &item) {
        return item.url == url;
    });
    if (!response.ok || response.status_code < 200 || response.status_code >= 300)
    {
        if (previous != image_cache_.end() && !previous->failed) return;
        remember(0, 0, true);
        entry.failed = true;
        if (previous != image_cache_.end()) image_cache_.erase(previous);
        if (image_cache_.size() >= 64) image_cache_.erase(image_cache_.begin());
        image_cache_.push_back(std::move(entry));
        return;
    }
    if (previous != image_cache_.end()) image_cache_.erase(previous);
    if (image_cache_.size() >= 64) image_cache_.erase(image_cache_.begin());
    std::string decode_error;
    if (!browser_decode_image(response.body, response.content_type, entry.image, decode_error)) {
        remember(0, 0, true);
        entry.failed = true;
        image_cache_.push_back(std::move(entry));
        log_line("图片解码失败：" + shorten_url_for_log(url) + " 错误=" + decode_error +
                 " 类型=" + (response.content_type.empty() ? std::string("-") : response.content_type));
        return;
    }

    remember(entry.image.width, entry.image.height, false);
    char info[256];
    std::snprintf(info,
                  sizeof(info),
                  "图片就绪：%s %dx%d 类型=%s",
                  shorten_url_for_log(url).c_str(),
                  entry.image.width,
                  entry.image.height,
                  response.content_type.empty() ? "-" : response.content_type.c_str());
    log_line(info);

    constexpr std::size_t max_pixels = 16 * 1024 * 1024;
    std::size_t cached_pixels = entry.image.pixels.size();
    for (const auto &item : image_cache_) cached_pixels += item.image.pixels.size();
    while (!image_cache_.empty() && cached_pixels > max_pixels)
    {
        cached_pixels -= image_cache_.front().image.pixels.size();
        image_cache_.erase(image_cache_.begin());
    }
    image_cache_.push_back(std::move(entry));

}

void BrowserApp::request_navigation(const std::string &url)
{
    navigate_to(url, BrowserNavReason::Normal);
}

void BrowserApp::navigate_to(const std::string &url, BrowserNavReason reason)
{
    // Navigation/reload is a new user action; DNS and the TLS CA file may be
    // retried after an earlier refusal. Resource fetches do not reset this state.
    xj380_reset_permission_prompts();
    if (url.empty()) {
        return;
    }

    const std::size_t fragment = url.find('#');
    const std::string page = url.substr(0, fragment);
    const std::string current_page = current_url_.substr(0, current_url_.find('#'));
    if (!loading_ && reason == BrowserNavReason::Normal && fragment != std::string::npos && page == current_page)
    {
        current_url_ = url;
        scroll_to_fragment(url);
        record_history(url);
        std::snprintf(url_input_, sizeof(url_input_), "%s", url.c_str());
        input_len_ = input_cursor_ = input_anchor_ = static_cast<int>(std::strlen(url_input_));
        invalidate_all();
        return;
    }
    resource_jobs_.cancel();
    image_decode_queue_.clear();
    ++navigation_serial_;
    cancelled_ = false;
    network_notice_.clear();
    pending_nav_reason_ = reason;
    suppress_history_record_ = reason != BrowserNavReason::Normal;
    pending_url_ = url;
    std::snprintf(url_input_, sizeof(url_input_), "%s", url.c_str());
    input_len_ = static_cast<int>(std::strlen(url_input_));
    input_cursor_ = input_anchor_ = input_len_;
    load_pending_ = true;
    invalidate_header();
}

void BrowserApp::record_history(const std::string &url)
{
    if (url.empty()) {
        return;
    }

    if (history_index_ >= 0 &&
        history_index_ < static_cast<int>(history_.size()) &&
        history_[history_index_] == url) {
        current_url_ = url;
        return;
    }

    if (history_index_ + 1 < static_cast<int>(history_.size())) {
        history_.erase(history_.begin() + history_index_ + 1, history_.end());
    }

    history_.push_back(url);
    history_index_ = static_cast<int>(history_.size()) - 1;
    current_url_ = url;
}

void BrowserApp::go_history(int delta)
{
    const int next_index = history_index_ + delta;
    if (next_index < 0 || next_index >= static_cast<int>(history_.size())) {
        return;
    }
    pending_history_index_ = next_index;
    navigate_to(history_[next_index], BrowserNavReason::History);
}

void BrowserApp::reload_current()
{
    const std::string target = current_url_.empty() ? trim_copy(std::string(url_input_)) : current_url_;
    if (target.empty()) {
        return;
    }
    navigate_to(target, BrowserNavReason::Reload);
}

void BrowserApp::stop_loading()
{
    if (!loading_ && !load_pending_ && !active_fetches_ && !resources_pending()) return;
    cancelled_ = true;
    resource_jobs_.cancel();
    image_decode_queue_.clear();
    browser_http_close_idle();
    load_pending_ = false;
    pending_url_.clear();
    ++navigation_serial_;
    network_notice_.clear();
    set_status(browser_tr("已停止", "Stopped"));
}

int BrowserApp::scroll_content_height() const
{
    if (document_) {
        return static_cast<int>(document_->height());
    }
    return text_content_height_;
}

void BrowserApp::clamp_scroll()
{
    const int max_scroll = std::max(0, scroll_content_height() - content_height());
    scroll_y_ = std::clamp(scroll_y_, 0, max_scroll);
}

void BrowserApp::draw_scrollbar()
{
    const int x1 = scrollbar_x();
    const int x2 = x1 + BROWSER_SCROLLBAR_WIDTH;
    const int y1 = content_y();
    const int y2 = content_y() + content_height();
    xapi_DrawRect(window_, x1, y1, x2, y2, 0xd4dde4ff, true);

    const int total_height = scroll_content_height();
    if (total_height <= content_height() || total_height <= 0) {
        xapi_DrawRect(window_, x1 + 2, y1 + 2, x2 - 2, y2 - 2, 0x9aa8b3ff, true);
        return;
    }

    const int track_height = content_height() - 4;
    const int thumb_height = std::max(BROWSER_SCROLLBAR_MIN_THUMB, (content_height() * track_height) / total_height);
    const int max_scroll = std::max(1, total_height - content_height());
    const int thumb_y = y1 + 2 + ((track_height - thumb_height) * scroll_y_) / max_scroll;
    xapi_DrawRect(window_, x1 + 2, thumb_y, x2 - 2, thumb_y + thumb_height, COLOR_BUTTON, true);
}

bool BrowserApp::handle_scrollbar_click(int x, int y)
{
    if (x < scrollbar_x() || x >= scrollbar_x() + BROWSER_SCROLLBAR_WIDTH ||
        y < content_y() || y >= content_y() + content_height()) {
        return false;
    }

    const int total_height = scroll_content_height();
    if (total_height <= content_height()) {
        scroll_y_ = 0;
        refresh_content_view();
        return true;
    }

    const int track_height = std::max(1, content_height() - 4);
    const int thumb_height = std::max(BROWSER_SCROLLBAR_MIN_THUMB, (content_height() * track_height) / total_height);
    const int max_scroll = std::max(1, total_height - content_height());
    const int track_click = std::clamp(y - content_y() - 2 - thumb_height / 2, 0, std::max(1, track_height - thumb_height));
    scroll_y_ = (track_click * max_scroll) / std::max(1, track_height - thumb_height);
    clamp_scroll();
    refresh_content_view();
    return true;
}

void BrowserApp::prepare_text_view(const BrowserFetchResult &response)
{
    std::string text = looks_like_html(response) ? html_to_text(response.body) : response.body;
    text = trim_copy(text);
    if (text.empty()) {
        text = browser_tr("页面已加载，但没有生成可见文本内容。",
                          "The page loaded, but did not produce visible text content.");
    }

    page_text_ = text;
    text_lines_ = wrap_text_for_width(text, std::max(120, content_width() - 24));
    text_content_height_ = static_cast<int>(text_lines_.size()) * BROWSER_TEXT_LINE_HEIGHT + 24;
    update_find_matches();
}

bool BrowserApp::hit_content_area(int x, int y) const
{
    return x >= content_x() && x < content_x() + content_width() &&
           y >= content_y() && y < content_y() + content_height();
}

bool BrowserApp::hit_url_input(int x, int y) const
{
    return x >= BROWSER_INPUT_X && x < input_right() &&
           y >= BROWSER_INPUT_Y && y < BROWSER_INPUT_Y + BROWSER_INPUT_HEIGHT;
}

bool BrowserApp::hit_find_input(int x, int y) const
{
    return x >= BROWSER_FIND_X && x < find_right() &&
           y >= BROWSER_FIND_Y && y < BROWSER_FIND_Y + BROWSER_FIND_HEIGHT;
}

BrowserCommand BrowserApp::command_at(int x, int y) const
{
    const BrowserButton buttons[] = {
        {BrowserCommand::Back, 14, 16, 52, 44, "<"},
        {BrowserCommand::Forward, 58, 16, 96, 44, ">"},
        {BrowserCommand::Reload, 102, 16, 172, 44, browser_tr("刷新", "Reload")},
        {BrowserCommand::Stop, 178, 16, 242, 44, browser_tr("停止", "Stop")},
        {BrowserCommand::FindPrev, window_width_ - 132, 52, window_width_ - 76, 76, browser_tr("上个", "Prev")},
        {BrowserCommand::FindNext, window_width_ - 70, 52, window_width_ - 14, 76, browser_tr("下个", "Next")},
    };

    for (const BrowserButton &button : buttons) {
        if (x >= button.x1 && x < button.x2 && y >= button.y1 && y < button.y2) {
            return button.command;
        }
    }
    return BrowserCommand::None;
}

bool BrowserApp::command_enabled(BrowserCommand command) const
{
    switch (command) {
    case BrowserCommand::Back:
        return history_index_ > 0;
    case BrowserCommand::Forward:
        return history_index_ >= 0 && history_index_ + 1 < static_cast<int>(history_.size());
    case BrowserCommand::Reload:
        return !current_url_.empty() || input_len_ > 0;
    case BrowserCommand::Stop:
        return loading_ || load_pending_ || active_fetches_ || resources_pending();
    case BrowserCommand::FindPrev:
    case BrowserCommand::FindNext:
        return find_len_ > 0 && find_match_count_ > 0;
    default:
        return true;
    }
}

void BrowserApp::execute_command(BrowserCommand command)
{
    if (!command_enabled(command)) {
        return;
    }

    switch (command) {
    case BrowserCommand::Back:
        go_history(-1);
        break;
    case BrowserCommand::Forward:
        go_history(1);
        break;
    case BrowserCommand::Reload:
        reload_current();
        break;
    case BrowserCommand::Stop:
        stop_loading();
        break;
    case BrowserCommand::FindPrev:
        find_next(-1);
        break;
    case BrowserCommand::FindNext:
        find_next(1);
        break;
    default:
        break;
    }
}

void BrowserApp::update_ime_context()
{
    XImeContext ime = {};
    ime.size = sizeof(ime);
    ime.version = XIME_ABI_VERSION;
    ime.window = window_;
    const bool url = input_mode_ == BrowserInputMode::Url;
    const char *buffer = url ? url_input_ : find_input_;
    const int length = url ? input_len_ : find_len_;
    const int cursor = url ? input_cursor_ : find_cursor_;
    const int left = url ? BROWSER_INPUT_X : BROWSER_FIND_X;
    const int right = url ? input_right() : find_right();
    const std::string visible = clipped_tail_for_width(buffer, right - left - 16);
    const int position = std::clamp(cursor - (length - static_cast<int>(visible.size())),
                                    0, static_cast<int>(visible.size()));
    ime.control = url ? 1 : 2;
    ime.flags = XIME_CONTEXT_ENABLED;
    ime.caret_x = std::min(right - 6, left + 8 + text_width_px(visible.substr(0, position), 10));
    ime.caret_y = url ? BROWSER_INPUT_Y + BROWSER_INPUT_HEIGHT : BROWSER_FIND_Y + BROWSER_FIND_HEIGHT;
    xapi_ImeSetContext(&ime);
}

void BrowserApp::focus_url(bool select_all)
{
    input_mode_ = BrowserInputMode::Url;
    input_cursor_ = input_len_;
    input_anchor_  = select_all ? 0 : input_cursor_;
    startup_guard_ = false;
    invalidate_header();
}

void BrowserApp::focus_find(bool select_all)
{
    input_mode_ = BrowserInputMode::Find;
    find_cursor_ = find_len_;
    find_anchor_   = select_all ? 0 : find_cursor_;
    startup_guard_ = false;
    invalidate_header();
}

bool BrowserApp::replace_input(const char *text, size_t bytes)
{
    const bool url      = input_mode_ == BrowserInputMode::Url;
    char      *buffer   = url ? url_input_ : find_input_;
    int       &length   = url ? input_len_ : find_len_;
    int       &cursor   = url ? input_cursor_ : find_cursor_;
    int       &anchor   = url ? input_anchor_ : find_anchor_;
    size_t     capacity = url ? sizeof(url_input_) : sizeof(find_input_);
    int        start = std::min(anchor, cursor), end = std::max(anchor, cursor);
    if (length - (end - start) + bytes >= capacity) return false;
    memmove(buffer + start + bytes, buffer + end, length - end + 1);
    if (bytes) memcpy(buffer + start, text, bytes);
    length += static_cast<int>(bytes) - (end - start);
    cursor = anchor = start + static_cast<int>(bytes);
    if (!url) update_find_matches();
    invalidate_header();
    return true;
}

void BrowserApp::insert_char(uint64_t packed)
{
    char bytes[8] = {}; memcpy(bytes, &packed, sizeof(packed));
    size_t count = ime_utf8_scalar_bytes(bytes, 4);
    if (count && static_cast<unsigned char>(bytes[0]) >= ' ') replace_input(bytes, count);
}

void BrowserApp::backspace_input()
{
    const bool url    = input_mode_ == BrowserInputMode::Url;
    char      *buffer = url ? url_input_ : find_input_;
    int       &cursor = url ? input_cursor_ : find_cursor_;
    int       &anchor = url ? input_anchor_ : find_anchor_;
    if (anchor == cursor && cursor > 0) anchor = static_cast<int>(ime_utf8_previous(buffer, cursor));
    if (anchor != cursor) replace_input(nullptr, 0);
}

void BrowserApp::collect_text(const litehtml::element::ptr &element)
{
    if (!element || element->css().get_display() == litehtml::display_none ||
        element->css().get_visibility() != litehtml::visibility_visible) return;
    if (element->is_text())
    {
        std::string text;
        element->get_text(text);
        const auto box = element->get_placement();
        if (box.width > 0 && box.height > 0 && !text.empty())
        {
            text_runs_.push_back({page_text_.size(), text.size(), box,
                                  static_cast<unsigned>(std::clamp(element->css().get_font_size(), 10.0f, 256.0f))});
            page_text_ += text;
        }
    }
    else
    {
        for (const auto &child : element->children()) collect_text(child);
        if (element->is_block_box() && !page_text_.empty() && page_text_.back() != '\n') page_text_ += '\n';
    }
}

void BrowserApp::scroll_to_fragment(const std::string &url)
{
    const auto hash = url.find('#');
    if (hash == std::string::npos) return;
    if (hash + 1 == url.size()) { scroll_y_ = 0; return; }
    std::string id;
    if (!percent_decode(url.substr(hash + 1), id) || !document_) return;
    auto visit = [&](auto &&self, const litehtml::element::ptr &node) -> bool {
        if (!node) return false;
        const char *node_id = node->get_attr("id");
        const char *name = node->get_attr("name");
        if ((node_id && id == node_id) || (name && id == name))
        {
            scroll_y_ = std::max(0, static_cast<int>(node->get_placement().y));
            clamp_scroll();
            return true;
        }
        for (const auto &child : node->children()) if (self(self, child)) return true;
        return false;
    };
    visit(visit, document_->root());
}

void BrowserApp::update_find_matches()
{
    find_matches_.clear();
    find_match_index_ = -1;
    const std::string needle = trim_copy(std::string(find_input_));
    std::size_t pos = 0;
    while (!needle.empty() && pos < page_text_.size())
    {
        pos = find_case_insensitive(page_text_, needle, pos);
        if (pos == std::string::npos) break;
        find_matches_.push_back(pos);
        pos += needle.size();
    }
    find_match_count_ = static_cast<int>(find_matches_.size());
}

void BrowserApp::find_next(int direction)
{
    if (!find_match_count_)
    {
        set_status(browser_tr("查找：无匹配", "Find: no matches"));
        return;
    }
    if (find_match_index_ < 0) find_match_index_ = direction < 0 ? find_match_count_ - 1 : 0;
    else find_match_index_ = (find_match_index_ + direction + find_match_count_) % find_match_count_;
    const auto offset = find_matches_[find_match_index_];
    if (document_)
    {
        for (const auto &run : text_runs_)
        {
            if (offset >= run.offset && offset < run.offset + run.bytes)
            {
                scroll_y_ = std::max(0, static_cast<int>(run.box.y) - 24);
                break;
            }
        }
    } else {
        // Count all matches in a line, rather than treating each line as one hit.
        const std::string needle = trim_copy(std::string(find_input_));
        int seen = 0;
        for (std::size_t i = 0; i < text_lines_.size(); ++i)
        {
            std::size_t pos = 0;
            while ((pos = find_case_insensitive(text_lines_[i], needle, pos)) != std::string::npos)
            {
                if (seen++ == find_match_index_)
                {
                    scroll_y_ = std::max(0, static_cast<int>(i) * BROWSER_TEXT_LINE_HEIGHT - 24);
                    break;
                }
                pos += needle.size();
            }
            if (seen > find_match_index_) break;
        }
    }
    clamp_scroll();
    char status[64];
    std::snprintf(status, sizeof(status), browser_tr("查找 %d/%d", "Find %d/%d"),
                  find_match_index_ + 1, find_match_count_);
    set_status(status);
    invalidate_content();
}

void BrowserApp::draw_find_highlights()
{
    if (find_match_index_ < 0 || find_match_index_ >= static_cast<int>(find_matches_.size())) return;
    const auto start = find_matches_[find_match_index_];
    const auto end = start + trim_copy(std::string(find_input_)).size();
    for (const auto &run : text_runs_)
    {
        if (start >= run.offset + run.bytes || end <= run.offset) continue;
        // Underline only the matched scalar range, including multiple hits
        // within one text run, without painting over the glyphs.
        const auto first = std::max(start, run.offset);
        const auto last = std::min(end, run.offset + run.bytes);
        const int prefix = text_width_px(page_text_.substr(run.offset, first - run.offset), run.font_size);
        const int extent = text_width_px(page_text_.substr(first, last - first), run.font_size);
        const int x = std::max(content_x(), content_x() + static_cast<int>(run.box.x) + prefix);
        const int y = content_y() + static_cast<int>(run.box.bottom()) - scroll_y_;
        const int right = std::min(scrollbar_x() - 1, content_x() + static_cast<int>(run.box.x) + prefix + extent - 1);
        if (x <= right && y >= content_y() && y + 1 < content_y() + content_height())
        {
            xapi_DrawLine(window_, x, y, right, y, COLOR_LINK);
            xapi_DrawLine(window_, x, y + 1, right, y + 1, COLOR_LINK);
        }
    }
}

std::string BrowserApp::clipped_tail_for_width(const std::string &text, int width) const
{
    if (width <= 0 || text.empty()) {
        return std::string();
    }

    std::string visible = text;
    while (!visible.empty() &&
           xapi_CalcTextWidth(const_cast<char *>(visible.c_str()), 10) > static_cast<unsigned long long>(width)) {
        // Clipping must remove a complete scalar, as insertion/backspace do.
        const size_t bytes = ime_utf8_scalar_bytes(visible.data(), visible.size());
        visible.erase(0, bytes ? bytes : 1);
    }
    return visible;
}

void BrowserApp::draw_text_clipped(int x, int y, int width, const std::string &text, std::uint32_t color)
{
    const std::string visible = clipped_tail_for_width(text, width);
    if (visible.empty()) {
        return;
    }

    xapi_DrawText(window_, static_cast<unsigned int>(x), static_cast<unsigned int>(y),
                  const_cast<char *>(visible.c_str()), 10, color);
}

int BrowserApp::text_width_px(const std::string &text, unsigned int size) const
{
    if (text.empty()) {
        return 0;
    }
    return static_cast<int>(xapi_CalcTextWidth(const_cast<char *>(text.c_str()), size));
}

void BrowserApp::draw_input_text(int x, int y, int width, const std::string &text, std::uint32_t color)
{
    const std::string visible = clipped_tail_for_width(text, width);
    if (visible.empty()) {
        return;
    }

    xapi_DrawText(window_,
                  static_cast<unsigned int>(x),
                  static_cast<unsigned int>(y),
                  const_cast<char *>(visible.c_str()),
                  10,
                  color);
}

void BrowserApp::draw_button(const BrowserButton &button)
{
    const bool enabled = command_enabled(button.command);
    xapi_DrawRect(window_, button.x1, button.y1, button.x2, button.y2, enabled ? COLOR_BUTTON : COLOR_BUTTON_DISABLED, true);
    const int label_width = static_cast<int>(xapi_CalcTextWidth(const_cast<char *>(button.label), 10));
    const int button_width = button.x2 - button.x1;
    const int text_x = button.x1 + std::max(4, (button_width - label_width) / 2);
    draw_text_clipped(text_x, button.y1 + 6, button_width - 8, button.label, enabled ? COLOR_MUTED : 0x9aa8b3ff);
}

std::string BrowserApp::href_from_element(litehtml::element::const_ptr element) const
{
    while (element) {
        const char *href = element->get_attr("href");
        if (href == nullptr || *href == '\0') {
            element = element->parent();
            continue;
        }
        return resolve_url(href, base_url_);
    }

    return std::string();
}

void BrowserApp::process_pointer_move(int x, int y)
{
    if (x >= scrollbar_x() && x < scrollbar_x() + BROWSER_SCROLLBAR_WIDTH &&
        y >= content_y() && y < content_y() + content_height()) {
        return;
    }

    if (!document_ || !hit_content_area(x, y)) {
        if (!hovered_url_.empty()) {
            hovered_url_.clear();
            invalidate_header();
        }
        return;
    }

    litehtml::position::vector redraw;
    const int client_x = x - content_x();
    const int client_y = y - content_y();
    document_->on_mouse_over(static_cast<float>(client_x),
                             static_cast<float>(client_y + scroll_y_),
                             static_cast<float>(client_x),
                             static_cast<float>(client_y),
                             redraw);

    const std::string href = href_from_element(document_->get_over_element());
    if (href != hovered_url_) {
        hovered_url_ = href;
        invalidate_header();
    }

    if (!redraw.empty()) {
        invalidate_content();
    }
}

void BrowserApp::process_pointer_click(int x, int y)
{
    if (handle_scrollbar_click(x, y)) {
        return;
    }

    const BrowserCommand command = command_at(x, y);
    if (command != BrowserCommand::None) {
        execute_command(command);
        return;
    }

    if (hit_url_input(x, y)) {
        focus_url(true);
        return;
    }

    if (hit_find_input(x, y)) {
        focus_find(false);
        return;
    }

    if (!document_ || !hit_content_area(x, y)) {
        return;
    }

    litehtml::position::vector redraw;
    const int client_x = x - content_x();
    const int client_y = y - content_y();
    const int page_y = client_y + scroll_y_;
    const unsigned int navigation_before = navigation_serial_;
    document_->on_lbutton_down(static_cast<float>(client_x),
                               static_cast<float>(page_y),
                               static_cast<float>(client_x),
                               static_cast<float>(client_y),
                               redraw);
    document_->on_lbutton_up(static_cast<float>(client_x),
                             static_cast<float>(page_y),
                             static_cast<float>(client_x),
                             static_cast<float>(client_y),
                             redraw);

    if (navigation_serial_ == navigation_before) {
        const std::string href = href_from_element(document_->get_over_element());
        if (!href.empty()) {
            request_navigation(href);
            return;
        }
    }

    invalidate_content();
}

void BrowserApp::handle_message(unsigned long long type, unsigned long long hData, unsigned long long lData)
{
    switch (type) {
    case MSG_PASTE: {
        char              text[sizeof(url_input_)];
        const XClipResult bytes = xapi_ReadPaste(hData, XCLIP_TEXT, text, sizeof(text) - 1);
        XClipInfo         info;
        if (bytes >= 0 && xapi_GetPasteInfo(hData, &info) == 0 && info.window == window_)
        {
            bool   valid = true;
            size_t used  = 0;
            for (XClipResult i = 0; i < bytes; ++i)
            {
                char ch = text[i];
                if (ch == '\r' && i + 1 < bytes && text[i + 1] == '\n') ++i;
                if (ch == '\r' || ch == '\n' || ch == '\t')
                    ch = ' ';
                else if (static_cast<unsigned char>(ch) < 0x20 || ch == 0x7f)
                    valid = false;
                text[used++] = ch;
            }
            BrowserInputMode saved = input_mode_;
            input_mode_            = info.control == 2 ? BrowserInputMode::Find : BrowserInputMode::Url;
            if (valid) replace_input(text, used);
            input_mode_    = saved;
            startup_guard_ = false;
        }
        xapi_FinishPaste(hData, 0);
        break;
    }
    case MSG_EDIT: {
        XClipInfo request;
        if (xapi_GetPasteInfo(lData, &request) < 0 || request.window != window_)
        {
            xapi_FinishPaste(lData, 0);
            break;
        }
        BrowserInputMode saved = input_mode_;
        input_mode_            = request.control == 2 ? BrowserInputMode::Find : BrowserInputMode::Url;
        const bool url         = input_mode_ == BrowserInputMode::Url;
        char      *buffer      = url ? url_input_ : find_input_;
        int       &cursor      = url ? input_cursor_ : find_cursor_;
        int       &anchor      = url ? input_anchor_ : find_anchor_;
        const int  length      = url ? input_len_ : find_len_;
        if (hData == XCLIP_EDIT_SELECT_ALL)
        {
            anchor = 0;
            cursor = length;
        }
        else if (anchor != cursor)
        {
            int start = std::min(anchor, cursor), end = std::max(anchor, cursor);
            if (xapi_ClipboardSetText(buffer + start, end - start) >= 0 && hData == XCLIP_EDIT_CUT)
                replace_input(nullptr, 0);
        }
        invalidate_header();
        input_mode_ = saved;
        xapi_FinishPaste(lData, 0);
        break;
    }
    case MSG_KEYDOWN:
    case MSG_KEYUP: {
        if (lData == BROWSER_KEY_SHIFT) shift_down_ = type == MSG_KEYDOWN;
        if (type != MSG_KEYDOWN || (lData != BROWSER_KEY_LEFT && lData != BROWSER_KEY_RIGHT &&
                                    lData != BROWSER_KEY_HOME && lData != BROWSER_KEY_END))
            break;
        const bool url    = input_mode_ == BrowserInputMode::Url;
        char      *buffer = url ? url_input_ : find_input_;
        int       &cursor = url ? input_cursor_ : find_cursor_;
        int       &anchor = url ? input_anchor_ : find_anchor_;
        const int  length = url ? input_len_ : find_len_;
        if (lData == BROWSER_KEY_HOME) cursor = 0;
        if (lData == BROWSER_KEY_END) cursor = length;
        if (lData == BROWSER_KEY_LEFT)
            cursor = !shift_down_ && anchor != cursor ? std::min(anchor, cursor)
                                                      : static_cast<int>(ime_utf8_previous(buffer, cursor));
        if (lData == BROWSER_KEY_RIGHT)
            cursor = !shift_down_ && anchor != cursor
                         ? std::max(anchor, cursor)
                         : cursor + static_cast<int>(ime_utf8_scalar_bytes(buffer + cursor, length - cursor));
        if (!shift_down_) anchor = cursor;
        invalidate_header();
        break;
    }
    case MSG_CHAR:
        if (static_cast<unsigned char>(lData) >= ' ') {
            startup_guard_ = false;
            insert_char(lData);
        }
        break;
    case MSG_SPCHAR:
        if (static_cast<char>(lData) == '\b') {
            startup_guard_ = false;
            backspace_input();
        } else if (static_cast<char>(lData) == '\n') {
            if (input_mode_ == BrowserInputMode::Find) {
                find_next(1);
            } else if (!startup_guard_) {
                navigate_to(url_input_, BrowserNavReason::Normal);
            } else {
                startup_guard_ = false;
            }
        } else if (static_cast<unsigned char>(lData) == BROWSER_KEY_F3) {
            find_next(1);
        }
        break;
    case MSG_MOVE:
        process_pointer_move(static_cast<int>(hData), static_cast<int>(lData));
        break;
    case MSG_LBUTTON:
        process_pointer_click(static_cast<int>(hData), static_cast<int>(lData));
        break;
    case MSG_ROLLER:
        {
            const int old_scroll = scroll_y_;
            scroll_y_ -= static_cast<int>(hData) * BROWSER_SCROLL_STEP;
            clamp_scroll();
            if (scroll_y_ != old_scroll) {
                refresh_content_view();
            }
        }
        break;
    case MSG_RESIZE:
        window_width_ = std::max(1, static_cast<int>(hData));
        window_height_ = std::max(1, static_cast<int>(lData));
        if (document_) {
            container_.set_viewport(content_width(), content_height());
            document_->render(static_cast<float>(content_width()));
            page_text_.clear(); text_runs_.clear();
            collect_text(document_->root()); update_find_matches();
        } else if (!page_text_.empty()) {
            text_lines_ = wrap_text_for_width(page_text_, std::max(120, content_width() - 24));
            text_content_height_ = static_cast<int>(text_lines_.size()) * BROWSER_TEXT_LINE_HEIGHT + 24;
        }
        clamp_scroll();
        invalidate_all();
        break;
    default:
        break;
    }
    if (type != MSG_MOVE && type != MSG_ROLLER) update_ime_context();
}

void BrowserApp::load_current_url()
{
    load_pending_ = false;
    loading_ = true;
    cancelled_ = false;
    loading_serial_ = navigation_serial_;
    const unsigned int serial = loading_serial_;
    const BrowserNavReason reason = pending_nav_reason_;
    const int history_target = pending_history_index_;
    // Build a new page transactionally. Input can supersede this navigation
    // while resource fetches pump events, so keep the committed page alive.
    struct LoadScope
    {
        BrowserApp &app;
        litehtml::document::ptr document;
        std::string current, base, title, text, html;
        unsigned int document_serial;
        std::vector<std::string> lines;
        std::vector<TextRun> runs;
        std::vector<std::size_t> matches;
        std::vector<DeferredScript> scripts;
        int scroll, height, match_index, match_count;
        bool old_base_set;
        bool committed = false;
        explicit LoadScope(BrowserApp &owner) : app(owner), document(std::move(owner.document_)),
            current(owner.current_url_), base(std::move(owner.base_url_)), title(std::move(owner.page_title_)),
            text(std::move(owner.page_text_)), html(std::move(owner.prepared_html_)),
            document_serial(owner.document_serial_),
            lines(std::move(owner.text_lines_)), runs(std::move(owner.text_runs_)),
            matches(std::move(owner.find_matches_)),
            scripts(std::move(owner.deferred_scripts_)),
            scroll(owner.scroll_y_), height(owner.text_content_height_), match_index(owner.find_match_index_),
            match_count(owner.find_match_count_), old_base_set(owner.base_url_set_) {}
        ~LoadScope()
        {
            app.loading_ = false;
            app.cancelled_ = false;
            if (!committed)
            {
                app.current_url_ = std::move(current);
                app.document_ = std::move(document);
                app.base_url_set_ = old_base_set;
                app.base_url_ = std::move(base);
                app.page_title_ = std::move(title);
                app.page_text_ = std::move(text);
                app.text_lines_ = std::move(lines);
                app.text_runs_ = std::move(runs);
                app.find_matches_ = std::move(matches);
                app.prepared_html_ = std::move(html); app.deferred_scripts_ = std::move(scripts);
                app.document_serial_ = document_serial;
                app.scroll_y_ = scroll; app.text_content_height_ = height;
                app.find_match_index_ = match_index; app.find_match_count_ = match_count;
                app.update_find_matches();
                if (!app.load_pending_)
                {
                    std::snprintf(app.url_input_, sizeof(app.url_input_), "%s", app.current_url_.c_str());
                    app.input_len_ = app.input_cursor_ = app.input_anchor_ =
                        static_cast<int>(std::strlen(app.url_input_));
                }
            }
            app.invalidate_all();
        }
    } load_scope {*this};
    force_reload_ = reason == BrowserNavReason::Reload;
    if (force_reload_) browser_http_close_idle();
    resource_failed_ = false;
    reset_resource_jobs();
    network_notice_.clear();
    set_status(browser_tr("正在加载...", "Loading..."));
    render_header();
    xapi_RefreshWindow(window_);
    std::string candidate_url;

    std::string target = pending_url_.empty() ? std::string(url_input_) : pending_url_;
    try {
        BrowserFetchResult response;
        BrowserPreparedDocument prepared;

        constexpr int kMaxCompatRedirects = 3;
        int compat_redirects = 0;
        while (true) {
            log_line(std::string(browser_tr("开始获取 URL=", "Fetching URL=")) + target);
            response = fetch_resource(target);
            if (serial != navigation_serial_ || cancelled_ || response.cancelled) return;
            if (!response.ok) {
                text_lines_.clear();
                text_runs_.clear();
                page_text_.clear();
                page_title_.clear();
                text_content_height_ = 0;
                update_find_matches();
                log_line(std::string(browser_tr("加载失败：", "Load failed: ")) + response.error);
                document_.reset();
                base_url_ = target;
                scroll_y_ = 0;
                current_url_ = target;
                const std::string detail = browser_fetch_error_message(response.error_code, response.tls_failure,
                                                                        g_browser_language == XJ380_LANGUAGE_EN_US);
                char attempts[128];
                std::snprintf(attempts, sizeof(attempts), browser_tr("尝试次数：%u", "Attempts: %u"),
                              response.attempts);
                network_notice_ = detail + " (" + attempts + ")";
                BrowserFetchResult error_page;
                error_page.content_type = "text/plain";
                error_page.body = std::string(browser_tr("无法打开网页", "Unable to open page")) + "\n\n" +
                    target + "\n\n" + detail + "\n" + attempts + "\n\n" +
                    browser_tr("点击刷新可以重新尝试。网络异常时请检查网络或 VPN 设置。",
                               "Click Reload to try again. For connection problems, check your network or VPN.");
                prepare_text_view(error_page);
                load_scope.committed = true;
                set_status(browser_tr("加载失败", "Load failed"));
                invalidate_content();
                return;
            }

            base_url_set_ = false;
            base_url_ = response.final_url.empty() ? target : response.final_url;
            candidate_url = base_url_;
            loading_document_url_ = candidate_url;
            if (target.find('#') != std::string::npos && candidate_url.find('#') == std::string::npos)
                candidate_url += target.substr(target.find('#'));

            char info[256];
            std::snprintf(info,
                          sizeof(info),
                          browser_tr("获取成功 状态=%d 字节=%llu 类型=%s 字符集=%s",
                                     "Fetch ok status=%d bytes=%llu type=%s charset=%s"),
                          response.status_code,
                          static_cast<unsigned long long>(response.body.size()),
                          response.content_type.empty() ? "-" : response.content_type.c_str(),
                          response.charset.empty() ? "-" : response.charset.c_str());
            log_line(info);

            if (looks_like_html(response))
            {
                litehtml::estring bytes(response.body);
                bytes.encoding = litehtml::get_encoding(lower_copy(response.charset));
                bytes.confidence = bytes.encoding == litehtml::encoding::null ? litehtml::confidence::tentative
                                                                            : litehtml::confidence::certain;
                litehtml::encoding_sniffing_algorithm(bytes);
                response.body = litehtml::decode(bytes, bytes.encoding);
                response.charset = "utf-8";
            }
            prepared = BrowserPreparedDocument();
            if (BROWSER_ENABLE_LITEHTML) {
                prepared = prepare_document_html(response);
                if (prepared.script_blocks > 0) {
                    char js_info[256];
                    std::snprintf(js_info,
                                  sizeof(js_info),
                                  browser_tr("JS 兼容：脚本=%d 外部=%d 写入=%d 生效=%d",
                                             "JS compat: scripts=%d external=%d writes=%d effects=%d"),
                                  prepared.script_blocks,
                                  prepared.external_scripts,
                                  prepared.document_writes,
                                  prepared.scripts_with_effect);
                    log_line(js_info);
                }
            }

            if (!prepared.redirect_url.empty() &&
                prepared.redirect_url != target &&
                compat_redirects < kMaxCompatRedirects) {
                log_line(std::string(browser_tr("JS 重定向：", "JS redirect: ")) +
                         shorten_url_for_log(target) + " -> " + shorten_url_for_log(prepared.redirect_url));
                target = prepared.redirect_url;
                deferred_scripts_.clear();
                reset_resource_jobs();
                ++compat_redirects;
                continue;
            }
            break;
        }

        if (serial != navigation_serial_ || cancelled_) return;
        page_title_.clear();
        scroll_y_ = 0;
        document_.reset();
        text_lines_.clear();
        page_text_.clear();
        text_runs_.clear();
        text_content_height_ = 0;

        prepared_html_ = prepared.html;
        const auto dependencies = browser_html_scripts(prepared_html_);
        for (const auto &href : dependencies.stylesheets)
        {
            const auto url = resolve_url(href, base_url_);
            if (!resource_response(url)) enqueue_resource(url, BrowserStylesheet, 0);
        }
        if (!wait_stylesheets(serial)) return;
        bool prepared_fallback = !BROWSER_ENABLE_LITEHTML || prepared.fallback_used;
        if (!prepared_fallback) {
            litehtml::estring html(prepared.html);
            html.encoding = litehtml::encoding::utf_8;
            html.confidence = litehtml::confidence::certain;
            if (!response.charset.empty()) {
                litehtml::encoding declared_encoding = litehtml::get_encoding(lower_copy(response.charset));
                if (declared_encoding != litehtml::encoding::null) {
                    html.encoding = declared_encoding;
                }
            }

            container_.set_viewport(content_width(), content_height());
            log_line(browser_tr("开始创建文档", "Creating document"));
            BrowserParserScope parser_scope;
            for (unsigned int pass = 0; pass < 8; ++pass)
            {
                css_import_count_ = 0;
                document_ = litehtml::document::createFromString(html, &container_, litehtml::master_css, BROWSER_USER_CSS);
                if (!resource_jobs_.pending(BrowserStylesheet)) break;
                document_.reset();
                if (!wait_stylesheets(serial)) return;
            }
            if (document_) {
                log_line(browser_tr("开始渲染文档", "Rendering document"));
                document_->render(static_cast<float>(content_width()));
                page_text_.clear();
                if (document_->root()) {
                    collect_text(document_->root());
                    update_find_matches();
                }
                log_line(browser_tr("文档渲染完成", "Document rendered"));
            } else {
                prepared_fallback = true;
            }
        }

        if (prepared_fallback) {
            if (!BROWSER_ENABLE_LITEHTML) {
                log_line(browser_tr("litehtml 已禁用：启用安全文本模式",
                                    "litehtml is disabled: using safe text mode"));
            }
            prepare_text_view(response);
            log_line(browser_tr("安全文本渲染就绪", "Safe text rendering is ready"));
        }
        if (serial != navigation_serial_ || cancelled_) { document_.reset(); return; }
        current_url_ = candidate_url;
        document_serial_ = serial;
        scroll_to_fragment(target);
        clamp_scroll();
        std::snprintf(url_input_, sizeof(url_input_), "%s", current_url_.c_str());
        input_len_ = input_cursor_ = input_anchor_ = static_cast<int>(std::strlen(url_input_));
        prioritize_visible_images();
        set_status(resources_pending() ? browser_tr("正在加载资源", "Loading resources") :
                   resource_failed_ ? browser_tr("部分资源失败", "Partial load") : browser_tr("已加载", "Loaded"));
        if (reason == BrowserNavReason::Normal) record_history(current_url_);
        else if (reason == BrowserNavReason::History && history_target >= 0 &&
                 history_target < static_cast<int>(history_.size())) history_index_ = history_target;
        suppress_history_record_ = false;
        pending_history_index_ = -1;
        load_scope.committed = true;
        invalidate_content();
    } catch (const std::exception &ex) {
        log_line(std::string(browser_tr("异常：", "Exception: ")) + ex.what());
        document_.reset();
        set_status(browser_tr("异常", "Exception"));
        invalidate_content();
    } catch (...) {
        log_line(browser_tr("未知异常", "Unknown exception"));
        document_.reset();
        set_status(browser_tr("异常", "Exception"));
        invalidate_content();
    }
}

void BrowserApp::render_frame()
{
    xapi_DrawRect(window_, 0, 0, window_width_ - 1, window_height_ - 1, COLOR_BG, true);
    xapi_DrawRect(window_, 0, 0, window_width_ - 1, BROWSER_HEADER_HEIGHT - 1, COLOR_HEADER, true);
    xapi_DrawRect(window_,
                  BROWSER_MARGIN,
                  BROWSER_HEADER_HEIGHT + 2,
                  window_width_ - BROWSER_MARGIN,
                  window_height_ - BROWSER_MARGIN,
                  COLOR_PANEL,
                  true);
    xapi_DrawRect(window_,
                  BROWSER_INPUT_X,
                  BROWSER_INPUT_Y,
                  input_right(),
                  BROWSER_INPUT_Y + BROWSER_INPUT_HEIGHT,
                  COLOR_INPUT,
                  true);
    xapi_DrawRect(window_,
                  BROWSER_FIND_X,
                  BROWSER_FIND_Y,
                  find_right(),
                  BROWSER_FIND_Y + BROWSER_FIND_HEIGHT,
                  COLOR_INPUT,
                  true);
}

void BrowserApp::render_header()
{
    xapi_DrawRect(window_, 0, 0, window_width_ - 1, BROWSER_HEADER_HEIGHT - 1, COLOR_HEADER, true);
    xapi_DrawRect(window_,
                  BROWSER_INPUT_X,
                  BROWSER_INPUT_Y,
                  input_right(),
                  BROWSER_INPUT_Y + BROWSER_INPUT_HEIGHT,
                  COLOR_INPUT,
                  true);
    xapi_DrawRect(window_,
                  BROWSER_FIND_X,
                  BROWSER_FIND_Y,
                  find_right(),
                  BROWSER_FIND_Y + BROWSER_FIND_HEIGHT,
                  COLOR_INPUT,
                  true);

    const BrowserButton buttons[] = {
        {BrowserCommand::Back, 14, 16, 52, 44, "<"},
        {BrowserCommand::Forward, 58, 16, 96, 44, ">"},
        {BrowserCommand::Reload, 102, 16, 172, 44, browser_tr("刷新", "Reload")},
        {BrowserCommand::Stop, 178, 16, 242, 44, browser_tr("停止", "Stop")},
        {BrowserCommand::FindPrev, window_width_ - 132, 52, window_width_ - 76, 76, browser_tr("上个", "Prev")},
        {BrowserCommand::FindNext, window_width_ - 70, 52, window_width_ - 14, 76, browser_tr("下个", "Next")},
    };
    for (const BrowserButton &button : buttons) {
        draw_button(button);
    }

    xapi_DrawSWText(window_, 20, 56, const_cast<char *>(status_), COLOR_STATUS);
    // The address field follows Stop directly; an extra label would overlap the button.
    xapi_DrawSWText(window_, BROWSER_FIND_X - 48, 56, browser_tr("查找", "Find"), COLOR_MUTED);
    const int url_text_width = input_right() - BROWSER_INPUT_X - 16;
    const int find_text_width = find_right() - BROWSER_FIND_X - 16;
    const std::string visible_url = clipped_tail_for_width(url_input_, url_text_width);
    const std::string visible_find = clipped_tail_for_width(find_input_, find_text_width);
    auto selection = [&](const char *text, int length, int anchor, int cursor, const std::string &visible, int left,
                         int top, int height) {
        int first = length - static_cast<int>(visible.size());
        int start = std::max(first, std::min(anchor, cursor));
        int end   = std::min(length, std::max(anchor, cursor));
        if (start >= end) return;
        int x1 = left + 8 + text_width_px(std::string(text + first, start - first), 10);
        int x2 = left + 8 + text_width_px(std::string(text + first, end - first), 10);
        xapi_DrawRect(window_, x1, top + 2, x2 - 1, top + height - 2, COLOR_HIGHLIGHT, true);
    };
    selection(url_input_, input_len_, input_anchor_, input_cursor_, visible_url, BROWSER_INPUT_X, BROWSER_INPUT_Y,
              BROWSER_INPUT_HEIGHT);
    selection(find_input_, find_len_, find_anchor_, find_cursor_, visible_find, BROWSER_FIND_X, BROWSER_FIND_Y,
              BROWSER_FIND_HEIGHT);
    draw_input_text(BROWSER_INPUT_X + 8, BROWSER_INPUT_Y + 3, url_text_width, url_input_, COLOR_TEXT);
    draw_input_text(BROWSER_FIND_X + 8, BROWSER_FIND_Y + 1, find_text_width, find_input_, COLOR_TEXT);

    if (input_mode_ == BrowserInputMode::Url) {
        const int cursor_in_visible = std::clamp(input_cursor_ - (input_len_ - static_cast<int>(visible_url.size())), 0, static_cast<int>(visible_url.size()));
        const std::string cursor_prefix = visible_url.substr(0, static_cast<std::size_t>(cursor_in_visible));
        const int cursor_x = std::min(input_right() - 6, BROWSER_INPUT_X + 8 + text_width_px(cursor_prefix, 10));
        xapi_DrawLine(window_, cursor_x, BROWSER_INPUT_Y + 5, cursor_x, BROWSER_INPUT_Y + BROWSER_INPUT_HEIGHT - 5, COLOR_LINK);
    } else {
        const int cursor_in_visible = std::clamp(find_cursor_ - (find_len_ - static_cast<int>(visible_find.size())), 0, static_cast<int>(visible_find.size()));
        const std::string cursor_prefix = visible_find.substr(0, static_cast<std::size_t>(cursor_in_visible));
        const int cursor_x = std::min(find_right() - 6, BROWSER_FIND_X + 8 + text_width_px(cursor_prefix, 10));
        xapi_DrawLine(window_, cursor_x, BROWSER_FIND_Y + 4, cursor_x, BROWSER_FIND_Y + BROWSER_FIND_HEIGHT - 4, COLOR_LINK);
    }

    char find_info[32];
    if (find_len_ > 0) {
        if (find_match_count_ > 0) {
            std::snprintf(find_info, sizeof(find_info), "%d/%d", std::max(1, find_match_index_ + 1), find_match_count_);
        } else {
            std::snprintf(find_info, sizeof(find_info), "%s", "0/0");
        }
        xapi_DrawSWText(window_, find_right() + 8, BROWSER_FIND_Y + 4, find_info, COLOR_STATUS);
    }

    const std::string title = page_title_.empty() ? std::string(browser_tr("litehtml 浏览器", "litehtml Browser")) : page_title_;
    xapi_DrawRect(window_, window_width_ - 136, 16, window_width_ - BROWSER_MARGIN, 44, COLOR_HEADER, true);
    draw_text_clipped(window_width_ - 132, 20, 110, title, COLOR_MUTED);

    if (!network_notice_.empty()) {
        draw_text_clipped(20, 82, window_width_ - 40, network_notice_, COLOR_ERROR);
    } else if (!hovered_url_.empty()) {
        draw_text_clipped(180, 82, window_width_ - 200, hovered_url_, COLOR_STATUS);
    }
}

void BrowserApp::render_content()
{
    xapi_DrawRect(window_,
                  content_x(),
                  content_y(),
                  content_x() + content_width() + BROWSER_SCROLLBAR_WIDTH,
                  content_y() + content_height(),
                  COLOR_PANEL,
                  true);

    if (document_) {
        try {
            container_.set_viewport(content_width(), content_height());
            litehtml::position clip(static_cast<float>(content_x()),
                                    static_cast<float>(content_y()),
                                    static_cast<float>(content_width()),
                                    static_cast<float>(content_height()));
            container_.begin_draw(clip);
            struct DrawScope
            {
                BrowserContainer &container;
                ~DrawScope() { container.end_draw(); }
            } draw_scope {container_};
            document_->draw(window_, static_cast<float>(content_x()), static_cast<float>(content_y() - scroll_y_), &clip);
            draw_find_highlights();
        } catch (const std::exception &ex) {
            log_line(std::string(browser_tr("绘制异常：", "Draw exception: ")) + ex.what());
            document_.reset();
            set_status(browser_tr("绘制异常", "Draw exception"));
        } catch (...) {
            log_line(browser_tr("绘制未知异常", "Unknown draw exception"));
            document_.reset();
            set_status(browser_tr("绘制异常", "Draw exception"));
        }
    } else if (!text_lines_.empty()) {
        const int start_line = std::max(0, scroll_y_ / BROWSER_TEXT_LINE_HEIGHT);
        const int visible_lines = content_height() / BROWSER_TEXT_LINE_HEIGHT + 2;
        for (int i = 0; i < visible_lines; ++i) {
            const int line_index = start_line + i;
            if (line_index < 0 || line_index >= static_cast<int>(text_lines_.size())) {
                break;
            }
            const int y = content_y() + 12 + i * BROWSER_TEXT_LINE_HEIGHT - (scroll_y_ % BROWSER_TEXT_LINE_HEIGHT);
            if (y >= content_y() + content_height()) {
                break;
            }
            xapi_DrawSWText(window_,
                            content_x() + 12,
                            static_cast<unsigned int>(y),
                            const_cast<char *>(text_lines_[line_index].c_str()),
                            COLOR_TEXT);
        }
    } else {
        xapi_DrawSWText(window_,
                        content_x() + 12,
                        content_y() + 12,
                        browser_tr("尚未加载页面。", "No page loaded."),
                        COLOR_ERROR);
    }

    draw_scrollbar();
}

void BrowserApp::refresh_content_view()
{
    render_content();
    xapi_RefreshPartWindow(window_,
                           content_x(),
                           content_y(),
                           content_x() + content_width() + BROWSER_SCROLLBAR_WIDTH,
                           content_y() + content_height());
    content_dirty_ = false;
    need_redraw_ = header_dirty_ || frame_dirty_;
}

void BrowserApp::render()
{
    if (frame_dirty_) {
        render_frame();
        render_header();
        render_content();
        xapi_RefreshPartWindow(window_, 0, 0, window_width_, window_height_);
        frame_dirty_ = false;
        header_dirty_ = false;
        content_dirty_ = false;
        need_redraw_ = false;
        return;
    }

    if (header_dirty_) {
        render_header();
        xapi_RefreshWindow(window_);
        header_dirty_ = false;
    }

    if (content_dirty_) {
        render_content();
        xapi_RefreshPartWindow(window_,
                               content_x(),
                               content_y(),
                               content_x() + content_width() + BROWSER_SCROLLBAR_WIDTH,
                               content_y() + content_height());
        content_dirty_ = false;
    }

    need_redraw_ = frame_dirty_ || header_dirty_ || content_dirty_;
}

void BrowserApp::initialize_window()
{
    g_app = this;

    XWINDOW window {};
    window.title = browser_tr("浏览器", "Browser");
    window.width = BROWSER_WIDTH;
    window.height = BROWSER_HEIGHT;
    window.sets = XWIN_NORMAL | XWIN_SUPPORT_RESIZEABLE;

    xapi_CreateWindow(&window_, &window);
    xapi_SetIcon(window_, const_cast<char *>("/system/resources/icon/terminal.png"));
    SetMsgPrcor(window_, [](unsigned long long type, unsigned long long hData, unsigned long long lData) {
        if (g_app != nullptr) {
            g_app->enqueue_message(type, hData, lData);
        }
    });

    xapi_ClipboardAttach(window_, XCLIP_STANDARD, XCLIP_FORMAT_BIT(XCLIP_TEXT));
    update_ime_context();
    render();
}

int BrowserApp::run()
{
    initialize_window();
    while (true) {
        drain_messages();
        if (load_pending_) {
            load_current_url();
        }
        if (need_redraw_) {
            render();
        }
        try { pump_resources(); }
        catch (const std::exception &error)
        {
            resource_jobs_.cancel();
            image_decode_queue_.clear();
            log_line(error.what());
            set_status(browser_tr("资源加载异常", "Resource error"));
        }
        xapi_Sleep(resources_pending() ? 1 : BROWSER_LOOP_SLEEP_MS);
    }

    return 0;
}

} // namespace

#ifndef BROWSER_APP_TESTING
static int browser_main_impl(int argc, char *argv[], char *envp[])
{
    (void)envp;

    BrowserApp app;
    if (argc > 1) app.open_initial_url(argv[1]);
    return app.run();
}

extern "C" int browser_main_cpp(int argc, char *argv[], char *envp[]) asm("_Z4mainiPPcS0_");
extern "C" int browser_main_cpp(int argc, char *argv[], char *envp[])
{
    return browser_main_impl(argc, argv, envp);
}

#endif // BROWSER_APP_TESTING
