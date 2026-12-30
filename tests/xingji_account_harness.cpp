#include "cm_xingji_client.h"
#include "xapi_json.h"
#include "xhttp.h"
#include <cassert>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "json.inc"

static uint64_t clock_now;
static uint64_t ctrlmenu_clock_ns()
{
    return clock_now;
}
static void xapi_Sleep(int)
{
    abort();
}
static SxahOnlineAccount disk;
static SxahOnlineAvatar  cache;
static std::string       url, payload, auth;
static int               requests, registrations;
static bool              error_on_write;

static uint64_t enter_syscall(uint64_t number, uint64_t op, uint64_t address, uint64_t arg3, uint64_t arg4,
                              uint64_t arg5, uint64_t arg6)
{
    static_assert(SXAH_ONLINE_ACCOUNT == 128956723895689218ULL, "Private syscall number");
    assert(number == SXAH_ONLINE_ACCOUNT && !arg3 && !arg4 && !arg5 && !arg6);
    if (op == SXAH_ONLINE_AVATAR_LOAD || op == SXAH_ONLINE_AVATAR_SAVE)
    {
        auto *value = (SxahOnlineAvatar *)address;
        assert(value->size == sizeof(*value) && value->version == SXAH_ONLINE_VERSION);
        if (value->revision != disk.revision || strcmp(value->subject, disk.subject)) return -ESTALE;
        if (op == SXAH_ONLINE_AVATAR_SAVE)
            cache = *value;
        else if (!cache.path[0] || strcmp(cache.subject, value->subject))
            return -ENOENT;
        else
            *value = cache;
        return 0;
    }
    assert(op >= SXAH_ONLINE_LOAD && op <= SXAH_ONLINE_CLEAR);
    auto *value = (SxahOnlineAccount *)address;
    assert(value && value->size == sizeof(*value) && value->version == SXAH_ONLINE_VERSION);
    if (op == SXAH_ONLINE_LOAD)
        *value = disk;
    else if (op == SXAH_ONLINE_INSTALLATION)
        value->installation[6] = 0x40, value->installation[8] = 0x80;
    else
    {
        if (value->revision != disk.revision) return -ESTALE;
        if (error_on_write) return -EIO;
        if (op == SXAH_ONLINE_CLEAR)
        {
            cache           = {};
            *value          = {};
            value->revision = disk.revision;
        }
        ++value->revision;
        disk = *value;
    }
    return 0;
}

extern "C" XNetResult xapi_HttpRequestStart(const XHttpRequestDesc *request, XHttpHandle *handle)
{
    assert(!request->max_redirects && request->total_timeout_ms > 0);
    url = request->url;
    assert(url.find("https://uc.xingjisoft.com/api/v1/") == 0);
    auth.clear();
    for (unsigned i = 0; i < request->header_count; ++i)
        if (!strcmp(request->headers[i].name, "Authorization")) auth = request->headers[i].value;
    payload = request->body ? (const char *)request->body : "";
    if (url.find("/devices") != std::string::npos) ++registrations;
    *handle = ++requests;
    return 0;
}

static int *thread_id;
static void (*worker)(void *);
static void         *worker_context;
static std::string   image_body;
static unsigned      image_status;
extern "C" long long xapi_worker_spawn(void *, void (*entry)(void *), void *context, int *tid)
{
    thread_id      = tid;
    worker         = entry;
    worker_context = context;
    return 1;
}
extern "C" XNetResult xapi_HttpCancel(XHttpHandle)
{
    *thread_id = 0;
    return 0;
}
extern "C" XNetResult xapi_HttpClose(XHttpHandle)
{
    return 0;
}
extern "C" XNetResult xapi_HttpRead(XHttpHandle, void *out, uint64_t size, const XNetIoOptions *)
{
    size_t chunk = image_body.size() < 23 ? image_body.size() : 23;
    assert(size >= chunk && size <= XNET_MAX_TRANSFER_BYTES);
    memcpy(out, image_body.data(), chunk);
    image_body.erase(0, chunk);
    return chunk;
}
extern "C" XNetResult xapi_HttpGetResponseInfo(XHttpHandle, XHttpResponseInfo *info)
{
    info->state       = XHTTP_COMPLETE;
    info->status_code = image_status;
    return 0;
}
extern "C" XNetResult xapi_HttpGetHeader(XHttpHandle, const char *, uint32_t, char *, uint32_t, uint32_t *)
{
    abort();
}

#include "client.inc"

static void tick(unsigned seconds = 0)
{
    clock_now += seconds * SECOND;
    xingji_tick(clock_now, true);
}

static void reply(unsigned status, const char *json)
{
    assert(response.tid);
    response.tid    = 0;
    response.status = status;
    strcpy(response.body, json);
    tick();
}

static void image_reply(unsigned status, const char *file)
{
    assert(pending == AVATAR && response.tid && worker_context && auth.empty() && !view.busy);
    assert(url.find("https://uc.xingjisoft.com/api/v1/avatars/") == 0);
    FILE *fp = fopen(file, "rb");
    assert(fp);
    char bytes[4096];
    image_body.assign(bytes, fread(bytes, 1, sizeof(bytes), fp));
    fclose(fp);
    image_status = status;
    worker(worker_context);
    *thread_id = 0;
    tick();
}

static void check_crop()
{
    const XingjiAvatar *image = xingji_avatar();
    assert(image);
    constexpr unsigned n         = XINGJI_AVATAR_SIZE;
    bool               antialias = false;
    for (unsigned y = 0; y < n; ++y)
        for (unsigned x = 0; x < n; ++x)
        {
            auto *p  = &image->rgba[4 * (y * n + x)];
            int   dx = int(x * 2 + 1) - int(n), dy = int(y * 2 + 1) - int(n);
            if (dx * dx + dy * dy > int((n + 2) * (n + 2))) assert(!p[3]);
            if (dx * dx + dy * dy < int((n - 2) * (n - 2))) assert(p[3] == 255);
            antialias |= p[3] && p[3] < 255;
            if (p[3] && x < n / 2) assert(p[0] == 255 && p[1] == 210 && p[2] == 0);
            if (p[3] && x >= n / 2) assert(p[0] == 0 && p[1] == 245 && p[2] == 220);
        }
    assert(antialias);
}

static void begin()
{
    xingji_login();
    assert(payload == "client_id=xj380&scope=profile%20devices%3Aregister%20xj380%3Aupdates");
    reply(200, R"({"device_code":"device","user_code":"ABCD-1234","expires_in":600,"interval":5,
              "verification_uri":"https://uc.xingjisoft.com/oauth/device"})");
    assert(view.authorizing && !strcmp(view.code, "ABCD-1234"));
    assert(!strcmp(xingji_verification_url(), "https://uc.xingjisoft.com/oauth/device"));
}

int main()
{
    const char *profile_a =
        R"({"sub":"4","username":"Demo","avatar_url":"/api/v1/avatars/8fdb51f9-01c1-4767-824b-566d22b3b6ba"})";
    const char *profile_b =
        R"({"sub":"4","username":"NewName","avatar_url":"/api/v1/avatars/851b3b7c-b98b-4ded-9f46-9bc0284970da"})";
    xingji_init();
    tick();
    begin();
    tick(4);
    assert(requests == 1);
    tick(1);
    assert(payload.find("grant_type=urn%3Aietf%3Aparams%3Aoauth%3Agrant-type%3Adevice_code") != std::string::npos);
    reply(400, R"({"error":"slow_down"})");
    tick(9);
    assert(requests == 2);
    tick(1);
    reply(400, R"({"error":"authorization_pending"})");
    tick(10);
    reply(400, R"({"error":"access_denied"})");
    assert(!view.authorizing && !disk.refresh[0]);
    begin();
    tick(600);
    assert(!view.authorizing && !device_code[0]);
    begin();
    tick(5);
    xingji_cancel();
    assert(!view.authorizing && !device_code[0] && !response.tid);
    xingji_login();
    reply(
        200,
        R"({"device_code":"d","user_code":"c","expires_in":60,"interval":1,"verification_uri":"https://example.org/"})");
    assert(!view.authorizing && !view.code[0]);
    begin();
    tick(5);
    reply(200,
          R"({"access_token":"a","refresh_token":"r","token_type":"Bearer","expires_in":3600,
            "scope":"profile devices:register xj380:updates"})");
    assert(!strcmp(disk.refresh, "r") && auth == "Bearer a");
    reply(200, R"({"sub":"4","username":"Demo","avatar_url":"https://elsewhere.example/other.png"})");
    assert(registrations == 1 && payload.find("00000000-0000-4000-8000-000000000000") != std::string::npos);
    reply(503, "{}");
    assert(view.connected && !view.registered_at && !strcmp(view.username, "Demo") && pending == IDLE);
    xingji_refresh();
    reply(200, profile_a);
    assert(registrations == 2);
    reply(200, R"({"id":"dev","client_id":"xj380","platform":"XJ380","registered_at":1700000000})");
    assert(view.registered_at == 1700000000);
    image_reply(200, "avatar.png");
    check_crop();
    assert(cache.path[0]);
    xingji_close();
    strcpy(disk.subject, "5");
    xingji_init();
    assert(!xingji_avatar());
    xingji_close();
    strcpy(disk.subject, "4");
    xingji_init();
    check_crop();
    tick();
    reply(0, "");
    assert(!strcmp(disk.refresh, "r") && !view.connected);
    xingji_refresh();
    reply(200, R"({"data":"pong"})");
    assert(!disk.refresh[0] && payload.find("refresh_token=r") != std::string::npos);
    reply(200,
          R"({"access_token":"b","refresh_token":"s","token_type":"Bearer","expires_in":3600,
            "scope":"xj380:updates profile devices:register"})");
    assert(!strcmp(disk.refresh, "s") && auth == "Bearer b");
    reply(200, profile_a);
    assert(pending == IDLE);
    check_crop();
    xingji_refresh();
    reply(200, profile_b);
    assert(!xingji_avatar());
    image_reply(404, "avatar.png");
    assert(view.connected && !xingji_avatar() && !strcmp(disk.refresh, "s"));
    xingji_refresh();
    reply(200, profile_b);
    image_reply(200, "oversize.png");
    assert(!xingji_avatar());
    xingji_refresh();
    reply(200, profile_b);
    image_reply(200, "avatar.png");
    check_crop();
    xingji_refresh();
    reply(200, R"({"sub":"4","username":"NewName","avatar_url":null})");
    assert(!xingji_avatar() && !cache.path[0] && pending == IDLE);
    xingji_refresh();
    reply(200, profile_b);
    assert(pending == AVATAR);
    xingji_refresh();
    reply(200, R"({"sub":"4","username":"NewName"})");
    assert(pending == IDLE && !xingji_avatar());
    xingji_refresh();
    reply(200, profile_b);
    image_reply(200, "avatar.png");
    assert(registrations == 2 && !strcmp(view.username, "NewName"));
    tick(3601);
    reply(200, R"({"data":"pong"})");
    check_crop();
    reply(0, "");
    assert(!view.can_refresh && !disk.refresh[0]);
    int sent = requests;
    xingji_refresh();
    assert(requests == sent);
    error_on_write = true;
    xingji_logout();
    assert(view.can_clear);
    error_on_write = false;
    xingji_logout();
    assert(!view.can_clear && !disk.username[0] && !xingji_avatar() && !cache.path[0]);
    begin();
    tick(5);
    reply(200,
          R"({"access_token":"c","refresh_token":"t","token_type":"Bearer","expires_in":3600,
            "scope":"profile devices:register xj380:updates"})");
    reply(200, profile_a);
    reply(201, R"({"id":"dev","client_id":"xj380","platform":"XJ380","registered_at":1700000000})");
    assert(pending == AVATAR);
    xingji_logout();
    assert(!xingji_avatar() && !cache.path[0] && !response.tid && pending == IDLE);
    xingji_close();
}
