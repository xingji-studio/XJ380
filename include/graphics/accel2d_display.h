#pragma once

#include <graphics/accel2d_driver3.h>

#define G2D_DISPLAY_ABI_VERSION 1U

// Optional display extension for the currently registered ABI 3 renderer. A display owns
// its scanout storage: it must copy the source and wait for that copy before returning OK.
// It must never keep the source object, even while the copied image remains on screen.
typedef struct G2DDisplayOps
{
    uint32_t abi_version, struct_size;
    G2DStatus (*present)(void *context, void *source, const G2DSurfaceDesc *desc);
    // Optional size-versioned extension. damage is a half-open union since the last
    // successfully presented content version, or the full Surface after a source switch
    // or when history is unavailable.
    G2DStatus (*present_damage)(void *context, void *source, const G2DSurfaceDesc *desc,
                                const G2DRect *damage);
} G2DDisplayOps;

#ifdef __cplusplus
extern "C" {
#endif

G2DStatus g2d_register_display(void *context, const G2DDisplayOps *ops);
// Ordered presentation for concurrent producers. The queue retains the Surface and dependency
// fences; callers may release their references immediately after acceptance. The display uses
// the version produced by prior FIFO work. It is bound to the current renderer generation.
// Cancellation is effective only before the callback starts. Failure never presents CPU pixels
// through a lost device; completion waits for successful quiesce before releasing reservations.
// Its completion fence has zero rendering commands; display copies are not rendering counters.
G2DStatus g2d_submit_present(G2DSurface *surface, G2DFence *const *dependencies, uint32_t dependency_count,
                             G2DFence **completion);
// Synchronous, serialized with rendering, registration and cache eviction. BUSY means
// queued work, another executor or a CPU lease prevents admission; service/retry later.
// A successful present has consumed this version, but does not promise vertical blank.
// A failed device operation quiesces before reclamation; failed quiesce pins the cache.
G2DStatus g2d_present_surface(G2DSurface *surface);
// Atomic capability snapshot; zero if absent, disabled or quarantined. Not a device lease.
uint64_t  g2d_driver_capabilities(void);

#ifdef __cplusplus
}
#endif
