// SPDX-License-Identifier: Apache-2.0
// Linux ELF fixture: prove that the desktop-launched process can reach its
// own Wayland instance and that the compositor answers an actual request.
#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

int main(void)
{
    const char *directory = getenv("XDG_RUNTIME_DIR"), *display = getenv("WAYLAND_DISPLAY");
    struct sockaddr_un endpoint = {.sun_family = AF_UNIX};
    if (!directory || !display) return 1;
    int length = snprintf(endpoint.sun_path, sizeof(endpoint.sun_path), "%s/%s", directory, display);
    if (length < 28 || length >= (int)sizeof(endpoint.sun_path)) return 2;
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0 || connect(fd, (struct sockaddr *)&endpoint, sizeof(endpoint)) < 0) return 3;
    struct ucred peer;
    socklen_t bytes = sizeof(peer);
    if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &peer, &bytes) || bytes != sizeof(peer) ||
        peer.pid <= 0 || peer.uid != getuid() || peer.gid != getgid()) return 4;
    const uint32_t sync[] = {1, 12U << 16, 2};  // wl_display.sync(new wl_callback@2)
    if (write(fd, sync, sizeof(sync)) != sizeof(sync)) return 5;
    uint32_t event[3];
    for (size_t used = 0; used < sizeof(event);)
    {
        ssize_t received = read(fd, (char *)event + used, sizeof(event) - used);
        if (received <= 0) return 6;
        used += (size_t)received;
    }
    if (event[0] != 2 || event[1] != (12U << 16)) return 7;
    close(fd);
    FILE *result = fopen("wayland-proof.txt", "w");
    if (!result || fputs("launcher-wayland-roundtrip-ok\n", result) < 0 || fflush(result) || fsync(fileno(result))) return 8;
    return fclose(result);
}
