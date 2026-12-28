#include <x3api.h>
#include <xapi_json.h>
#include <xhttp.h>
#include <xj380_i18n.h>
#include <syscall/sxah_online_account.h>
#include <fcntl.h>
#include <errno.h>
#include <sys/stat.h>
#include <unistd.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

namespace
{
constexpr char VERSION_URL[] = "https://ver-info.xj380.xingjisoft.com/version-info.json";
constexpr char TOKEN_URL[] = "https://uc.xingjisoft.com/api/v1/oauth/token";
constexpr char UPDATE_API[] = "https://cn-nb2.rains3.com/api/v1/xj380/updates/download";
constexpr char UPDATE_HOST[] = "https://xj380-update.cn-nb2.rains3.com/";
constexpr char CLIENT_ID[] = "xj380";
constexpr size_t MAX_MANIFEST = 512 * 1024;
constexpr uint64_t MAX_PACKAGE = 1024ULL * 1024ULL * 1024ULL;
constexpr unsigned char XUP_MAGIC[4] = {'7', 'X', 'U', 'P'};

struct Version
{
    unsigned major, minor, mday, patch;
};

struct Update
{
    Version version, min_from;
    bool has_min_from;
    char version_text[64];
    char min_from_text[64];
    char release_time[32];
    char description[512];
    char package_name[256];
};

HDLE window_handle = 0;
int language = XJ380_LANGUAGE_ZH_CN;
bool running = true;
char status_text[256] = {};
Update updates[64] = {};
unsigned update_count = 0;
int selected = -1;
int scroll_offset = 0;
Version current_version = {};
char current_version_text[64] = {};
char downloaded_path[256] = {};

void wipe(void *data, size_t bytes)
{
    volatile unsigned char *cursor = (volatile unsigned char *)data;
    while (bytes--) *cursor++ = 0;
}

const char *text(const char *zh, const char *en)
{
    return language == XJ380_LANGUAGE_EN_US ? en : zh;
}

void status(const char *value)
{
    snprintf(status_text, sizeof(status_text), "%s", value ? value : "");
    if (window_handle) xapi_RefreshWindow(window_handle);
}

bool parse_digits(const char **cursor, unsigned *value, char delimiter)
{
    const char *p = *cursor;
    if (*p < '0' || *p > '9') return false;
    unsigned result = 0;
    while (*p >= '0' && *p <= '9')
    {
        unsigned digit = (unsigned)(*p - '0');
        if (result > (0xffffffffu - digit) / 10) return false;
        result = result * 10 + digit;
        ++p;
    }
    if (delimiter && *p++ != delimiter) return false;
    *cursor = p;
    *value = result;
    return true;
}

bool valid_release_date(unsigned value)
{
    unsigned year = value / 10000, month = value / 100 % 100, day = value % 100;
    if (value < 10000101 || value > 99991231 || month < 1 || month > 12 || day < 1) return false;
    static const unsigned days[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    unsigned limit = days[month - 1];
    if (month == 2 && (year % 4 == 0 && (year % 100 != 0 || year % 400 == 0))) limit = 29;
    return day <= limit;
}

bool parse_version(const char *value, Version *out)
{
    if (!value || !out) return false;
    while (*value == ' ' || *value == '\t' || *value == '\r' || *value == '\n' || *value == '"') ++value;
    const char *p = value;
    Version result = {};
    if (!parse_digits(&p, &result.major, '.') || !parse_digits(&p, &result.minor, '.') ||
        !parse_digits(&p, &result.mday, '\0')) return false;
    if (*p == '-')
    {
        ++p;
        unsigned suffix = 0;
        if (!parse_digits(&p, &suffix, '\0')) return false;
        if (result.mday == 0)
        {
            if (!valid_release_date(suffix)) return false;
            result.patch = 0;
        }
        else result.patch = suffix;
    }
    if (*p && *p != '"' && *p != ',' && *p != '}' && *p != ']') return false;
    if (result.mday && (result.mday > 9999 || result.mday % 100 == 0 || result.mday % 100 > 12)) return false;
    *out = result;
    return true;
}

int compare_version(const Version &a, const Version &b)
{
    if (a.major != b.major) return a.major < b.major ? -1 : 1;
    if (a.minor != b.minor) return a.minor < b.minor ? -1 : 1;
    if (a.mday != b.mday) return a.mday < b.mday ? -1 : 1;
    if (a.patch != b.patch) return a.patch < b.patch ? -1 : 1;
    return 0;
}

void format_version(const Version &value, char *out, size_t capacity)
{
    if (!value.mday) snprintf(out, capacity, "%u.%u.0", value.major, value.minor);
    else snprintf(out, capacity, "%u.%u.%04u-%02u", value.major, value.minor, value.mday, value.patch);
}

const char *string_field(XJsonValue *object, const char *key)
{
    XJsonValue *value = xapi_jsonObjectGet(object, key);
    return value && value->type == XAPI_JSON_VALUE_STRING && value->as.stringValue ? value->as.stringValue : "";
}

bool read_file_text(const char *path, char *buffer, size_t capacity)
{
    int fd = open(path, O_RDONLY | O_NOFOLLOW);
    if (fd < 0) return false;
    size_t used = 0;
    while (used + 1 < capacity)
    {
        ssize_t got = read(fd, buffer + used, capacity - used - 1);
        if (got < 0 && errno == EINTR) continue;
        if (got <= 0) break;
        used += (size_t)got;
    }
    close(fd);
    buffer[used] = 0;
    return used + 1 < capacity;
}

bool http_text(const char *url, const char *method, const XHttpHeader *headers, unsigned header_count,
               const char *body, size_t body_bytes, size_t limit, char **out)
{
    XHttpRequestDesc descriptor = {};
    descriptor.size = sizeof(descriptor);
    descriptor.version = XHTTP_ABI_VERSION;
    descriptor.url = url;
    descriptor.method = method;
    descriptor.headers = headers;
    descriptor.header_count = header_count;
    descriptor.body = body;
    descriptor.body_bytes = body_bytes;
    descriptor.total_timeout_ms = 30000;
    descriptor.max_response_bytes = limit;
    XHttpHandle request = 0;
    if (xapi_HttpRequestStart(&descriptor, &request) < 0) return false;
    char *buffer = (char *)malloc(limit + 1);
    if (!buffer)
    {
        xapi_HttpCancel(request);
        xapi_HttpClose(request);
        return false;
    }
    size_t used = 0;
    XNetIoOptions io = {sizeof(io), XNET_ABI_VERSION, 30000, 0, 0};
    while (used < limit)
    {
        int64_t got = xapi_HttpRead(request, buffer + used, limit - used, &io);
        if (got < 0)
        {
            free(buffer);
            xapi_HttpCancel(request);
            xapi_HttpClose(request);
            return false;
        }
        if (!got) break;
        used += (size_t)got;
    }
    XHttpResponseInfo info = {};
    info.size = sizeof(info);
    info.version = XHTTP_ABI_VERSION;
    bool ok = !xapi_HttpGetResponseInfo(request, &info) && info.state == XHTTP_COMPLETE && info.status_code == 200 && used < limit;
    xapi_HttpClose(request);
    if (!ok)
    {
        free(buffer);
        return false;
    }
    buffer[used] = 0;
    *out = buffer;
    return true;
}

bool load_current_version()
{
    char json[8192] = {};
    if (!read_file_text("/config/system/system-info.json", json, sizeof(json))) return false;
    XJsonDocument document = {};
    if (xapi_parseJson(json, &document) != XAPI_JSON_PARSE_OK || !document.root || document.root->type != XAPI_JSON_VALUE_OBJECT)
        return false;
    const char *version = string_field(document.root, "system_version");
    bool ok = parse_version(version, &current_version);
    if (ok) format_version(current_version, current_version_text, sizeof(current_version_text));
    xapi_freeJsonDocument(&document);
    return ok;
}

bool load_manifest()
{
    char *body = nullptr;
    if (!http_text(VERSION_URL, nullptr, nullptr, 0, nullptr, 0, MAX_MANIFEST, &body))
    {
        status(text("无法获取版本信息。", "Unable to fetch version information."));
        return false;
    }
    XJsonDocument document = {};
    if (xapi_parseJson(body, &document) != XAPI_JSON_PARSE_OK || !document.root || document.root->type != XAPI_JSON_VALUE_OBJECT)
    {
        free(body);
        status(text("版本信息格式无效。", "Invalid version information."));
        return false;
    }
    XJsonValue *releases = xapi_jsonObjectGet(document.root, "releases");
    update_count = 0;
    if (releases && releases->type == XAPI_JSON_VALUE_ARRAY)
    {
        int release_count = xapi_jsonArraySize(releases);
        for (int r = 0; r < release_count; ++r)
        {
            XJsonValue *release = xapi_jsonArrayAt(releases, r);
            XJsonValue *versions = release && release->type == XAPI_JSON_VALUE_OBJECT ?
                                   xapi_jsonObjectGet(release, "update_version") : nullptr;
            if (!versions || versions->type != XAPI_JSON_VALUE_ARRAY) continue;
            int count = xapi_jsonArraySize(versions);
            for (int i = 0; i < count && update_count < 64; ++i)
            {
                XJsonValue *item = xapi_jsonArrayAt(versions, i);
                if (!item || item->type != XAPI_JSON_VALUE_OBJECT) continue;
                const char *version_text = string_field(item, "version");
                const char *package_name = string_field(item, "package_name");
                Version version = {}, min_from = {};
                if (!*package_name || !strcmp(package_name, "null") || !parse_version(version_text, &version)) continue;
                if (compare_version(version, current_version) <= 0) continue;
                const char *min_text = string_field(item, "min_from");
                if (*min_text && !parse_version(min_text, &min_from)) continue;
                if (*min_text && compare_version(current_version, min_from) < 0) continue;
                Update &entry = updates[update_count++];
                entry.version = version;
                entry.min_from = min_from;
                entry.has_min_from = *min_text != 0;
                snprintf(entry.version_text, sizeof(entry.version_text), "%s", version_text);
                snprintf(entry.min_from_text, sizeof(entry.min_from_text), "%s", min_text);
                snprintf(entry.release_time, sizeof(entry.release_time), "%s", string_field(item, "release_time"));
                snprintf(entry.description, sizeof(entry.description), "%s", string_field(item, "describe"));
                snprintf(entry.package_name, sizeof(entry.package_name), "%s", package_name);
            }
        }
    }
    xapi_freeJsonDocument(&document);
    free(body);
    for (unsigned i = 0; i < update_count; ++i)
        for (unsigned j = i + 1; j < update_count; ++j)
            if (compare_version(updates[j].version, updates[i].version) < 0)
            {
                Update temporary = updates[i];
                updates[i] = updates[j];
                updates[j] = temporary;
            }
    selected = update_count ? 0 : -1;
    scroll_offset = 0;
    status(update_count ? text("已找到可用更新。", "Updates are available.") :
                          text("当前没有可用更新。", "No updates are available."));
    return true;
}

bool save_account(SxahOnlineAccount *account)
{
    account->size = sizeof(*account);
    account->version = SXAH_ONLINE_VERSION;
    return enter_syscall(SXAH_ONLINE_ACCOUNT, SXAH_ONLINE_SAVE, (uint64_t)account, 0, 0, 0, 0) == 0;
}

bool load_update_token(char *token, size_t token_capacity)
{
    SxahOnlineAccount account = {};
    account.size = sizeof(account);
    account.version = SXAH_ONLINE_VERSION;
    if (enter_syscall(SXAH_ONLINE_ACCOUNT, SXAH_ONLINE_LOAD, (uint64_t)&account, 0, 0, 0, 0) < 0 || !account.refresh[0])
        return false;
    char form[320] = {};
    snprintf(form, sizeof(form), "client_id=%s&grant_type=refresh_token&refresh_token=%s", CLIENT_ID, account.refresh);
    wipe(account.refresh, sizeof(account.refresh));
    if (!save_account(&account))
    {
        wipe(form, sizeof(form));
        return false;
    }
    XHttpHeader header = {"Content-Type", "application/x-www-form-urlencoded"};
    char *body = nullptr;
    bool ok = http_text(TOKEN_URL, "POST", &header, 1, form, strlen(form), 8192, &body);
    wipe(form, sizeof(form));
    if (!ok) return false;
    XJsonDocument document = {};
    ok = xapi_parseJson(body, &document) == XAPI_JSON_PARSE_OK && document.root && document.root->type == XAPI_JSON_VALUE_OBJECT;
    const char *access = ok ? string_field(document.root, "access_token") : "";
    const char *refresh = ok ? string_field(document.root, "refresh_token") : "";
    const char *scope = ok ? string_field(document.root, "scope") : "";
    if (!*access || !*refresh || !strstr(scope, "xj380:updates")) ok = false;
    if (ok && strlen(refresh) < sizeof(account.refresh) && strlen(access) < token_capacity)
    {
        strcpy(account.refresh, refresh);
        ok = save_account(&account);
        if (ok) snprintf(token, token_capacity, "%s", access);
    }
    if (document.root) xapi_freeJsonDocument(&document);
    wipe(body, strlen(body));
    free(body);
    wipe(&account, sizeof(account));
    return ok;
}

bool safe_filename(const char *name)
{
    if (!name || !*name || strlen(name) >= 200 || strstr(name, "..") || strchr(name, '/') || strchr(name, '\\') ||
        strcasecmp(name + (strlen(name) > 4 ? strlen(name) - 4 : 0), ".xup")) return false;
    return true;
}

bool write_complete(int fd, const void *data, size_t bytes)
{
    const unsigned char *cursor = (const unsigned char *)data;
    size_t written = 0;
    while (written < bytes)
    {
        ssize_t count = write(fd, cursor + written, bytes - written);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) return false;
        written += (size_t)count;
    }
    return true;
}

bool download_package(const Update &entry, const char *access_token, char *output, size_t output_capacity)
{
    char idempotency[64];
    snprintf(idempotency, sizeof(idempotency), "xj380-update-%016llx",
             (unsigned long long)xapi_GetTimeNano());
    char request_body[256];
    snprintf(request_body, sizeof(request_body), "{\"current_version\":\"%s\",\"target_version\":\"%s\"}",
             current_version_text, entry.version_text);
    char authorization[256];
    snprintf(authorization, sizeof(authorization), "Bearer %s", access_token);
    XHttpHeader headers[3] = {{"Authorization", authorization}, {"Content-Type", "application/json"},
                              {"Idempotency-Key", idempotency}};
    char *body = nullptr;
    if (!http_text(UPDATE_API, "POST", headers, 3, request_body, strlen(request_body), 16384, &body)) return false;
    XJsonDocument document = {};
    bool ok = xapi_parseJson(body, &document) == XAPI_JSON_PARSE_OK && document.root && document.root->type == XAPI_JSON_VALUE_OBJECT;
    XJsonValue *data = ok ? xapi_jsonObjectGet(document.root, "data") : nullptr;
    const char *url = data && data->type == XAPI_JSON_VALUE_OBJECT ? string_field(data, "download_url") : "";
    const char *filename = data && data->type == XAPI_JSON_VALUE_OBJECT ? string_field(data, "filename") : entry.package_name;
    uint64_t expected_size = 0;
    bool has_expected_size = false;
    if (data && data->type == XAPI_JSON_VALUE_OBJECT)
    {
        XJsonValue *size = xapi_jsonObjectGet(data, "size");
        if (size && size->type == XAPI_JSON_VALUE_NUMBER && size->as.numberValue >= 0 &&
            size->as.numberValue <= (double)MAX_PACKAGE)
        {
            expected_size = (uint64_t)size->as.numberValue;
            has_expected_size = true;
        }
    }
    if (!*url || strncmp(url, UPDATE_HOST, strlen(UPDATE_HOST)) || !safe_filename(filename) ||
        strcmp(filename, entry.package_name)) ok = false;
    char part[256] = "/tmp/xj380-update.xup.part";
    char final[256] = "/tmp/xj380-update.xup";
    if (ok)
    {
        XHttpRequestDesc descriptor = {};
        descriptor.size = sizeof(descriptor); descriptor.version = XHTTP_ABI_VERSION; descriptor.url = url;
        descriptor.total_timeout_ms = 120000; descriptor.max_response_bytes = 0;
        XHttpHandle request = 0;
        ok = xapi_HttpRequestStart(&descriptor, &request) >= 0;
        int fd = ok ? open(part, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW, 0600) : -1;
        uint64_t total = 0;
        XNetIoOptions io = {sizeof(io), XNET_ABI_VERSION, 30000, 0, 0};
        char buffer[64 * 1024];
        while (ok && fd >= 0)
        {
            int64_t got = xapi_HttpRead(request, buffer, sizeof(buffer), &io);
            if (got < 0 || total + (uint64_t)got > MAX_PACKAGE) { ok = false; break; }
            if (!got) break;
            if (!write_complete(fd, buffer, (size_t)got)) { ok = false; break; }
            total += (uint64_t)got;
        }
        if (fd >= 0) close(fd);
        XHttpResponseInfo info = {}; info.size = sizeof(info); info.version = XHTTP_ABI_VERSION;
        if (request)
        {
            if (xapi_HttpGetResponseInfo(request, &info) || info.status_code != 200 || info.state != XHTTP_COMPLETE) ok = false;
            xapi_HttpClose(request);
        }
        if (ok && has_expected_size && total != expected_size) ok = false;
        if (ok) ok = !rename(part, final);
    }
    if (document.root) xapi_freeJsonDocument(&document);
    wipe(body, strlen(body));
    free(body);
    if (!ok) { unlink(part); return false; }
    int fd = open(final, O_RDONLY | O_NOFOLLOW);
    unsigned char header[24] = {};
    ok = fd >= 0 && read(fd, header, sizeof(header)) == (ssize_t)sizeof(header);
    if (fd >= 0) close(fd);
    unsigned package_major = 0, package_minor = 0, package_mday = 0, package_patch = 0;
    if (ok)
    {
        memcpy(&package_major, header + 8, sizeof(package_major));
        memcpy(&package_minor, header + 12, sizeof(package_minor));
        memcpy(&package_mday, header + 16, sizeof(package_mday));
        memcpy(&package_patch, header + 20, sizeof(package_patch));
    }
    if (!ok || memcmp(header, XUP_MAGIC, 4) || package_major != entry.version.major ||
        package_minor != entry.version.minor || package_mday != entry.version.mday || package_patch != entry.version.patch)
    {
        unlink(final);
        return false;
    }
    snprintf(output, output_capacity, "%s", final);
    return true;
}

void clamp_scroll()
{
    int visible = (530 - 130) / 66;
    int maximum = update_count > (unsigned)visible ? (int)update_count - visible : 0;
    if (scroll_offset < 0) scroll_offset = 0;
    if (scroll_offset > maximum) scroll_offset = maximum;
}

void draw()
{
    xapi_DrawRect(window_handle, 0, 0, 899, 599, 0xf5f7fbff, true);
    xapi_DrawTextTop(window_handle, 24, 20, (char *)text("系统联网更新", "System Updates"), 24, 0x17202aff);
    char line[256];
    snprintf(line, sizeof(line), "%s %s", text("当前版本", "Current version"), current_version_text);
    xapi_DrawTextTop(window_handle, 26, 62, line, 14, 0x536273ff);
    xapi_DrawTextTop(window_handle, 26, 92, status_text, 14, 0xb00020ff);
    clamp_scroll();
    for (unsigned i = 0; i < update_count; ++i)
    {
        int row = (int)i - scroll_offset;
        if (row < 0 || row >= 6) continue;
        unsigned y = 130 + (unsigned)row * 66;
        uint32_t background = (int)i == selected ? 0xd9eafbff : 0xffffffff;
        xapi_DrawRect(window_handle, 20, y, 880, y + 58, background, true);
        snprintf(line, sizeof(line), "%s  %s", updates[i].version_text, updates[i].release_time);
        xapi_DrawTextTop(window_handle, 34, y + 8, line, 16, 0x17202aff);
        xapi_DrawTextInRect(window_handle, 34, y + 31, 820, 22, updates[i].description, 12, 0x536273ff);
    }
    xapi_DrawRect(window_handle, 20, 540, 210, 584, 0x2f80edff, true);
    xapi_DrawTextTop(window_handle, 54, 551, (char *)text("检查更新", "Check"), 14, 0xffffffff);
    xapi_DrawRect(window_handle, 230, 540, 470, 584, 0x27ae60ff, true);
    xapi_DrawTextTop(window_handle, 264, 551, (char *)text("下载并安装", "Download and install"), 14, 0xffffffff);
    xapi_DrawRect(window_handle, 490, 540, 680, 584, 0x7f8c8dff, true);
    xapi_DrawTextTop(window_handle, 550, 551, (char *)text("关闭", "Close"), 14, 0xffffffff);
}

void run_check()
{
    status(text("正在获取版本信息...", "Fetching version information..."));
    if (!load_current_version())
        status(text("本机系统版本信息无效。", "The local system version is invalid."));
    else
        load_manifest();
    draw();
}

void run_download()
{
    if (selected < 0 || (unsigned)selected >= update_count) { status(text("请选择更新版本。", "Select an update first.")); return; }
    status(text("正在确认 XINGJI 登录状态...", "Validating XINGJI account..."));
    char token[256] = {};
    if (!load_update_token(token, sizeof(token)))
    {
        status(text("登录已失效，请重新登录 XINGJI 账户。", "XINGJI login is required."));
        draw();
        return;
    }
    status(text("正在下载更新包...", "Downloading update package..."));
    if (!download_package(updates[selected], token, downloaded_path, sizeof(downloaded_path)))
    {
        wipe(token, sizeof(token));
        status(text("更新包下载或校验失败。", "The update package failed validation."));
        draw();
        return;
    }
    wipe(token, sizeof(token));
    char *arguments[] = {(char *)"/apps/system/updater/updater.elf", downloaded_path, (char *)"--install", nullptr};
    if ((INT64)xapi_SpawnInherited(arguments[0], arguments) < 0)
    {
        unlink(downloaded_path);
        status(text("无法启动增量更新器。", "Unable to start the updater."));
        draw();
        return;
    }
    running = false;
    xapi_CloseWindow(window_handle);
}

void message(UINT64 type, UINT64 high, UINT64 low)
{
    if (type == MSG_CLOSE) { running = false; xapi_CloseWindow(window_handle); return; }
    if (type == MSG_ROLLER)
    {
        scroll_offset -= (int)high;
        clamp_scroll();
        draw();
        return;
    }
    if (type == MSG_RESIZE) { draw(); return; }
    if (type != MSG_LBUTTON) return;
    int x = (int)high, y = (int)low;
    if (y >= 540 && y < 590)
    {
        if (x < 220) run_check();
        else if (x < 480) run_download();
        else { running = false; xapi_CloseWindow(window_handle); }
        return;
    }
    if (y >= 130 && y < 530)
    {
        int row = (y - 130) / 66 + scroll_offset;
        if (row >= 0 && row < (int)update_count)
        {
            selected = row;
            draw();
        }
    }
}
}

extern "C" int main(int argc, char **argv, char **envp)
{
    (void)argc; (void)argv; (void)envp;
    language = xapi_GetLanguage();
    snprintf(status_text, sizeof(status_text), "%s", text("准备检查更新。", "Ready to check for updates."));
    XWINDOW description = {900, 600, (char *)text("系统联网更新", "System Updates"), XWIN_NORMAL | XWIN_CLIENT_CLOSE_REQUEST};
    xapi_CreateWindow(&window_handle, &description);
    if (!window_handle) return 1;
    SetMsgPrcor(window_handle, message);
    draw();
    run_check();
    while (running) xapi_Sleep(50);
    return 0;
}
