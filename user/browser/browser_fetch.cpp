#include "browser_fetch.h"
#include "browser_http_bridge.h"

#include <cctype>
#include <new>
#include <string>

namespace
{

constexpr long long FETCH_CANCELLED = -125;
constexpr long long FETCH_AGAIN = -11;
constexpr long long FETCH_ACCESS = -13;
constexpr long long FETCH_TIMEOUT = -110;
constexpr long long FETCH_TOO_LARGE = -90;
constexpr unsigned int TLS_FAILURE_TRUST = 1;
constexpr unsigned int HTTP_COMPLETE = 5;
constexpr unsigned int HTTP_FAILED = 6;

static std::string trim_copy(const std::string &value)
{
    std::size_t start = 0, end = value.size();
    while (start < end && std::isspace(static_cast<unsigned char>(value[start]))) ++start;
    while (end > start && std::isspace(static_cast<unsigned char>(value[end - 1]))) --end;
    return value.substr(start, end - start);
}

static std::string lower_copy(std::string value)
{
    for (char &ch : value) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    return value;
}

static bool normalize_url(const std::string &input, std::string &url)
{
    std::string text = trim_copy(input);
    if (text.empty() || text.size() >= 4096) return false;
    if (text.find("://") == std::string::npos) text = "https://" + text;
    const std::size_t scheme_end = text.find("://");
    const std::string scheme = lower_copy(text.substr(0, scheme_end));
    if (scheme != "http" && scheme != "https") return false;
    text.replace(0, scheme_end, scheme);
    const std::size_t authority = scheme_end + 3;
    const std::size_t path = text.find_first_of("/?#", authority);
    const std::size_t fragment = text.find('#', authority);
    const std::size_t end = fragment == std::string::npos ? text.size() : fragment;
    static const char hex[] = "0123456789ABCDEF";
    url.clear();
    for (std::size_t i = 0; i < end; ++i)
    {
        const unsigned char ch = static_cast<unsigned char>(text[i]);
        if (ch < 32 || ch == 127) return false;
        const bool in_path = path != std::string::npos && i >= path;
        if (ch >= 128 || ch == ' ')
        {
            // DNS names require IDNA. UTF-8 path/query bytes can be encoded
            // losslessly without changing existing percent escapes.
            if (!in_path) return false;
            url.push_back('%');
            url.push_back(hex[ch >> 4]);
            url.push_back(hex[ch & 15]);
        }
        else
            url.push_back(static_cast<char>(ch));
        if (url.size() >= 4096) return false;
    }
    return true;
}

static void parse_content_type(const std::string &header, BrowserFetchResult &result)
{
    const std::size_t semicolon = header.find(';');
    result.content_type = lower_copy(trim_copy(header.substr(0, semicolon)));
    std::size_t pos = semicolon;
    while (pos != std::string::npos && pos < header.size())
    {
        ++pos;
        const std::size_t key_start = pos;
        while (pos < header.size() && header[pos] != '=' && header[pos] != ';') ++pos;
        const std::string key = lower_copy(trim_copy(header.substr(key_start, pos - key_start)));
        if (pos == header.size()) break;
        if (header[pos] != '=') continue;
        ++pos;
        while (pos < header.size() && std::isspace(static_cast<unsigned char>(header[pos]))) ++pos;
        std::string value;
        if (pos < header.size() && (header[pos] == '\'' || header[pos] == '"'))
        {
            const char quote = header[pos++];
            bool closed = false;
            while (pos < header.size())
            {
                char ch = header[pos++];
                if (ch == quote) { closed = true; break; }
                if (ch == '\\' && pos < header.size()) ch = header[pos++];
                value.push_back(ch);
            }
            if (!closed) break;
            while (pos < header.size() && std::isspace(static_cast<unsigned char>(header[pos]))) ++pos;
            if (pos < header.size() && header[pos] != ';') break;
        }
        else
        {
            const std::size_t begin = pos;
            while (pos < header.size() && header[pos] != ';') ++pos;
            value = trim_copy(header.substr(begin, pos - begin));
        }
        if (key == "charset")
        {
            result.charset = lower_copy(trim_copy(value));
            return;
        }
        if (pos >= header.size()) break;
    }
}

class HttpRequest
{
public:
    HttpRequest() = default;
    HttpRequest(const HttpRequest &) = delete;
    HttpRequest &operator=(const HttpRequest &) = delete;
    BrowserHttpHandle handle = 0;
    ~HttpRequest() { close(); }
    void close()
    {
        if (handle) browser_http_close(handle);
        handle = 0;
    }
};

static void fail(BrowserFetchResult &result, long long code, unsigned int tls_failure = 0)
{
    result.ok = false;
    result.error_code = code;
    result.cancelled = code == FETCH_CANCELLED;
    if (result.cancelled) result.error = "请求已取消";
    else if (code == FETCH_TIMEOUT) result.error = "请求超时";
    else if (code == FETCH_TOO_LARGE) result.error = "响应超过大小限制";
    else if (tls_failure == TLS_FAILURE_TRUST) result.error = "TLS CA 证书包不可用或访问被拒绝";
    else if (tls_failure == 2) result.error = "TLS 证书验证失败";
    else if (tls_failure == 4) result.error = "系统时间无效，无法验证 TLS 证书";
    else result.error = "网络请求失败 (" + std::to_string(code) + ")";
    result.body.clear();
}

static bool keep_running(const BrowserFetchOptions &options)
{
    return !options.keep_running || options.keep_running(options.user_data);
}

static long long read_header(BrowserHttpHandle handle, const char *name, std::string &value)
{
    unsigned int required = 0;
    long long error = browser_http_header(handle, name, nullptr, 0, &required);
    if (error == -2) return 0;
    if (error < 0) return error;
    if (!required || required > 8193) return FETCH_TOO_LARGE;
    value.resize(required);
    error = browser_http_header(handle, name, &value[0], required, &required);
    if (error < 0) return error;
    value.resize(required - 1);
    return 0;
}

} // namespace

BrowserFetchResult browser_fetch_url(const std::string &input_url, const BrowserFetchOptions &options)
{
    BrowserFetchResult result;
    HttpRequest request;
    try
    {
        std::string url;
        if (!normalize_url(input_url, url) || !options.max_response_bytes)
        {
            fail(result, -22);
            result.error = "URL 无效或协议不支持";
            return result;
        }
        const unsigned long long started = browser_http_now_ms();
        if (started == ~0ULL) { fail(result, -5); return result; }
        bool authorized = false;
        char ca_file[128] = {};
        for (;;)
        {
            if (!keep_running(options)) { fail(result, FETCH_CANCELLED); return result; }
            const unsigned long long now = browser_http_now_ms();
            if (now == ~0ULL || now < started) { fail(result, -5); return result; }
            if (now - started >= 30000) { fail(result, FETCH_TIMEOUT); return result; }
            long long error = browser_http_start(url.c_str(), options.max_response_bytes,
                                                  static_cast<unsigned int>(30000 - (now - started)),
                                                  authorized ? ca_file : nullptr, &request.handle);
            if (error < 0) { fail(result, error); return result; }
            result.body.clear();
            char buffer[4096];
            while (true)
            {
                if (!keep_running(options))
                {
                    browser_http_cancel(request.handle);
                    fail(result, FETCH_CANCELLED);
                    return result;
                }
                const long long count = browser_http_read(request.handle, buffer, sizeof(buffer));
                if (count > 0)
                {
                    if (static_cast<unsigned long long>(count) > sizeof(buffer) ||
                        static_cast<unsigned long long>(count) > options.max_response_bytes - result.body.size())
                    {
                        browser_http_cancel(request.handle);
                        fail(result, FETCH_TOO_LARGE);
                        return result;
                    }
                    result.body.append(buffer, static_cast<std::size_t>(count));
                    continue;
                }
                if (count != FETCH_AGAIN)
                {
                    error = count;
                    break;
                }
                error = browser_http_step(request.handle);
                if (error < 0) break;
                browser_http_pause();
            }
            BrowserHttpInfo info = {};
            const long long info_error = browser_http_info(request.handle, &info);
            if (info_error < 0) { fail(result, info_error); return result; }
            result.status_code = static_cast<int>(info.status_code);
            result.final_url = info.final_url;
            if (info.state == HTTP_FAILED && info.result < 0) error = info.result;
            if (error < 0)
            {
                if (error == FETCH_ACCESS && info.tls_failure == TLS_FAILURE_TRUST && !authorized)
                {
                    // Native TLS deliberately never prompts. Preserve browser
                    // consent for trust-file denial, never certificate failure
                    // or a prohibited HTTPS -> HTTP downgrade.
                    request.close();
                    if (!keep_running(options)) { fail(result, FETCH_CANCELLED); return result; }
                    error = browser_http_authorize_ca(ca_file, sizeof(ca_file));
                    if (error < 0) { fail(result, error, TLS_FAILURE_TRUST); return result; }
                    authorized = true;
                    continue;
                }
                fail(result, error, info.tls_failure);
                return result;
            }
            if (info.state != HTTP_COMPLETE)
            {
                fail(result, -71);
                return result;
            }
            std::string content_type, content_encoding;
            error = read_header(request.handle, "Content-Type", content_type);
            if (!error) error = read_header(request.handle, "Content-Encoding", content_encoding);
            if (error < 0) { fail(result, error); return result; }
            if (!content_encoding.empty() && lower_copy(trim_copy(content_encoding)) != "identity")
            {
                fail(result, -95);
                result.error = "不支持的内容编码：" + content_encoding;
                return result;
            }
            parse_content_type(content_type, result);
            result.ok = true;
            return result;
        }
    }
    catch (const std::bad_alloc &)
    {
        browser_http_cancel(request.handle);
        fail(result, -12);
        return result;
    }
}
