#pragma once

#include <stdint.h>

// Stable, pointer-free display mode records shared by the kernel and XAPI.
// Refresh timing is reserved until a backend can report connector timings.
#define XJ_DISPLAY_MODE_ABI_VERSION 2U
#define XJ_DISPLAY_MODE_MAX 64U

#define XJ_DISPLAY_MODE_CURRENT (1U << 0)
#define XJ_DISPLAY_MODE_BOOT_ONLY (1U << 1)
#define XJ_DISPLAY_MODE_RUNTIME (1U << 2)
#define XJ_DISPLAY_MODE_PREFERRED (1U << 3)
#define XJ_DISPLAY_MODE_NATIVE (1U << 4)
#define XJ_DISPLAY_MODE_VALIDATED (1U << 5)
#define XJ_DISPLAY_MODE_CANDIDATE (1U << 6)
#define XJ_DISPLAY_MODE_DEFAULT (1U << 7)
// Larger logical desktop viewed through an unscaled, pointer-tracked scanout.
// reserved packs the physical viewport as width << 16 | height for these modes.
#define XJ_DISPLAY_MODE_PANNING (1U << 8)
#define XJ_DISPLAY_MODE_REVERT 0xffffffffU

enum XJDisplayModeSource
{
    XJ_DISPLAY_MODE_SOURCE_UNKNOWN = 0,
    XJ_DISPLAY_MODE_SOURCE_GOP = 1,
    XJ_DISPLAY_MODE_SOURCE_BACKEND = 2,
    XJ_DISPLAY_MODE_SOURCE_EDID = 3,
    XJ_DISPLAY_MODE_SOURCE_GENERATED = 4,
};

enum XJDisplayModeValidation
{
    XJ_DISPLAY_MODE_VALIDATION_NONE = 0,
    XJ_DISPLAY_MODE_VALIDATION_FIRMWARE = 1,
    XJ_DISPLAY_MODE_VALIDATION_BACKEND = 2,
    XJ_DISPLAY_MODE_VALIDATION_EDID = 3,
};

#define XJ_DISPLAY_CHANGE_ABI_VERSION 1U

enum XJDisplayChangeState
{
    XJ_DISPLAY_CHANGE_IDLE = 0,
    XJ_DISPLAY_CHANGE_QUEUED = 1,
    XJ_DISPLAY_CHANGE_APPLYING = 2,
    XJ_DISPLAY_CHANGE_COMPLETE = 3,
    XJ_DISPLAY_CHANGE_FAILED = 4,
    XJ_DISPLAY_CHANGE_CONFIRMING = 5,
    XJ_DISPLAY_CHANGE_ROLLED_BACK = 6,
};

struct XJDisplayMode
{
    uint32_t abi_version;
    uint32_t struct_size;
    uint32_t mode_id;
    uint32_t flags;
    uint32_t width;
    uint32_t height;
    uint32_t stride;
    uint32_t pixel_format;
    uint32_t refresh_millihz;
    uint32_t source;
    uint32_t validation;
    uint32_t reserved;
};
typedef struct XJDisplayMode XJDisplayMode;

struct XJDisplayModeChangeStatus
{
    uint32_t abi_version;
    uint32_t struct_size;
    uint32_t state;
    int32_t  result; // Remaining whole seconds (rounded up) while CONFIRMING, errno or zero otherwise.
    uint32_t requested_mode_id;
    uint32_t current_mode_id;
    uint64_t generation;
};
typedef struct XJDisplayModeChangeStatus XJDisplayModeChangeStatus;

#ifdef __cplusplus
extern "C" {
#endif

uint32_t display_mode_count();
int      display_mode_get(uint32_t index, XJDisplayMode *mode);
int      display_mode_find(uint32_t mode_id, XJDisplayMode *mode);
int      display_mode_current(XJDisplayMode *mode);
// The active GPU backend publishes whether the catalog can be applied without
// rebooting. The display worker commits the new current mode after a switch.
void display_mode_set_runtime_available(uint32_t available);
int  display_mode_set_current(uint32_t mode_id);
// Return display dimensions discovered from the boot-time EDID handoff.
// These records are capability inputs only. A GPU provider must validate them
// before publishing the runtime catalog.
uint32_t display_mode_get_edid_mode_count();
int      display_mode_get_edid_mode(uint32_t index, XJDisplayMode *mode);
// Persisted display policy. `is_default` selects the current backend's best
// mode at startup, while a zero value keeps the validated dimensions fixed.
int      display_mode_load_persistent(uint32_t *width, uint32_t *height, uint32_t *is_default);
int      display_mode_save_persistent(uint32_t width, uint32_t height, uint32_t is_default);
// A GPU provider publishes a complete, backend-validated catalog. The kernel
// copies the records and exposes them to XAPI without retaining provider memory.
void display_mode_set_backend_catalog(const XJDisplayMode *modes, uint32_t count);

#ifdef __cplusplus
}
#endif
