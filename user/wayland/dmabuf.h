// SPDX-License-Identifier: Apache-2.0
#pragma once

// Included by the native adapter after its syscall helpers. GPU operations
// happen on the Wayland event-loop thread, outside all desktop spin locks.
namespace native_dmabuf {
struct Image
{
    int            fd, prime_fd;
    GfxRenderImage info;
    void          *mapping;
    bool           inverted;
    uint32_t       capture_handle, capture_resource, source_resource;
};

struct Capture
{
    int fd;
    uint32_t width, height;
};

void release_capture(void *, void *opaque)
{
    auto *capture = static_cast<Capture *>(opaque);
    if (!capture) return;
    if (capture->fd >= 0) close_fd(nullptr, capture->fd);
    free(capture);
}

void *capture(void *, void *opaque)
{
    auto *image = static_cast<Image *>(opaque);
    if (image->prime_fd < 0 || call(XAPI_WINDOW_GPU_IMAGE, XWINDOW_GPU_QUERY, 0) != XWINDOW_GPU_VERSION)
        return nullptr;
    auto *result = static_cast<Capture *>(calloc(1, sizeof(Capture)));
    if (!result) return nullptr;
    GfxRenderCapture request{GFX_RENDER_CAPTURE_VERSION,
                             image->inverted ? GFX_RENDER_CAPTURE_Y_INVERTED : 0U,
                             image->prime_fd, -1, 0, 0, 0, 0};
    if (call(SYS_IOCTL, image->fd, GFX_RENDER_IMAGE_CAPTURE, uint64_t(&request)))
    {
        free(result);
        return nullptr;
    }
    *result = {request.image_fd, request.width, request.height};
    return result;
}

bool read_capture(void *opaque, uint8_t *pixels)
{
    auto *capture = static_cast<Capture *>(opaque);
    XWindowGpuRead request{XWINDOW_GPU_VERSION, 0, capture->fd, 0, uint64_t(pixels), capture->width, capture->height};
    return !call(XAPI_WINDOW_GPU_IMAGE, XWINDOW_GPU_READ, uint64_t(&request));
}

int open_render()
{
    return int(call(SYS_OPEN, uint64_t("/dev/dri/renderD128"), 2 | 02000000));
}

bool available()
{
    int fd = open_render();
    if (fd < 0) return false;
    GfxRenderImage info = {};
    info.version        = GFX_RENDER_IMAGE_VERSION;
    int64_t result      = call(SYS_IOCTL, fd, GFX_RENDER_IMAGE_QUERY, uint64_t(&info));
    close_fd(nullptr, fd);
    return result == -2; // ENOENT for handle zero proves the metadata query exists.
}

void destroy(void *, void *opaque)
{
    auto *image = static_cast<Image *>(opaque);
    if (image->mapping) call(SYS_MUNMAP, uint64_t(image->mapping), uint64_t(image->info.stride) * image->info.height);
    // Closing this private context drops its GEM binding. The exporter and
    // other imports retain independent GPU references.
    if (image->fd >= 0) close_fd(nullptr, image->fd);
    if (image->prime_fd >= 0) close_fd(nullptr, image->prime_fd);
    free(image);
}

void *import(void *, int fd, const xjwayland::Dmabuf &d)
{
    auto *image = static_cast<Image *>(calloc(1, sizeof(Image)));
    if (!image) return nullptr;
    image->prime_fd = -1;
    image->fd = open_render();
    struct
    {
        uint32_t handle, flags;
        int32_t  fd;
    } prime             = {0, 0, fd};
    bool ok             = image->fd >= 0 && !call(SYS_IOCTL, image->fd, 0xc00c642eU, uint64_t(&prime));
    image->info.version = GFX_RENDER_IMAGE_VERSION;
    image->info.handle  = prime.handle;
    ok                  = ok && !call(SYS_IOCTL, image->fd, GFX_RENDER_IMAGE_QUERY, uint64_t(&image->info));
    const auto &i       = image->info;
    const bool bgra = i.format == GFX_RENDER_IMAGE_ARGB8888 || i.format == GFX_RENDER_IMAGE_XRGB8888;
    const bool opaque_alpha = i.format == GFX_RENDER_IMAGE_XRGB8888 || i.format == GFX_RENDER_IMAGE_XBGR8888;
    ok = ok && (bgra || i.format == GFX_RENDER_IMAGE_ABGR8888 || i.format == GFX_RENDER_IMAGE_XBGR8888);
    ok = ok && i.width == d.width && i.height == d.height && i.stride == d.stride && i.format == d.format &&
         i.modifier == d.modifier && !d.offset && !(d.flags & ~1U) && !(i.flags & ~GFX_RENDER_IMAGE_STAGING);
    if (ok && (i.flags & GFX_RENDER_IMAGE_STAGING))
    {
        // The exported texture can have only one byte of guest backing. Keep
        // a private GPU texture with complete backing for the captured frame;
        // never interpret the producer's placeholder allocation as CPU pixels.
        struct
        {
            uint32_t handle, resource, bytes, blob;
        } info                 = {i.handle, 0, 0, 0};
        ok                     = ok && !call(SYS_IOCTL, image->fd, 0xc0106445U, uint64_t(&info));
        image->source_resource = info.resource;
        uint32_t size          = i.stride * i.height;
        struct
        {
            uint32_t target, format, bind, width, height, depth, arrays, level, samples, flags;
            uint32_t handle, resource, bytes, stride;
        } create = {2, bgra ? (opaque_alpha ? 2U : 1U) : (opaque_alpha ? 134U : 67U), 10,
                    i.width, i.height, 1, 1, 0, 0, 0, 0, 0, size, i.stride};
        ok                      = ok && !call(SYS_IOCTL, image->fd, 0xc0386444U, uint64_t(&create));
        image->capture_handle   = create.handle;
        image->capture_resource = create.resource;
    }
    else
        ok = ok && uint64_t(i.stride) * i.height <= i.bytes;
    struct
    {
        uint64_t offset;
        uint32_t handle, padding;
    } map = {0, image->capture_handle ? image->capture_handle : prime.handle, 0};
    ok    = ok && !call(SYS_IOCTL, image->fd, 0xc0106441U, uint64_t(&map));
    if (ok)
    {
        int64_t address = call(SYS_MMAP, 0, uint64_t(i.stride) * i.height, 1, 1, image->fd, map.offset);
        ok              = address > 0;
        if (ok) image->mapping = reinterpret_cast<void *>(address);
    }
    if (!ok)
    {
        char message[192];
        snprintf(message, sizeof(message), "WAYLAND_DMABUF_REJECT handle=%u image=%ux%u stride=%u format=%x bytes=%u\n",
                 prime.handle, i.width, i.height, i.stride, i.format, i.bytes);
        serial(message);
        destroy(nullptr, image);
        return nullptr;
    }
    image->inverted = d.flags & 1U;
    // Keep the original shared resource identity for later private captures.
    // Failure only declines the optional GPU route; CPU snapshots still work.
    image->prime_fd = int(call(32, fd)); // Linux/native dup, independently closed at import retirement.
    serial("WAYLAND_DMABUF_IMPORT implicit-rgba8 snapshot\n");
    return image;
}

bool snapshot(void *, void *opaque, uint8_t *pixels)
{
    auto       *image = static_cast<Image *>(opaque);
    const auto &i     = image->info;
    struct
    {
        uint32_t handle, flags;
    } wait = {i.handle, 0};
    // The queue barrier covers submitted producer work, including other
    // contexts. The fenced transfer completes before we touch its staging RAM.
    if (call(SYS_IOCTL, image->fd, 0xc0086448U, uint64_t(&wait))) return false;
    if (image->capture_handle)
    {
        // RESOURCE_COPY_REGION (opcode 17, 13 payload words). Both resources
        // are retained by this context through the real SUBMIT completion
        // fence. Subsequent readback only touches our private capture texture.
        uint32_t commands[] = {(13U << 16) | 17U, image->capture_resource, 0, 0, 0, 0,
                               image->source_resource, 0, 0, 0, 0, i.width, i.height, 1};
        uint32_t handles[]  = {i.handle, image->capture_handle};
        struct
        {
            uint32_t flags, bytes;
            uint64_t commands, handles;
            uint32_t count;
            int32_t  fence;
        } submit = {0, sizeof(commands), uint64_t(commands), uint64_t(handles), 2, -1};
        if (call(SYS_IOCTL, image->fd, 0xc0206442U, uint64_t(&submit))) return false;
    }
    {
        struct
        {
            uint32_t handle, x, y, z, width, height, depth, level, offset, stride, layer_stride;
        } transfer = {image->capture_handle ? image->capture_handle : i.handle,
                      0, 0, 0, i.width, i.height, 1, 0, 0, i.stride, i.stride * i.height};
        if (call(SYS_IOCTL, image->fd, 0xc02c6446U, uint64_t(&transfer))) return false;
    }
    for (uint32_t y = 0; y < i.height; ++y)
    {
        uint32_t    row    = image->inverted ? i.height - 1 - y : y;
        const auto *source = static_cast<const uint8_t *>(image->mapping) + size_t(row) * i.stride;
        auto       *target = pixels + size_t(y) * i.width * 4;
        const bool bgra = i.format == GFX_RENDER_IMAGE_ARGB8888 || i.format == GFX_RENDER_IMAGE_XRGB8888;
        const bool opaque_alpha = i.format == GFX_RENDER_IMAGE_XRGB8888 || i.format == GFX_RENDER_IMAGE_XBGR8888;
        if (bgra && !opaque_alpha)
            memcpy(target, source, i.width * 4);
        else
            for (uint32_t x = 0; x < i.width; ++x)
            {
                target[x * 4]     = source[x * 4 + (bgra ? 0 : 2)];
                target[x * 4 + 1] = source[x * 4 + 1];
                target[x * 4 + 2] = source[x * 4 + (bgra ? 2 : 0)];
                target[x * 4 + 3] = opaque_alpha ? 255 : source[x * 4 + 3];
            }
    }
    return true;
}

const xjwayland::DmabufBackend backend = {import, snapshot, destroy, capture, release_capture};
} // namespace native_dmabuf
