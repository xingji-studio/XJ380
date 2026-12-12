// SPDX-License-Identifier: Apache-2.0
// Run the production wire server over an inherited socket for registry probes.
#include "../OpenXJ380/user/wayland/server.h"
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <poll.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <unistd.h>

static bool emit(void *context, const void *bytes, size_t length)
{
    int fd = *static_cast<int *>(context);
    auto *next = static_cast<const unsigned char *>(bytes);
    while (length)
    {
        ssize_t count = send(fd, next, length, MSG_NOSIGNAL);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) return false;
        next += count;
        length -= size_t(count);
    }
    return true;
}

static void *map(void *, int fd, size_t length)
{
    void *memory = mmap(nullptr, length, PROT_READ, MAP_SHARED, fd, 0);
    return memory == MAP_FAILED ? nullptr : memory;
}

static void unmap(void *, void *memory, size_t length)
{
    munmap(memory, length);
}

static void close_fd(void *, int fd)
{
    close(fd);
}

static bool present(void *, uint32_t, const xjwayland::Frame &)
{
    return false; // A registry-only client must never present a frame.
}

static void hide(void *, uint32_t) {}

static void title(void *, uint32_t, const char *) {}

static uint32_t milliseconds(void *)
{
    return 1;
}

int main(int argc, char **argv)
{
    if (argc != 2) return 2;
    int fd = atoi(argv[1]);
    xjwayland::Backend backend = {};
    backend.context = &fd;
    backend.emit = emit;
    backend.map = map;
    backend.unmap = unmap;
    backend.close_fd = close_fd;
    backend.present = present;
    backend.hide = hide;
    backend.title = title;
    backend.milliseconds = milliseconds;
    backend.output_width = 1280;
    backend.output_height = 720;
    // Input and DMA-BUF capabilities deliberately remain unavailable: this
    // fixture has neither a native seat/keymap nor an import implementation.
    auto *session = xjwayland::create(backend);
    if (!session) return 3;
    int status = 0;
    for (;;)
    {
        pollfd ready = {fd, POLLIN, 0};
        int result = poll(&ready, 1, 10000);
        if (result < 0 && errno == EINTR) continue;
        if (result <= 0)
        {
            status = 4;
            break;
        }
        unsigned char bytes[4096];
        ssize_t length = recv(fd, bytes, sizeof(bytes), 0);
        if (length < 0 && errno == EINTR) continue;
        if (!length) break;
        if (length < 0 || !xjwayland::feed(session, bytes, size_t(length)))
        {
            fprintf(stderr, "production Wayland server: %s\n", xjwayland::last_error(session));
            status = 5;
            break;
        }
    }
    xjwayland::destroy(session);
    close(fd);
    return status;
}
