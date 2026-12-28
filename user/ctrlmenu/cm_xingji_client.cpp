#include <errno.h>
#include <krlibc.h>
#include <syscall/sxah_online_account.h>
#include <x3api.h>
#include <xapi_json.h>
#include <xhttp.h>

#include "cm_proto.h"
#include "cm_xingji_client.h"

extern "C" long long xapi_worker_spawn(void *, void (*)(void *), void *, int *);

namespace {
#define UC_ORIGIN "https://uc.xingjisoft.com"
#define UC_CLIENT "xj380"
constexpr uint64_t SECOND       = 1000000000ULL;
constexpr char     verify_url[] = UC_ORIGIN "/oauth/device";
constexpr char     client[]     = "client_id=" UC_CLIENT;
enum Request
{
    IDLE,
    START,
    POLL,
    PING,
    REFRESH,
    PROFILE,
    REGISTER,
    AVATAR
};
SxahOnlineAccount record;
XingjiView        view;
char              access_token[128], device_code[128];
uint64_t          expiry, next_poll, interval, retry_at, access_until;
bool              on_page, corrupt;
Request           pending;

SxahOnlineAvatar avatar;
char             avatar_path[sizeof(avatar.path)];

bool valid_avatar_path(const char *path)
{
    constexpr char prefix[] = "/api/v1/avatars/";
    if (strncmp(path, prefix, sizeof(prefix) - 1)) return false;
    const char *id = path + sizeof(prefix) - 1;
    if (strlen(id) != 36) return false;
    for (int i = 0; i < 36; ++i)
    {
        if (i == 8 || i == 13 || i == 18 || i == 23)
        {
            if (id[i] != '-') return false;
        }
        else if (!(id[i] >= '0' && id[i] <= '9') && !(id[i] >= 'a' && id[i] <= 'f'))
            return false;
    }
    return true;
}

int64_t sxah_avatar(uint32_t operation)
{
    avatar.size     = sizeof(avatar);
    avatar.version  = SXAH_ONLINE_VERSION;
    avatar.revision = record.revision;
    strcpy(avatar.subject, record.subject);
    return (int64_t)enter_syscall(SXAH_ONLINE_ACCOUNT, operation, (uint64_t)&avatar, 0, 0, 0, 0);
}

void load_avatar()
{
    avatar = {};
    if (!record.refresh[0] || !record.subject[0]) return;
    if (sxah_avatar(SXAH_ONLINE_AVATAR_LOAD) || !valid_avatar_path(avatar.path)) avatar = {};
}

void clear_avatar()
{
    avatar         = {};
    avatar_path[0] = 0;
}

void save_avatar(const XingjiAvatar &image)
{
    strcpy(avatar.path, avatar_path);
    avatar.image = image;
    if (sxah_avatar(SXAH_ONLINE_AVATAR_SAVE) == -ESTALE) clear_avatar();
}

int64_t sxah_online_account(uint32_t operation)
{
    record.size    = sizeof(record);
    record.version = SXAH_ONLINE_VERSION;
    return (int64_t)enter_syscall(SXAH_ONLINE_ACCOUNT, operation, (uint64_t)&record, 0, 0, 0, 0);
}

void wipe(void *data, size_t bytes)
{
    volatile unsigned char *p = (volatile unsigned char *)data;
    while (bytes--)
        *p++ = 0;
}

struct Response
{
    XHttpHandle  handle;
    int          tid;
    unsigned     status, retry;
    char         body[8192];
    XingjiAvatar image;
};

Response response;
alignas(16) unsigned char stack[384 * 1024];

// One bounded exchange at a time. The worker owns the response until
// CLONE_CHILD_CLEARTID. It never touches the UI, credentials or paint state.
size_t receive_body(void *buffer, size_t capacity)
{
    XNetIoOptions io    = {sizeof(io), XNET_ABI_VERSION, -1, 0, 0};
    size_t        bytes = 0;
    while (bytes < capacity)
    {
        size_t chunk = capacity - bytes;
        if (chunk > XNET_MAX_TRANSFER_BYTES) chunk = XNET_MAX_TRANSFER_BYTES;
        int64_t n = xapi_HttpRead(response.handle, (uint8_t *)buffer + bytes, chunk, &io);
        if (n < 0) return capacity;
        if (!n) break;
        bytes += (size_t)n;
    }
    return bytes;
}

void receive_response(void *image)
{
    const size_t capacity = image ? XINGJI_AVATAR_LIMIT + 1 : sizeof(response.body);
    uint8_t     *body     = image ? (uint8_t *)malloc(capacity) : (uint8_t *)response.body;
    if (!body) return;
    size_t            bytes = receive_body(body, capacity);
    XHttpResponseInfo info  = {};
    info.size               = sizeof(info);
    info.version            = XHTTP_ABI_VERSION;
    bool complete =
        bytes < capacity && !xapi_HttpGetResponseInfo(response.handle, &info) && info.state == XHTTP_COMPLETE;
    if (image)
    {
        if (complete && info.status_code == 200 && xingji_decode_avatar(body, bytes, *(XingjiAvatar *)image))
            response.status = 200;
        free(body);
        return;
    }
    if (!complete || memchr(response.body, 0, bytes)) return;
    response.status = info.status_code;
    if (info.status_code == 429)
    {
        char     seconds[16] = {};
        uint32_t required    = 0;
        if (!xapi_HttpGetHeader(response.handle, "Retry-After", 0, seconds, sizeof(seconds), &required))
        {
            for (const char *p = seconds; *p && *p >= '0' && *p <= '9' && response.retry < 86400; ++p)
                response.retry = response.retry * 10 + *p - '0';
        }
        if (!response.retry) response.retry = 60;
    }
}

void close_request()
{
    if (response.handle)
    {
        if (__atomic_load_n(&response.tid, __ATOMIC_ACQUIRE)) xapi_HttpCancel(response.handle);
        while (__atomic_load_n(&response.tid, __ATOMIC_ACQUIRE))
            xapi_Sleep(1);
        xapi_HttpClose(response.handle);
        wipe(stack, sizeof(stack));
    }
    pending = IDLE;
}

void request(Request kind, const char *url, const char *body = NULL)
{
    // A profile refresh or a new login always supersedes an optional image.
    if (pending == AVATAR)
    {
        close_request();
        avatar_path[0] = 0;
    }
    char             authorization[160] = {};
    XHttpHeader      headers[2];
    XHttpRequestDesc desc   = {};
    desc.size               = sizeof(desc);
    desc.version            = XHTTP_ABI_VERSION;
    desc.url                = url;
    desc.total_timeout_ms   = 15000;
    desc.max_response_bytes = kind == AVATAR ? XINGJI_AVATAR_LIMIT : sizeof(response.body) - 1;
    desc.headers            = headers;
    if (kind == REGISTER || kind == PROFILE)
    {
        snprintf(authorization, sizeof(authorization), "Bearer %s", access_token);
        headers[desc.header_count++] = {"Authorization", authorization};
    }
    if (body)
    {
        desc.method                  = "POST";
        headers[desc.header_count++] = {"Content-Type",
                                        kind == REGISTER ? "application/json" : "application/x-www-form-urlencoded"};
        desc.body                    = body;
        desc.body_bytes              = strlen(body);
    }
    pending       = kind;
    response      = {};
    view.busy     = kind != AVATAR;
    int64_t error = xapi_HttpRequestStart(&desc, &response.handle);
    wipe(authorization, sizeof(authorization));
    if (error) return; // Collected as a transport failure by the next tick.
    response.tid = 1;
    void *image  = kind == AVATAR ? &response.image : NULL;
    if (xapi_worker_spawn(stack + sizeof(stack), receive_response, image, &response.tid) < 0) response.tid = 0;
}

const char *field(XJsonValue *object, const char *key)
{
    XJsonValue *value = xapi_jsonObjectGet(object, key);
    return value && value->type == XAPI_JSON_VALUE_STRING ? value->as.stringValue : "";
}

uint64_t number(XJsonValue *object, const char *key, uint64_t maximum)
{
    XJsonValue *v = xapi_jsonObjectGet(object, key);
    if (!v || v->type != XAPI_JSON_VALUE_NUMBER) return 0;
    double n = v->as.numberValue;
    return n >= 1 && n <= maximum && (uint64_t)n == n ? (uint64_t)n : 0;
}

// UserCenter issues URL-safe unpadded tokens. Reject anything else before
// using values in form fields or Authorization headers.
bool identifier(const char *text, size_t capacity)
{
    if (!text[0] || strlen(text) >= capacity) return false;
    for (const char *p = text; *p; ++p)
        if (!((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') || *p == '_' ||
              *p == '-' || *p == '.'))
            return false;
    return true;
}

void publish()
{
    wipe(view.username, sizeof(view.username));
    wipe(view.subject, sizeof(view.subject));
    strcpy(view.username, record.username);
    strcpy(view.subject, record.subject);
    view.registered_at = record.registered_at;
    view.can_refresh   = record.refresh[0] != 0;
    view.can_clear     = corrupt || view.can_refresh || record.subject[0];
}

void finish(const char *status)
{
    view.status = status;
    view.busy = view.authorizing = false;
    wipe(device_code, sizeof(device_code));
    wipe(view.code, sizeof(view.code));
    publish();
}

bool load()
{
    wipe(&record, sizeof(record));
    int64_t error = sxah_online_account(SXAH_ONLINE_LOAD);
    corrupt       = error == -EBADMSG;
    if (error)
    {
        finish("ctrlmenu.online.storage");
        return false;
    }
    publish();
    return true;
}

bool save()
{
    if (!sxah_online_account(SXAH_ONLINE_SAVE))
    {
        publish();
        return true;
    }
    wipe(access_token, sizeof(access_token));
    view.connected = false;
    load();
    finish("ctrlmenu.online.storage");
    return false;
}

void profile()
{
    view.status = "ctrlmenu.online.checking";
    request(PROFILE, UC_ORIGIN "/api/v1/oauth/userinfo");
}

void register_device()
{
    if (sxah_online_account(SXAH_ONLINE_INSTALLATION))
    {
        finish("ctrlmenu.online.device_error");
        return;
    }
    const char hex[]    = "0123456789abcdef";
    char       uuid[37] = {};
    int        j        = 0;
    for (int i = 0; i < 16; ++i)
    {
        if (i == 4 || i == 6 || i == 8 || i == 10) uuid[j++] = '-';
        uuid[j++] = hex[record.installation[i] >> 4];
        uuid[j++] = hex[record.installation[i] & 15];
    }
    char body[160];
    snprintf(body, sizeof(body), "{\"installation_id\":\"%s\",\"name\":\"XJ380 Computer\",\"platform\":\"XJ380\"}",
             uuid);
    view.status = "ctrlmenu.online.registering";
    request(REGISTER, UC_ORIGIN "/api/v1/devices", body);
}

void reauthorize()
{
    wipe(access_token, sizeof(access_token));
    view.connected = false;
    if (record.refresh[0])
    {
        wipe(record.refresh, sizeof(record.refresh));
        if (!save()) return;
    }
    finish("ctrlmenu.online.expired");
}

void token_request(bool refresh)
{
    char form[320] = {};
    if (refresh)
    {
        if (!identifier(record.refresh, sizeof(record.refresh))) return reauthorize();
        snprintf(form, sizeof(form), "%s&grant_type=refresh_token&refresh_token=%s", client, record.refresh);
        // This grant rotates on every use. Persist the claim BEFORE sending.
        // A crash or an ambiguous timeout must never cause a replay on boot.
        wipe(record.refresh, sizeof(record.refresh));
        if (!save())
        {
            wipe(form, sizeof(form));
            return;
        }
        // Continue displaying the identity while its single-use credential
        // is in flight. The busy state still prevents a second refresh.
        view.can_refresh = true;
    }
    else
        snprintf(form, sizeof(form),
                 "%s&grant_type=urn%%3Aietf%%3Aparams%%3Aoauth%%3Agrant-type%%3Adevice_code&device_code=%s", client,
                 device_code);
    request(refresh ? REFRESH : POLL, UC_ORIGIN "/api/v1/oauth/token", form);
    wipe(form, sizeof(form));
}

bool scope_contains(const char *scope, const char *wanted)
{
    if (!scope || !wanted || !*wanted) return false;
    size_t wanted_length = strlen(wanted);
    const char *cursor = scope;
    while (*cursor)
    {
        while (*cursor == ' ' || *cursor == '\t') cursor++;
        const char *end = cursor;
        while (*end && *end != ' ' && *end != '\t') end++;
        if ((size_t)(end - cursor) == wanted_length && !strncmp(cursor, wanted, wanted_length)) return true;
        cursor = end;
    }
    return false;
}

void accept_tokens(XJsonValue *data, bool fresh, uint64_t now)
{
    const char *first = field(data, "access_token"), *second = field(data, "refresh_token");
    const char *scope    = field(data, "scope");
    uint64_t    lifetime = number(data, "expires_in", 86400);
    if (!identifier(first, sizeof(access_token)) || !identifier(second, sizeof(record.refresh)) ||
        strcmp(field(data, "token_type"), "Bearer") || !lifetime ||
        !scope_contains(scope, "profile") || !scope_contains(scope, "devices:register") ||
        !scope_contains(scope, "xj380:updates"))
        return reauthorize();
    if (fresh)
    {
        uint64_t revision = record.revision;
        wipe(&record, sizeof(record));
        record.revision = revision;
    }
    strcpy(record.refresh, second);
    if (!save()) return;
    if (fresh) clear_avatar();
    wipe(access_token, sizeof(access_token));
    strcpy(access_token, first);
    access_until = now + lifetime * SECOND;
    wipe(device_code, sizeof(device_code));
    wipe(view.code, sizeof(view.code));
    view.authorizing = false;
    profile();
}

void complete(Request kind, unsigned status, XJsonValue *data, uint64_t now)
{
    const char *error = field(data, "error");
    if (kind == POLL && (!status || status >= 500 || status == 429 || !strcmp(error, "authorization_pending") ||
                         !strcmp(error, "slow_down")))
    {
        if (!status || status >= 500 || !strcmp(error, "slow_down")) interval += 5 * SECOND;
        next_poll = now + interval;
        if (next_poll < retry_at) next_poll = retry_at;
        return;
    }
    if (kind == REFRESH && status != 200) return reauthorize();
    if (kind == REGISTER && status != 200 && status != 201)
    {
        if (status == 401 || status == 403) return reauthorize();
        return finish("ctrlmenu.online.device_error");
    }
    if (status == 429) return finish("ctrlmenu.online.limited");
    if (!status || status >= 500)
        return finish(status == 503 ? "ctrlmenu.online.unavailable" : "ctrlmenu.online.offline");
    if (kind == START && (status == 404 || !strcmp(error, "invalid_client") || !strcmp(error, "invalid_scope")))
        return finish("ctrlmenu.online.unavailable");
    if (!strcmp(error, "access_denied")) return finish("ctrlmenu.online.denied");
    if (!strcmp(error, "expired_token") || !strcmp(error, "invalid_grant")) return finish("ctrlmenu.online.timeout");
    if (kind == PROFILE && status == 401) return reauthorize();
    if (!data || (status != 200 && !(kind == REGISTER && status == 201)))
    {
        if (kind == REFRESH) return reauthorize();
        return finish("ctrlmenu.online.invalid");
    }
    switch (kind)
    {
    case START: {
        const char *code = field(data, "device_code"), *short_code = field(data, "user_code");
        uint64_t    lifetime = number(data, "expires_in", 3600);
        interval             = number(data, "interval", 3600) * SECOND;
        if (!identifier(code, sizeof(device_code)) || !identifier(short_code, sizeof(view.code)) ||
            strcmp(field(data, "verification_uri"), verify_url) || !lifetime || !interval)
            return finish("ctrlmenu.online.invalid");
        strcpy(device_code, code);
        strcpy(view.code, short_code);
        expiry       = now + lifetime * SECOND;
        next_poll    = now + interval;
        view.seconds = (unsigned)lifetime;
        return;
    }
    case PING:
        if (!strcmp(field(data, "data"), "pong")) return token_request(true);
        return finish("ctrlmenu.online.invalid");
    case POLL:
    case REFRESH: return accept_tokens(data, kind == POLL, now);
    case PROFILE: {
        const char *subject = field(data, "sub"), *name = field(data, "username");
        if (!identifier(subject, sizeof(record.subject)) || !*name || strlen(name) >= sizeof(record.username) ||
            (record.subject[0] && strcmp(record.subject, subject)))
            return reauthorize();
        if (strcmp(record.username, name) || !record.subject[0])
        {
            strcpy(record.subject, subject);
            strcpy(record.username, name);
            if (!save()) return;
        }
        view.connected   = true;
        const char *path = field(data, "avatar_url");
        if (strcmp(path, avatar.path) || (avatar.subject[0] && strcmp(subject, avatar.subject)))
        {
            bool was_cached = avatar.path[0];
            clear_avatar();
            if (was_cached) sxah_avatar(SXAH_ONLINE_AVATAR_SAVE);
            if (valid_avatar_path(path)) strcpy(avatar_path, path);
        }
        if (!record.device[0]) return register_device();
        return finish("ctrlmenu.online.registered");
    }
    case REGISTER: {
        const char *id        = field(data, "id");
        uint64_t    timestamp = number(data, "registered_at", 253402300799ULL);
        if (!identifier(id, sizeof(record.device)) || !timestamp || strcmp(field(data, "client_id"), UC_CLIENT) ||
            strcmp(field(data, "platform"), "XJ380"))
            return finish("ctrlmenu.online.device_error");
        strcpy(record.device, id);
        record.registered_at = timestamp;
        if (save()) finish("ctrlmenu.online.registered");
        return;
    }
    default: return;
    }
}
} // namespace

const XingjiView &xingji_view()
{
    return view;
}

const XingjiAvatar *xingji_avatar()
{
    if (!view.can_refresh || !avatar.path[0] || strcmp(avatar.subject, view.subject)) return nullptr;
    return &avatar.image;
}

const char *xingji_verification_url()
{
    return verify_url;
}

void xingji_init()
{
    if (!load()) return;
    load_avatar();
    finish(view.can_refresh ? "ctrlmenu.online.cached"
           : view.can_clear ? "ctrlmenu.online.expired"
                            : "ctrlmenu.online.description");
}

void xingji_login()
{
    if (view.busy || view.throttled || view.can_refresh) return;
    view.status      = "ctrlmenu.online.checking";
    view.authorizing = true;
    request(START, UC_ORIGIN "/api/v1/oauth/device_authorization",
            "client_id=" UC_CLIENT "&scope=profile%20devices%3Aregister%20xj380%3Aupdates");
}

void xingji_cancel()
{
    if (!view.authorizing) return;
    close_request();
    wipe(&response, sizeof(response));
    finish(view.can_clear ? "ctrlmenu.online.expired" : "ctrlmenu.online.description");
}

void xingji_refresh()
{
    if (view.busy || !view.can_refresh || view.throttled) return;
    view.status    = "ctrlmenu.online.checking";
    view.connected = false;
    if (*access_token && ctrlmenu_clock_ns() + 5 * SECOND < access_until) return profile();
    // An offline machine must not consume its single-use refresh credential.
    request(PING, UC_ORIGIN "/api/v1/ping");
}

void xingji_logout()
{
    if (view.busy) return;
    if (pending == AVATAR)
    {
        close_request();
        avatar_path[0] = 0;
    }
    wipe(access_token, sizeof(access_token));
    view.connected = false;
    if (sxah_online_account(SXAH_ONLINE_CLEAR))
    {
        load();
        return finish("ctrlmenu.online.storage");
    }
    corrupt = false;
    clear_avatar();
    finish("ctrlmenu.online.description");
}

void xingji_close()
{
    close_request();
    wipe(&response, sizeof(response));
    wipe(&record, sizeof(record));
    wipe(access_token, sizeof(access_token));
    wipe(device_code, sizeof(device_code));
    clear_avatar();
    view    = {};
    on_page = false;
}

bool xingji_tick(uint64_t now, bool visible)
{
    bool changed = false;
    if (visible && !on_page && !view.busy)
    {
        uint64_t revision = record.revision;
        if (load())
        {
            if (revision != record.revision)
            {
                if (pending == AVATAR) close_request();
                avatar_path[0] = 0;
                load_avatar();
                wipe(access_token, sizeof(access_token));
                view.connected = false;
                finish(view.can_clear ? "ctrlmenu.online.expired" : "ctrlmenu.online.description");
            }
            if (view.can_refresh && !view.connected) xingji_refresh();
        }
        changed = true;
    }
    on_page = visible;
    if (view.throttled && now >= retry_at)
    {
        view.throttled = false;
        changed        = true;
    }
    if (view.authorizing && view.code[0])
    {
        if (now >= expiry)
        {
            xingji_cancel();
            finish("ctrlmenu.online.timeout");
            return true;
        }
        unsigned seconds  = (unsigned)((expiry - now + SECOND - 1) / SECOND);
        changed          |= seconds != view.seconds;
        view.seconds      = seconds;
        if (pending == IDLE && now >= next_poll) token_request(false);
    }
    if (pending != IDLE && !__atomic_load_n(&response.tid, __ATOMIC_ACQUIRE))
    {
        Request kind = pending;
        close_request();
        if (kind == AVATAR)
        {
            if (response.status == 200 && view.connected && view.can_refresh && avatar_path[0])
                save_avatar(response.image);
            avatar_path[0] = 0;
            return true;
        }
        XJsonDocument doc = {};
        if (response.status) xapi_parseJson(response.body, &doc);
        wipe(response.body, sizeof(response.body));
        if (response.status == 429)
        {
            retry_at       = now + response.retry * SECOND;
            view.throttled = true;
        }
        complete(kind, response.status, doc.root, now);
        const char *secrets[] = {"access_token", "refresh_token", "device_code"};
        for (const char *key : secrets)
        {
            XJsonValue *value = xapi_jsonObjectGet(doc.root, key);
            if (value && value->type == XAPI_JSON_VALUE_STRING)
                wipe(value->as.stringValue, strlen(value->as.stringValue));
        }
        xapi_freeJsonDocument(&doc);
        // Finish device registration first. An optional public image must
        // never block the account buttons or invalidate the OAuth session.
        if (pending == IDLE && view.connected && view.can_refresh && avatar_path[0])
        {
            char url[sizeof(UC_ORIGIN) + sizeof(avatar_path)];
            snprintf(url, sizeof(url), "%s%s", UC_ORIGIN, avatar_path);
            request(AVATAR, url);
        }
        changed = true;
    }
    if (visible && !view.busy && view.connected && view.can_refresh && !view.throttled && now >= access_until)
    {
        view.connected = false;
        xingji_refresh();
        changed = true;
    }
    return changed;
}
