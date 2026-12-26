#pragma once

#include <efi/fbc.h>
#include <graphics/accel2d_damage.h>
#include <stdint.h>

void     fbdev_setup(const FrameBufferConfig &fbc);
bool     fbdev_ready();
uint8_t *fbdev_active_framebuffer();
uint8_t *fbdev_kernel_framebuffer();
void     fbdev_present_region(uint32_t x1, uint32_t y1, uint32_t x2, uint32_t y2);
void     fbdev_present_kernel_region(uint32_t x1, uint32_t y1, uint32_t x2, uint32_t y2);
// Nonzero epoch only for direct firmware output. Observed copy returns that
// epoch after a store fence; a target switch (including ABA) returns zero.
uint64_t fbdev_direct_presentation_epoch();
uint64_t fbdev_present_kernel_region_observed(uint32_t x1, uint32_t y1, uint32_t x2, uint32_t y2);
struct FbdevDamageRect
{
    uint32_t x1, y1, x2, y2;
};

// Returns and clears the union of regions copied to the active presentation
// target since the previous call. A false result means the caller must update
// the full framebuffer conservatively.
bool fbdev_take_present_damage(FbdevDamageRect *damage);
struct FbdevPresentUpdate
{
    FbdevDamageRect damage;
    uint64_t generation;
    // A bounding union need not contain valid new pixels in its interior.
    bool exact, complete;
};
// The GPU-only display owner needs publication provenance as well as bounds.
// This consumes the same pending update as fbdev_take_present_damage.
bool fbdev_take_present_update(FbdevPresentUpdate *update);
struct FbdevPresentRegions
{
    uint64_t generation;
    G2DDamage damage;
};
// Consume the same update. An empty list with a generation means exact
// coverage is unavailable, such as after target replacement or overflow.
bool fbdev_take_present_regions(FbdevPresentRegions *update);
// Worker-owned display takeover. Target layout must match GOP; descriptors and
// pixel storage remain alive for the boot, including after replacement. Writers
// only copy RAM/mark damage; they never invoke a GPU or wait for its worker.
bool     fbdev_set_present_target(const FrameBufferConfig *target);
uint64_t fbdev_present_generation();

// Experimental firmware-only KMS. Arm before starting native producers, and
// never arm with an accelerated presenter. Direct overlay and native input
// delivery must use the same gate as fbdev copies.
class FbdevNativeAccess
{
    bool pinned_ = false;
    bool ready_ = false;

public:
    FbdevNativeAccess();
    ~FbdevNativeAccess();
    FbdevNativeAccess(const FbdevNativeAccess &) = delete;
    FbdevNativeAccess &operator=(const FbdevNativeAccess &) = delete;
    bool ready() const { return ready_; }
};

void fbdev_kms_arm();
// May sleep while native writers drain. Call from preemptible task context.
int fbdev_kms_acquire(void *);
void fbdev_kms_release(void *);
bool fbdev_kms_take_restore();
