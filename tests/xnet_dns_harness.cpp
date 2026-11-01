// SPDX-License-Identifier: Apache-2.0
#include <cassert>
#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <xnet.h>

static unsigned allocations;
static void    *allocate(size_t count, size_t size)
{
    void *p = std::calloc(count, size);
    if (p) ++allocations;
    return p;
}
static void release(void *p)
{
    if (p) --allocations;
    std::free(p);
}
#define calloc allocate
#define free   release
#define LOCK_TCPIP_CORE()                                                                                              \
    do                                                                                                                 \
    {                                                                                                                  \
    } while (0)
#define UNLOCK_TCPIP_CORE()                                                                                            \
    do                                                                                                                 \
    {                                                                                                                  \
    } while (0)
#define LWIP_DNS_ADDRTYPE_IPV4 0
using err_t          = int;
using u16_t          = uint16_t;
constexpr int ERR_OK = 0, ERR_INPROGRESS = -5, ERR_MEM = -1;
struct ip_addr_t
{
    uint32_t addr;
};
#define ip_2_ip4(ip) (ip)
static bool g_stack_ready = true;
static int  answer_mode;
static void (*pending_callback)(const char *, const ip_addr_t *, void *);
static void *pending_argument;
static int   xj380_err_to_errno(int)
{
    return -ENOMEM;
}
static bool ipaddr_aton(const char *, ip_addr_t *)
{
    return false;
}
static err_t dns_gethostbyname_addrtype(const char *, ip_addr_t                                         *address,
                                        void (*callback)(const char *, const ip_addr_t *, void *), void *arg, int)
{
    if (answer_mode == 1)
    {
        address->addr = 0x010200c0U;
        return ERR_OK;
    }
    if (answer_mode == 2) return ERR_MEM;
    pending_callback = callback;
    pending_argument = arg;
    return ERR_INPROGRESS;
}
#include "xnet_dns_production.inc"

int main()
{
    void       *query = nullptr;
    XNetAddress address;
    assert(native_dns_start("late.invalid", XNET_IPV4, &query) == 0);
    assert(native_dns_poll(query, &address) == -EINPROGRESS);
    native_dns_release(query); // Caller timed out, closed, exited or cancelled.
    assert(allocations == 1);
    ip_addr_t ip{0x010200c0U};
    pending_callback("late.invalid", &ip, pending_argument);
    assert(!allocations); // The callback owns the last reference.

    assert(native_dns_start("missing.invalid", XNET_IPV4, &query) == 0);
    pending_callback("missing.invalid", nullptr, pending_argument);
    assert(native_dns_poll(query, &address) == -ENOENT);
    native_dns_release(query);
    assert(!allocations);

    answer_mode = 1;
    assert(native_dns_start("cached.invalid", XNET_IPV4, &query) == 0);
    assert(native_dns_poll(query, &address) == 0 && address.family == XNET_IPV4 && address.bytes[0] == 192);
    native_dns_release(query);
    assert(!allocations);
    answer_mode = 2;
    assert(native_dns_start("oom.invalid", XNET_IPV4, &query) == -ENOMEM && !allocations);
    assert(native_dns_start("ipv6.invalid", XNET_IPV6, &query) == -EAFNOSUPPORT && !allocations);
}
