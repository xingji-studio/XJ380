#include "internal.h"

G2DStatus g2d_check_layout(const G2DSurfaceDesc *desc, uint64_t *span, uint64_t *allocation)
{
    if (!desc || !desc->width || !desc->height || desc->width > 0x7fffffffU || desc->height > 0x7fffffffU)
        return G2D_INVALID;
    if (desc->format != G2D_RGBA8888 && desc->format != G2D_BGRA8888) return G2D_UNSUPPORTED;
    if (desc->alpha_mode != G2D_ALPHA_STRAIGHT && desc->alpha_mode != G2D_ALPHA_OPAQUE) return G2D_UNSUPPORTED;
    uint64_t row_bytes = (uint64_t)desc->width * 4;
    if (desc->stride_bytes < row_bytes || desc->stride_bytes > (uint64_t)(__SIZE_TYPE__)-1 / desc->height)
        return G2D_INVALID;
    *allocation = desc->stride_bytes * desc->height;
    *span       = desc->stride_bytes * (desc->height - 1) + row_bytes;
    return G2D_OK;
}

G2DStatus g2d_check_view(const G2DSurfaceView *view, uint32_t access)
{
    if (!view || !view->pixels || !view->access || (view->access & ~G2D_ACCESS_READ_WRITE) ||
        (view->access & access) != access)
        return G2D_INVALID;
    uint64_t  span, allocation;
    G2DStatus status = g2d_check_layout(&view->desc, &span, &allocation);
    if (status != G2D_OK) return status;
    if (view->bytes < span || span > (uintptr_t)-1 - (uintptr_t)view->pixels) return G2D_INVALID;
    return G2D_OK;
}

G2DStatus g2d_surface_wrap(G2DSurfaceView *view, const G2DSurfaceDesc *desc, void *pixels, uint64_t bytes,
                           uint32_t access)
{
    if (!view) return G2D_INVALID;
    G2DSurfaceView candidate = {};
    if (desc) candidate.desc = *desc;
    candidate.pixels = pixels;
    candidate.bytes  = bytes;
    candidate.access = access;
    G2DStatus status = g2d_check_view(&candidate, 0);
    *view            = status == G2D_OK ? candidate : G2DSurfaceView{};
    return status;
}

G2DStatus g2d_view_init_packed(G2DSurfaceView *view, void *pixels, uint32_t width, uint32_t height, uint32_t format,
                               uint32_t access)
{
    G2DSurfaceDesc desc = {width, height, (uint64_t)width * 4, format, G2D_ALPHA_STRAIGHT};
    uint64_t       span, allocation;
    G2DStatus      status = g2d_check_layout(&desc, &span, &allocation);
    if (status != G2D_OK)
    {
        if (view) *view = {};
        return status;
    }
    return g2d_surface_wrap(view, &desc, pixels, allocation, access);
}

G2DStatus g2d_surface_create(const G2DSurfaceDesc *desc, G2DSurface **surface)
{
    if (!surface) return G2D_INVALID;
    *surface = nullptr;
    uint64_t  span, allocation;
    G2DStatus status = g2d_check_layout(desc, &span, &allocation);
    if (status != G2D_OK) return status;
    G2DSurface *result = (G2DSurface *)malloc(sizeof(G2DSurface));
    if (!result) return G2D_NO_MEMORY;
    void *pixels = malloc((__SIZE_TYPE__)allocation);
    if (!pixels)
    {
        free(result);
        return G2D_NO_MEMORY;
    }
    memset(pixels, 0, (__SIZE_TYPE__)allocation);
    result->view            = {*desc, pixels, allocation, G2D_ACCESS_READ_WRITE};
    result->references      = 1;
    result->access_state    = 0;
    result->pending_jobs    = 0;
    result->content_version = 1;
    *surface                = result;
    return G2D_OK;
}

void g2d_surface_retain(G2DSurface *surface)
{
    if (surface) __atomic_add_fetch(&surface->references, 1U, __ATOMIC_RELAXED);
}

void g2d_surface_release(G2DSurface *surface)
{
    if (surface && __atomic_sub_fetch(&surface->references, 1U, __ATOMIC_ACQ_REL) == 0)
    {
        free(surface->view.pixels);
        free(surface);
    }
}

G2DStatus g2d_cpu_begin(G2DSurface *surface, uint32_t access, G2DSurfaceMap *map)
{
    // Callers initialize maps to zero and retain their own surface reference during acquisition.
    if (!surface || !map || map->surface || !access || (access & ~G2D_ACCESS_READ_WRITE)) return G2D_INVALID;
    uint32_t state = __atomic_load_n(&surface->access_state, __ATOMIC_ACQUIRE);
    uint32_t desired;
    if (access & G2D_ACCESS_WRITE)
    {
        if (state) return G2D_BUSY;
        desired = kG2DWriteLease;
    }
    else
    {
        if (state & (kG2DWriteLease | kG2DQueueLease) || state == kG2DQueueLease - 1) return G2D_BUSY;
        desired = state + 1;
    }
    if (!__atomic_compare_exchange_n(&surface->access_state, &state, desired, false, __ATOMIC_ACQUIRE,
                                     __ATOMIC_RELAXED))
        return G2D_BUSY;
    g2d_surface_retain(surface);
    map->view            = surface->view;
    map->view.access     = access;
    map->surface         = surface;
    map->content_version = __atomic_load_n(&surface->content_version, __ATOMIC_ACQUIRE);
    return G2D_OK;
}

G2DStatus g2d_cpu_end(G2DSurfaceMap *map, const G2DRect *dirty)
{
    if (!map || !map->surface) return G2D_INVALID;
    G2DSurface *surface = map->surface;
    if (map->view.access & G2D_ACCESS_WRITE)
    {
        if (dirty && (dirty->x < 0 || dirty->y < 0 || (uint64_t)dirty->x + dirty->width > surface->view.desc.width ||
                      (uint64_t)dirty->y + dirty->height > surface->view.desc.height))
            return G2D_INVALID; // Keep the lease so the caller can retry with a valid publication region.
        if (!dirty || (dirty->width && dirty->height))
            __atomic_add_fetch(&surface->content_version, 1ULL, __ATOMIC_RELEASE);
        __atomic_store_n(&surface->access_state, 0U, __ATOMIC_RELEASE);
    }
    else { __atomic_sub_fetch(&surface->access_state, 1U, __ATOMIC_RELEASE); }
    *map = {};
    g2d_surface_release(surface);
    return G2D_OK;
}

uint64_t g2d_surface_content_version(const G2DSurface *surface)
{
    return surface ? __atomic_load_n(&surface->content_version, __ATOMIC_ACQUIRE) : 0;
}

G2DStatus g2d_surface_describe(const G2DSurface *surface, G2DSurfaceDesc *desc)
{
    if (!surface || !desc) return G2D_INVALID;
    *desc = surface->view.desc;
    return G2D_OK;
}

bool g2d_surface_reserve(G2DSurface *surface)
{
    if (!surface->pending_jobs)
    {
        uint32_t expected = 0;
        if (!__atomic_compare_exchange_n(&surface->access_state, &expected, kG2DQueueLease, false, __ATOMIC_ACQ_REL,
                                         __ATOMIC_RELAXED))
            return false;
    }
    ++surface->pending_jobs;
    return true;
}

void g2d_surface_unreserve(G2DSurface *surface)
{
    if (--surface->pending_jobs == 0) __atomic_store_n(&surface->access_state, 0U, __ATOMIC_RELEASE);
}
