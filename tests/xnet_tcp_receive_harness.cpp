// SPDX-License-Identifier: Apache-2.0
#include <cassert>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <deque>
#include <fcntl.h>
#include <string>
#include <sys/types.h>
#include <vector>

using u8_t = uint8_t;
using u16_t = uint16_t;
using err_t = int;

constexpr err_t ERR_OK            = 0;
constexpr err_t ERR_WOULDBLOCK    = -1;
constexpr err_t ERR_CLSD          = -2;
constexpr u8_t  NETCONN_DONTBLOCK  = 1;
constexpr u8_t  NETCONN_NOAUTORCVD = 2;
constexpr u8_t  NETCONN_NOFIN      = 4;

#define MIN(a, b) ((a) < (b) ? (a) : (b))

struct pbuf
{
    std::string data;
    u16_t       tot_len;
};

struct netconn
{
    std::deque<pbuf *>  recvmbox;
    std::vector<size_t> window_updates;
    bool                fin_pending = false;
    int                 state = 0, pending_err = 0;
};

struct xj380_lwip_socket_t
{
    netconn *conn;
    pbuf    *rx_buf = nullptr;
};

static bool netserver_trace_allowed() { return false; }
static bool netserver_error_allowed() { return false; }
static void netserver_note_wouldblock() {}
static void netserver_log(const char *, ...) {}
static bool xj380_mbox_has_data(const std::deque<pbuf *> *mbox) { return !mbox->empty(); }
static bool netconn_is_nonblocking(const netconn *) { return true; }
static int xj380_err_to_errno(err_t error) { return error == ERR_WOULDBLOCK ? -EAGAIN : -EIO; }

static err_t netconn_recv_tcp_pbuf_flags(netconn *conn, pbuf **buffer, u8_t flags)
{
    assert((flags & (NETCONN_DONTBLOCK | NETCONN_NOAUTORCVD)) == (NETCONN_DONTBLOCK | NETCONN_NOAUTORCVD));
    if (!conn->recvmbox.empty())
    {
        *buffer = conn->recvmbox.front();
        conn->recvmbox.pop_front();
        return ERR_OK;
    }
    if (!conn->fin_pending || (flags & NETCONN_NOFIN)) return ERR_WOULDBLOCK;
    conn->fin_pending = false;
    return ERR_CLSD;
}

static void pbuf_copy_partial(pbuf *buffer, void *out, u16_t length, u16_t offset)
{
    std::memcpy(out, buffer->data.data() + offset, length);
}

static pbuf *pbuf_free_header(pbuf *buffer, u16_t length)
{
    buffer->data.erase(0, length);
    buffer->tot_len -= length;
    return buffer;
}

static void pbuf_free(pbuf *buffer) { delete buffer; }
static void netconn_tcp_recvd(netconn *conn, size_t bytes) { conn->window_updates.push_back(bytes); }

#include "tcp_receive_production.inc"

int main()
{
    netconn batch;
    xj380_lwip_socket_t socket{&batch};
    char out[8] = {};
    assert(xj380_socket_read_impl(&socket, out, sizeof(out), O_NONBLOCK, true) == -EAGAIN);

    batch.recvmbox = {new pbuf{"ab", 2}, new pbuf{"cdef", 4}, new pbuf{"gh", 2}};
    batch.fin_pending = true;
    assert(xj380_socket_read_impl(&socket, out, 4, O_NONBLOCK, true) == 4);
    assert(std::memcmp(out, "abcd", 4) == 0 && socket.rx_buf && socket.rx_buf->tot_len == 2);
    assert(xj380_socket_read_impl(&socket, out, sizeof(out), O_NONBLOCK, true) == 4);
    assert(std::memcmp(out, "efgh", 4) == 0 && !socket.rx_buf && batch.fin_pending);
    assert(xj380_socket_read_impl(&socket, out, sizeof(out), O_NONBLOCK, true) == 0);
    assert(!batch.fin_pending && (batch.window_updates == std::vector<size_t>{4, 4}));

    batch.recvmbox = {new pbuf{"ij", 2}, new pbuf{"kl", 2}};
    assert(xj380_socket_read_impl(&socket, out, sizeof(out), O_NONBLOCK) == 2);
    assert(std::memcmp(out, "ij", 2) == 0 && batch.recvmbox.size() == 1);
    assert(xj380_socket_read_impl(&socket, out, sizeof(out), O_NONBLOCK) == 2);
    assert(std::memcmp(out, "kl", 2) == 0 && batch.recvmbox.empty());
}
