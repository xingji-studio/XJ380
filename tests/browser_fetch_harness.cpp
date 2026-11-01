#include "../user/browser/browser_fetch.h"
#include <xhttp.h>
#include <xnet_dns.h>
#include <net/xnet_address.h>
#include <cassert>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <map>
#include <vector>

namespace
{
struct Transport
{
    unsigned int kind;
    std::size_t reply = 0, cursor = 0;
    bool signaled = false, trusted = false;
    unsigned int tls_failure = 0;
};
std::map<uint64_t, Transport> objects;
std::vector<std::string> replies, requests, resolved_hosts;
std::size_t next_reply;
uint64_t next_handle = 100;
bool stalled, peer_stays_open, ca_granted, ca_denied;
unsigned int fragment = 3, tls_fail_mode, prompts, steps;

uint64_t add(unsigned int kind)
{
    const uint64_t h = ++next_handle;
    objects[h] = Transport{kind};
    return h;
}
void fixture(std::initializer_list<std::string> response)
{
    assert(objects.empty());
    replies = response;
    requests.clear();
    resolved_hosts.clear();
    next_reply = 0;
    stalled = peer_stays_open = ca_granted = ca_denied = false;
    tls_fail_mode = prompts = steps = 0;
    fragment = 3;
}
std::string response(const std::string &body)
{
    return "HTTP/1.1 200 OK\r\nContent-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body;
}
void attach(uint64_t h)
{
    assert(next_reply < replies.size());
    objects[h].reply = next_reply++;
    requests.emplace_back();
}
} // namespace

extern "C" uint64_t enter_syscall(uint64_t nr, uint64_t path, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t)
{
    if (nr == 39) return 123;
    if (nr == 24) return 0;
    if (nr == 2)
    {
        if (std::strcmp(reinterpret_cast<const char *>(path), "/etc/ssl/certs/ca-certificates.crt"))
            return uint64_t(-ENOENT);
        return ca_granted ? 42 : uint64_t(-EACCES);
    }
    if (nr == 3) return 0;
    return uint64_t(-ENOENT);
}
extern "C" int xj380_auto_file_access(const char *, uint64_t)
{
    ++prompts;
    if (ca_denied) return -1;
    ca_granted = true;
    return 0;
}
extern "C" void xapi_Sleep(unsigned long long) {}
extern "C" XNetResult xapi_NetParseAddress(const char *text, XNetAddress *address)
{
    return xnet_address::parse(text, address);
}
extern "C" XNetResult xapi_NetCreateCancel(XNetHandle *h)
{
    *h = add(1);
    return 0;
}
extern "C" XNetResult xapi_NetSignalCancel(XNetHandle h)
{
    assert(objects.count(h));
    objects[h].signaled = true;
    return 0;
}
extern "C" XNetResult xapi_NetClose(XNetHandle h)
{
    assert(objects.erase(h));
    return 0;
}
extern "C" XNetResult xapi_NetOpen(const XNetOpenDesc *, XNetHandle *h)
{
    *h = add(2);
    attach(*h);
    return 0;
}
extern "C" XNetResult xapi_NetConnect(XNetHandle, const XNetEndpoint *, const XNetIoOptions *)
{
    return 0;
}
extern "C" XNetResult xapi_NetQuery(XNetHandle, XNetSocketInfo *info)
{
    info->state = XNET_CONNECTED;
    return 0;
}
extern "C" XNetResult xapi_NetResolveStart(const XNetResolveDesc *desc, XNetHandle *h)
{
    resolved_hosts.push_back(desc->hostname);
    *h = add(3);
    return 0;
}
extern "C" XNetResult xapi_NetResolveGetResult(XNetHandle, XNetEndpoint *out, uint32_t, uint32_t *required)
{
    *out = {};
    out->address.family = XNET_IPV4;
    *required = 1;
    return 0;
}
extern "C" XNetResult xapi_NetSend(XNetHandle h, const void *data, uint64_t bytes, const XNetIoOptions *)
{
    if (stalled) return -EAGAIN;
    if (bytes > 7) bytes = 7;
    requests[objects.at(h).reply].append(static_cast<const char *>(data), std::size_t(bytes));
    return XNetResult(bytes);
}
extern "C" XNetResult xapi_NetReceive(XNetHandle h, void *data, uint64_t capacity, const XNetIoOptions *)
{
    if (stalled) return -EAGAIN;
    Transport &t = objects.at(h);
    std::size_t bytes = replies[t.reply].size() - t.cursor;
    if (!bytes && peer_stays_open) return -EAGAIN;
    if (bytes > capacity) bytes = std::size_t(capacity);
    if (bytes > fragment) bytes = fragment;
    std::memcpy(data, replies[t.reply].data() + t.cursor, bytes);
    t.cursor += bytes;
    return XNetResult(bytes);
}
extern "C" XNetResult xapi_NetWaitMany(XNetWaitItem *items, uint32_t count, const XNetIoOptions *io)
{
    ++steps;
    if (io && io->cancel && objects.at(io->cancel).signaled) return XNET_CANCELLED;
    unsigned int ready = 0;
    for (unsigned int i = 0; i < count; ++i)
    {
        Transport &t = objects.at(items[i].object);
        items[i].ready = t.kind == 1 ? (t.signaled ? XNET_DONE : 0)
                          : t.kind == 3 ? XNET_DONE : stalled ? 0 : items[i].events;
        ready += items[i].ready != 0;
    }
    return ready;
}
extern "C" XNetResult xapi_TlsConnectStart(const XTlsConnectDesc *desc, XTlsHandle *h)
{
    *h = add(4);
    objects[*h].trusted = desc->ca_file != nullptr;
    objects[*h].tls_failure = tls_fail_mode == 2 ? XTLS_FAILURE_VERIFY
                                    : tls_fail_mode && !desc->ca_file ? XTLS_FAILURE_TRUST : 0;
    if (!objects[*h].tls_failure) attach(*h);
    return 0;
}
extern "C" XNetResult xapi_TlsWait(XTlsHandle h, uint32_t mask, const XNetIoOptions *, uint32_t *events)
{
    *events = objects.at(h).tls_failure ? XTLS_ERROR : mask;
    return 1;
}
extern "C" XNetResult xapi_TlsGetPeerInfo(XTlsHandle h, XTlsPeerInfo *info)
{
    info->failure = objects.at(h).tls_failure;
    info->state = info->failure ? XTLS_FAILED : XTLS_READY;
    info->result = info->failure ? -EACCES : 0;
    info->verify_flags = info->failure == XTLS_FAILURE_VERIFY ? XTLS_CERT_NAME : 0;
    return 0;
}
extern "C" XNetResult xapi_TlsSend(XTlsHandle h, const void *data, uint64_t bytes, const XNetIoOptions *io)
{
    return xapi_NetSend(h, data, bytes, io);
}
extern "C" XNetResult xapi_TlsReceive(XTlsHandle h, void *data, uint64_t bytes, const XNetIoOptions *io)
{
    return xapi_NetReceive(h, data, bytes, io);
}
extern "C" XNetResult xapi_TlsClose(XTlsHandle h)
{
    return xapi_NetClose(h);
}

int main()
{
    fixture({response("ok")});
    peer_stays_open = true;
    auto result = browser_fetch_url("http://a.test:8080?q=one#private");
    assert(result.ok && result.body == "ok" && result.final_url == "http://a.test:8080/?q=one");
    assert(resolved_hosts[0] == "a.test");
    assert(requests[0].find("GET /?q=one HTTP/1.1\r\n") == 0);
    assert(requests[0].find("Host: a.test:8080\r\n") != std::string::npos);
    assert(requests[0].find("private") == std::string::npos && objects.empty());

    for (const char *status : {"301", "302", "303", "307", "308"})
    {
        fixture({std::string("HTTP/1.1 ") + status + " Redirect\r\nLocation: ../new?q=2\r\nContent-Length: 0\r\n\r\n", response("new")});
        result = browser_fetch_url("https://a.test:8443/a/old");
        assert(result.ok && result.body == "new" && result.final_url == "https://a.test:8443/new?q=2");
        assert(requests.size() == 2 && requests[1].find("GET /new?q=2 HTTP/1.1") == 0 && objects.empty());
    }
    fixture({"HTTP/1.1 103 Early Hints\r\nLink: </style>\r\n\r\nHTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\nContent-Type: Text/HTML; title=\"x;charset=bad\"; CHARSET=\"GBK\"; foo=bar\r\n\r\n3\r\nabc\r\n0\r\n\r\n"});
    result = browser_fetch_url("http://a.test/");
    assert(result.ok && result.body == "abc" && result.content_type == "text/html" && result.charset == "gbk");
    assert(objects.empty());

    for (const std::string &bad : {
         std::string("HTTP/1.1 200 OK\r\nContent-Length: 100\r\n\r\nshort"),
         std::string("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n3\r\nabc\r\n"),
         std::string("HTTP/1.1 200 OK\r\nContent-Length: 3\r\nContent-Length: 4\r\n\r\nabc"),
         std::string("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\nContent-Length: 3\r\n\r\n")})
    {
        fixture({bad});
        result = browser_fetch_url("http://a.test/");
        assert(!result.ok && result.error_code == -EPROTO && result.body.empty() && objects.empty());
    }
    fixture({response("too big")});
    BrowserFetchOptions limit;
    limit.max_response_bytes = 3;
    result = browser_fetch_url("http://a.test/", limit);
    assert(!result.ok && result.error_code == -EMSGSIZE && result.body.empty() && objects.empty());

    fixture({"HTTP/1.1 404 Not Found\r\nContent-Length: 7\r\n\r\nmissing"});
    result = browser_fetch_url("http://a.test/");
    assert(result.ok && result.status_code == 404 && result.body == "missing" && objects.empty());

    fixture({response(std::string("a\0b", 3))});
    result = browser_fetch_url(" a.test/path/中文 name ");
    assert(result.ok && result.body == std::string("a\0b", 3));
    assert(requests[0].find("GET /path/%E4%B8%AD%E6%96%87%20name HTTP/1.1") == 0 && objects.empty());
    for (const char *url : {"http://a.test:80junk/", "http://a.test:0/", "http://user@a.test/", "file:///x", "http://a.test/\r\nInjected:yes"})
    {
        fixture({});
        result = browser_fetch_url(url);
        assert(!result.ok && objects.empty() && requests.empty());
    }
    fixture({response("unused")});
    stalled = true;
    unsigned int callbacks = 0;
    BrowserFetchOptions cancel;
    cancel.user_data = &callbacks;
    cancel.keep_running = [](void *data) { return ++*static_cast<unsigned int *>(data) < 5; };
    result = browser_fetch_url("http://a.test/", cancel);
    assert(!result.ok && result.cancelled && result.body.empty() && callbacks == 5 && objects.empty());

    fixture({response("authorized")});
    tls_fail_mode = 1;
    result = browser_fetch_url("https://a.test/");
    assert(result.ok && result.body == "authorized" && prompts == 1 && objects.empty());
    fixture({});
    tls_fail_mode = 1;
    ca_denied = true;
    result = browser_fetch_url("https://a.test/");
    assert(!result.ok && result.error_code == -EACCES && prompts == 1 && objects.empty());
    const std::string to_https = "HTTP/1.1 302 Found\r\nLocation: https://a.test/secure\r\nContent-Length: 0\r\n\r\n";
    fixture({to_https, to_https, response("secure redirect")});
    tls_fail_mode = 1;
    result = browser_fetch_url("http://a.test/");
    assert(result.ok && result.body == "secure redirect" && result.final_url == "https://a.test/secure" &&
           prompts == 1 && objects.empty());
    fixture({});
    tls_fail_mode = 2;
    result = browser_fetch_url("https://a.test/");
    assert(!result.ok && result.error_code == -EACCES && !prompts && objects.empty());

    fixture({"HTTP/1.1 302 Found\r\nLocation: http://a.test/insecure\r\nContent-Length: 0\r\n\r\n"});
    result = browser_fetch_url("https://a.test/");
    assert(!result.ok && result.error_code == -EACCES && !prompts && objects.empty());
    std::puts("Browser/native HTTP redirects, ports, framing, charset, limits, consent, cancellation and lifetime: PASS");
}
