#include <graphics/render_file.h>

// The current XJ380 graphics stack has no Linux DRM render-file provider.
// Keep optional DRM probing on the normal VFS fallback path until one is
// registered; Wayland shared-memory buffers remain available.
#ifdef XJ380
bool gfx_render_is_endpoint(vfs_node_t)
{
    return false;
}

int gfx_render_open_file(vfs_node_t, uint64_t, vfs_node_t *result)
{
    if (result) *result = nullptr;
    return -ENODEV;
}

bool gfx_render_is_file(vfs_node_t)
{
    return false;
}

int gfx_render_ioctl(vfs_node_t, uint32_t, void *)
{
    return -ENOTTY;
}

bool gfx_prime_is_file(vfs_node_t)
{
    return false;
}

int64_t gfx_prime_seek(vfs_node_t, int64_t, size_t)
{
    return -ESPIPE;
}
#endif
