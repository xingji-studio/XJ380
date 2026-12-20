// SPDX-License-Identifier: Apache-2.0
// Submit one visible SHM buffer to the diagnostic compositor. The enclosing
// launcher bounds dispatch time; the DRM log separately proves scanout.
#define _GNU_SOURCE
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include <wayland-client.h>
#include "xdg-shell-client.h"

struct probe
{
    struct wl_compositor *compositor;
    struct wl_shm *shm;
    struct xdg_wm_base *shell;
    bool configured, framed, closed;
};

static void published(void *data, struct wl_registry *registry, uint32_t id,
                      const char *interface, uint32_t version)
{
    struct probe *probe = data;
    if (!version) return;
    if (!strcmp(interface, wl_compositor_interface.name) && !probe->compositor)
        probe->compositor = wl_registry_bind(registry, id, &wl_compositor_interface, 1);
    if (!strcmp(interface, wl_shm_interface.name) && !probe->shm)
        probe->shm = wl_registry_bind(registry, id, &wl_shm_interface, 1);
    if (!strcmp(interface, xdg_wm_base_interface.name) && !probe->shell)
        probe->shell = wl_registry_bind(registry, id, &xdg_wm_base_interface, 1);
}

static void removed(void *data, struct wl_registry *registry, uint32_t id)
{
    (void)data;
    (void)registry;
    (void)id;
}

static void ping(void *data, struct xdg_wm_base *shell, uint32_t serial)
{
    (void)data;
    xdg_wm_base_pong(shell, serial);
}

static void configure_surface(void *data, struct xdg_surface *surface, uint32_t serial)
{
    struct probe *probe = data;
    xdg_surface_ack_configure(surface, serial);
    probe->configured = true;
}

static void configure_toplevel(void *data, struct xdg_toplevel *toplevel, int32_t width,
                               int32_t height, struct wl_array *states)
{
    (void)data;
    (void)toplevel;
    (void)width;
    (void)height;
    (void)states;
}

static void close_toplevel(void *data, struct xdg_toplevel *toplevel)
{
    (void)toplevel;
    ((struct probe *)data)->closed = true;
}

static void frame_done(void *data, struct wl_callback *callback, uint32_t time)
{
    (void)time;
    ((struct probe *)data)->framed = true;
    wl_callback_destroy(callback);
}

static int submit(struct wl_display *display, struct probe *probe)
{
    static const struct xdg_wm_base_listener shell_listener = {.ping = ping};
    static const struct xdg_surface_listener surface_listener = {.configure = configure_surface};
    static const struct xdg_toplevel_listener toplevel_listener = {
        .configure = configure_toplevel, .close = close_toplevel,
    };
    static const struct wl_callback_listener frame_listener = {.done = frame_done};
    struct wl_surface *surface = wl_compositor_create_surface(probe->compositor);
    if (!surface) return 3;
    xdg_wm_base_add_listener(probe->shell, &shell_listener, probe);
    struct xdg_surface *shell_surface = xdg_wm_base_get_xdg_surface(probe->shell, surface);
    if (!shell_surface) return 3;
    struct xdg_toplevel *toplevel = xdg_surface_get_toplevel(shell_surface);
    if (!toplevel) return 3;
    xdg_surface_add_listener(shell_surface, &surface_listener, probe);
    xdg_toplevel_add_listener(toplevel, &toplevel_listener, probe);
    xdg_toplevel_set_title(toplevel, "XJ380 scanout probe");
    wl_surface_commit(surface);
    while (!probe->configured && !probe->closed)
        if (wl_display_dispatch(display) < 0) return 3;
    if (probe->closed) return 3;
    puts("[xj380-frame-probe] configured");

    enum { width = 512, height = 320, bytes = width * height * 4 };
    char path[] = "/tmp/xj380-frame.XXXXXX";
    int fd = mkstemp(path);
    if (fd < 0) return 4;
    if (unlink(path) < 0 || ftruncate(fd, bytes) < 0)
    {
        close(fd);
        return 4;
    }
    uint32_t *pixels = mmap(NULL, bytes, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (pixels == MAP_FAILED)
    {
        close(fd);
        return 4;
    }
    for (unsigned y = 0; y < height; ++y)
        for (unsigned x = 0; x < width; ++x)
            pixels[y * width + x] = (((x / 32) ^ (y / 32)) & 1) ? 0x00f5a623 : 0x002250ab;
    struct wl_shm_pool *pool = wl_shm_create_pool(probe->shm, fd, bytes);
    close(fd);
    munmap(pixels, bytes);
    if (!pool) return 4;
    struct wl_buffer *buffer = wl_shm_pool_create_buffer(pool, 0, width, height, width * 4, WL_SHM_FORMAT_XRGB8888);
    wl_shm_pool_destroy(pool);
    if (!buffer) return 4;
    struct wl_callback *frame = wl_surface_frame(surface);
    if (!frame) return 5;
    wl_callback_add_listener(frame, &frame_listener, probe);
    wl_surface_attach(surface, buffer, 0, 0);
    wl_surface_damage(surface, 0, 0, width, height);
    wl_surface_commit(surface);
    if (wl_display_flush(display) < 0) return 5;
    puts("[xj380-frame-probe] committed");
    while (!probe->framed && !probe->closed)
        if (wl_display_dispatch(display) < 0) return 5;
    if (!probe->framed) return 5;
    puts("[xj380-frame-probe] frame callback");
    sleep(4); // Make a successful buffer visible long enough to inspect.
    wl_buffer_destroy(buffer);
    xdg_toplevel_destroy(toplevel);
    xdg_surface_destroy(shell_surface);
    wl_surface_destroy(surface);
    wl_display_flush(display);
    return 0;
}

int main(void)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    struct wl_display *display = wl_display_connect(NULL);
    if (!display) return 1;
    puts("[xj380-frame-probe] connected");
    struct probe probe = {0};
    static const struct wl_registry_listener listener = {.global = published, .global_remove = removed};
    struct wl_registry *registry = wl_display_get_registry(display);
    int result = 2;
    if (registry && wl_registry_add_listener(registry, &listener, &probe) == 0 &&
        wl_display_roundtrip(display) >= 0 && probe.compositor && probe.shm && probe.shell)
        result = submit(display, &probe);
    if (registry) wl_registry_destroy(registry);
    wl_display_disconnect(display);
    return result;
}
