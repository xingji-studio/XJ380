// SPDX-License-Identifier: Apache-2.0
#include <arpa/inet.h>
#include <array>
#include <atomic>
#include <cassert>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <linux/netlink.h>
#include <linux/rtnetlink.h>
#include <map>
#include <mutex>
#include <net/if.h>
#include <poll.h>
#include <set>
#include <string>
#include <sys/socket.h>
#include <thread>
#include <vector>

#include "provider.inc"
#define MIN(a, b) ((a) < (b) ? (a) : (b))
struct spin_t
{
    int unused;
};
#define SPIN_INIT                                                                                                      \
    spin_t                                                                                                             \
    {                                                                                                                  \
        0                                                                                                              \
    }
static std::mutex       endpoint_lock;
static thread_local int locked;
static std::atomic<int> allocated{0};
static bool             allocation_failure;
void                    spin_lock(spin_t *)
{
    endpoint_lock.lock();
    ++locked;
}

void spin_unlock(spin_t *)
{
    assert(locked == 1);
    --locked;
    endpoint_lock.unlock();
}

void scheduler_yield()
{
    assert(!locked);
    std::this_thread::yield();
}
void *checked_calloc(size_t count, size_t bytes)
{
    assert(!locked);
    if (allocation_failure) return nullptr;
    void *value = calloc(count, bytes);
    if (value) ++allocated;
    return value;
}

void checked_free(void *value)
{
    assert(!locked);
    if (value) --allocated;
    free(value);
}
static socket_netinfo_t network;
int                     socket_get_netinfo(socket_netinfo_t *result)
{
    assert(!locked);
    *result = network;
    return 0;
}

int socketfs_alloc_fd_with_provider(void *socket, uint64_t, const socket_provider_t *provider)
{
    provider->close(socket);
    return -EMFILE;
}
extern const socket_provider_t route_netlink_provider;
#define calloc checked_calloc
#define free   checked_free
#include "route_production.inc"
#undef free
#undef calloc

struct Request
{
    nlmsghdr header;
    rtgenmsg family;
    uint8_t  pad[3];
};
Request request(int type, uint32_t sequence, int family = AF_UNSPEC)
{
    return {
        {sizeof(Request), uint16_t(type), NLM_F_REQUEST | NLM_F_DUMP, sequence, 0},
        {uint8_t(family)},
        {}
    };
}

ssize_t send(void *socket, Request value)
{
    sockaddr_nl kernel{};
    kernel.nl_family = AF_NETLINK;
    return route_netlink_provider.sendto(socket, &value, sizeof(value), 0, reinterpret_cast<sockaddr *>(&kernel),
                                         sizeof(kernel));
}
std::vector<uint8_t> receive(void *socket, uint64_t flags = MSG_DONTWAIT)
{
    std::vector<uint8_t> buffer(8192);
    sockaddr_nl          kernel{};
    socklen_t            size     = sizeof(kernel);
    ssize_t              received = route_netlink_provider.recvfrom(socket, buffer.data(), buffer.size(), flags,
                                                                    reinterpret_cast<sockaddr *>(&kernel), &size);
    assert(received > 0 && size == sizeof(kernel) && kernel.nl_family == AF_NETLINK && kernel.nl_pid == 0);
    buffer.resize(received);
    return buffer;
}

uint32_t port(void *socket)
{
    sockaddr_nl local{};
    socklen_t   size = sizeof(local);
    assert(route_netlink_provider.getsockname(socket, reinterpret_cast<sockaddr *>(&local), &size) == 0);
    assert(size == sizeof(local) && local.nl_family == AF_NETLINK && !local.nl_groups);
    return local.nl_pid;
}
using Attributes = std::map<int, std::vector<uint8_t>>;
Attributes attributes(rtattr *attr, int length)
{
    Attributes result;
    for (; RTA_OK(attr, length); attr = RTA_NEXT(attr, length))
    {
        auto *begin = static_cast<uint8_t *>(RTA_DATA(attr));
        assert(result.emplace(attr->rta_type, std::vector<uint8_t>(begin, begin + RTA_PAYLOAD(attr))).second);
    }
    assert(length == 0);
    return result;
}
std::string name(const std::vector<uint8_t> &value)
{
    assert(!value.empty() && value.back() == 0);
    return reinterpret_cast<const char *>(value.data());
}

void configure()
{
    network             = {};
    network.stack_ready = network.link_up = network.ip_ready = 1;
    strcpy(network.ifname, "e0");
    network.mtu         = 1500;
    const uint8_t mac[] = {0x52, 0x54, 0, 0x12, 0x34, 0x56};
    memcpy(network.mac, mac, 6);
    assert(inet_pton(AF_INET, "10.0.2.15", &network.ipv4_addr) == 1);
    assert(inet_pton(AF_INET, "255.255.255.0", &network.ipv4_netmask) == 1);
    assert(inet_pton(AF_INET6, "fe80::5054:ff:fe12:3456", network.ipv6_linklocal) == 1);
    assert(inet_pton(AF_INET6, "2001:db8::15", network.ipv6_global) == 1);
    network.ipv6_linklocal_ready = network.ipv6_global_ready = 1;
}

void check_dump(void *socket, int type, uint32_t sequence, int family = AF_UNSPEC)
{
    assert(send(socket, request(type, sequence, family)) == sizeof(Request));
    auto     buffer    = receive(socket);
    unsigned remaining = buffer.size();
    int      done = 0, links = 0, addresses = 0;
    for (auto *header = reinterpret_cast<nlmsghdr *>(buffer.data()); NLMSG_OK(header, remaining);
         header       = NLMSG_NEXT(header, remaining))
    {
        assert(header->nlmsg_seq == sequence && header->nlmsg_pid == port(socket));
        assert(header->nlmsg_flags & NLM_F_MULTI);
        if (header->nlmsg_type == NLMSG_DONE)
        {
            ++done;
            assert(NLMSG_PAYLOAD(header, 0) == 4);
            continue;
        }
        assert(!done);
        if (type == RTM_GETLINK)
        {
            assert(header->nlmsg_type == RTM_NEWLINK);
            auto *value    = static_cast<ifinfomsg *>(NLMSG_DATA(header));
            auto  attr     = attributes(IFLA_RTA(value), IFLA_PAYLOAD(header));
            bool  loopback = value->ifi_index == 1;
            assert(name(attr.at(IFLA_IFNAME)) == (loopback ? "lo" : "e0"));
            assert(value->ifi_flags & IFF_UP);
            assert(bool(value->ifi_flags & IFF_LOOPBACK) == loopback);
            if (!loopback)
            {
                assert(value->ifi_flags & IFF_RUNNING);
                assert(memcmp(attr.at(IFLA_ADDRESS).data(), network.mac, 6) == 0);
                uint32_t mtu;
                memcpy(&mtu, attr.at(IFLA_MTU).data(), sizeof(mtu));
                assert(mtu == network.mtu);
            }
            ++links;
        }
        else
        {
            assert(header->nlmsg_type == RTM_NEWADDR);
            auto *value = static_cast<ifaddrmsg *>(NLMSG_DATA(header));
            auto  attr  = attributes(IFA_RTA(value), IFA_PAYLOAD(header));
            assert(family == AF_UNSPEC || family == value->ifa_family);
            if (value->ifa_family == AF_INET)
            {
                assert(attr.at(IFA_ADDRESS) == attr.at(IFA_LOCAL));
                if (value->ifa_index == 1)
                    assert(name(attr.at(IFA_LABEL)) == "lo" && value->ifa_prefixlen == 8);
                else
                {
                    assert(name(attr.at(IFA_LABEL)) == "e0" && value->ifa_prefixlen == 24);
                    assert(memcmp(attr.at(IFA_ADDRESS).data(), &network.ipv4_addr, 4) == 0);
                    uint32_t broadcast = network.ipv4_addr | ~network.ipv4_netmask;
                    assert(memcmp(attr.at(IFA_BROADCAST).data(), &broadcast, 4) == 0);
                }
            }
            else
            {
                assert(value->ifa_family == AF_INET6 && value->ifa_index == 2 && value->ifa_prefixlen == 64);
                const auto *wanted = value->ifa_scope == RT_SCOPE_LINK ? network.ipv6_linklocal : network.ipv6_global;
                assert(memcmp(attr.at(IFA_ADDRESS).data(), wanted, 16) == 0);
            }
            ++addresses;
        }
    }
    assert(remaining == 0 && done == 1);
    assert(type == RTM_GETLINK ? links == (network.stack_ready ? 2 : 1)
                               : addresses == (network.stack_ready ? (family == AF_UNSPEC ? 4 : 2) : 1));
}

int main()
{
    configure();
    void       *socket = nullptr;
    const auto &api    = route_netlink_provider;
    assert(api.create(AF_INET, SOCK_RAW, 0, &socket) == -EAFNOSUPPORT && !socket);
    assert(api.create(AF_NETLINK, SOCK_RAW, 1, &socket) == -EPROTONOSUPPORT && !socket);
    assert(api.create(AF_NETLINK, SOCK_STREAM, 0, &socket) == -ESOCKTNOSUPPORT && !socket);
    allocation_failure = true;
    assert(api.create(AF_NETLINK, SOCK_RAW, 0, &socket) == -ENOMEM);
    allocation_failure = false;
    assert(route_netlink_open(SOCK_RAW, 0) == -EMFILE && allocated == 0);
    assert(api.create(AF_NETLINK, SOCK_RAW, 0, &socket) == 0 && port(socket) == 0);
    sockaddr_nl local{};
    local.nl_family = AF_NETLINK;
    assert(api.bind(socket, reinterpret_cast<sockaddr *>(&local), sizeof(local) - 1) == -EINVAL);
    local.nl_groups = 1;
    assert(api.bind(socket, reinterpret_cast<sockaddr *>(&local), sizeof(local)) == -EOPNOTSUPP);
    local.nl_groups = 0;
    assert(api.bind(socket, reinterpret_cast<sockaddr *>(&local), sizeof(local)) == 0 && port(socket) != 0);
    assert(api.bind(socket, reinterpret_cast<sockaddr *>(&local), sizeof(local)) == -EINVAL);
    check_dump(socket, RTM_GETLINK, 7);
    check_dump(socket, RTM_GETADDR, 8);
    check_dump(socket, RTM_GETADDR, 9, AF_INET);
    check_dump(socket, RTM_GETADDR, 10, AF_INET6);
    uint8_t empty[8192];
    assert(api.recvfrom(socket, empty, sizeof(empty), MSG_DONTWAIT, nullptr, nullptr) == -EAGAIN);
    assert(!(api.poll(socket, POLLIN | POLLOUT) & POLLIN));
    Request malformed          = request(RTM_GETLINK, 11);
    malformed.header.nlmsg_len = 16;
    assert(api.sendto(socket, &malformed, sizeof(malformed), 0, nullptr, 0) == -EINVAL);
    malformed.header.nlmsg_len = sizeof(malformed) + 100;
    assert(api.sendto(socket, &malformed, sizeof(malformed), 0, nullptr, 0) == -EINVAL);
    assert(send(socket, request(RTM_NEWADDR, 12)) == sizeof(Request));
    auto  error  = receive(socket);
    auto *header = reinterpret_cast<nlmsghdr *>(error.data());
    assert(header->nlmsg_type == NLMSG_ERROR && header->nlmsg_len == NLMSG_LENGTH(sizeof(nlmsgerr)));
    auto *failure = static_cast<nlmsgerr *>(NLMSG_DATA(header));
    assert(failure->error == -EOPNOTSUPP && failure->msg.nlmsg_seq == 12);
    allocation_failure = true;
    assert(send(socket, request(RTM_GETLINK, 13)) == -ENOMEM);
    allocation_failure = false;
    assert(send(socket, request(RTM_GETLINK, 14)) == sizeof(Request));
    assert(api.recvfrom(socket, empty, 4, MSG_DONTWAIT, nullptr, nullptr) == -EMSGSIZE);
    auto first = receive(socket, MSG_DONTWAIT | MSG_PEEK), second = receive(socket);
    assert(first == second && !(api.poll(socket, POLLIN) & POLLIN));
    for (int index = 0; index < 8; ++index)
        assert(send(socket, request(RTM_GETADDR, 20 + index)) == sizeof(Request));
    assert(send(socket, request(RTM_GETADDR, 99)) == -ENOBUFS);
    assert(!(api.poll(socket, POLLOUT) & POLLOUT));
    for (int index = 0; index < 8; ++index)
    {
        auto value = receive(socket);
        assert(reinterpret_cast<nlmsghdr *>(value.data())->nlmsg_seq == uint32_t(20 + index));
    }
    network.stack_ready = 0;
    check_dump(socket, RTM_GETLINK, 100);
    check_dump(socket, RTM_GETADDR, 101);
    configure();
    void *other = nullptr;
    assert(api.create(AF_NETLINK, SOCK_DGRAM, 0, &other) == 0);
    assert(api.bind(other, reinterpret_cast<sockaddr *>(&local), sizeof(local)) == 0 && port(other) != port(socket));
    int       type = 0;
    socklen_t size = sizeof(type);
    assert(api.getsockopt(other, SOL_SOCKET, SO_TYPE, &type, &size) == 0 && type == SOCK_DGRAM);
    api.close(other);

    std::atomic<int>   sent{0}, received{0};
    std::mutex         record_lock;
    std::set<uint32_t> sequences;
    auto               producer = [&] {
        for (int index = 0; index < 500; ++index)
        {
            int     sequence = sent.fetch_add(1) + 1000;
            ssize_t result;
            do
            {
                result = send(socket, request(RTM_GETLINK, sequence));
                if (result == -ENOBUFS) std::this_thread::yield();
            } while (result == -ENOBUFS);
            assert(result == sizeof(Request));
        }
    };
    auto consumer = [&] {
        std::array<uint8_t, 8192> buffer{};
        while (received.load() < 1000)
        {
            ssize_t result = api.recvfrom(socket, buffer.data(), buffer.size(), MSG_DONTWAIT, nullptr, nullptr);
            if (result == -EAGAIN)
            {
                std::this_thread::yield();
                continue;
            }
            assert(result > 0);
            auto                       *message = reinterpret_cast<nlmsghdr *>(buffer.data());
            std::lock_guard<std::mutex> guard(record_lock);
            assert(sequences.insert(message->nlmsg_seq).second);
            ++received;
        }
    };
    std::thread p1(producer), p2(producer), c1(consumer), c2(consumer);
    p1.join();
    p2.join();
    c1.join();
    c2.join();
    assert(sequences.size() == 1000 && received == 1000);
    assert(send(socket, request(RTM_GETADDR, 9000)) == sizeof(Request));
    api.close(socket);
    assert(allocated == 0 && !locked);
    puts("route-netlink-linux-uapi-and-lifetime-pass");
}
