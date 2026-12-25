#pragma once

#include <stdint.h>

// Stable, pointer-free display mode records shared by the kernel and XAPI.
// Refresh timing is reserved until a backend can report connector timings.
#define XJ_DISPLAY_MODE_ABI_VERSION 1U
#define XJ_DISPLAY_MODE_MAX 64U

#define XJ_DISPLAY_MODE_CURRENT (1U << 0)
#define XJ_DISPLAY_MODE_BOOT_ONLY (1U << 1)
#define XJ_DISPLAY_MODE_RUNTIME (1U << 2)

#define XJ_DISPLAY_CHANGE_ABI_VERSION 1U

enum XJDisplayChangeState
{
    XJ_DISPLAY_CHANGE_IDLE = 0,
    XJ_DISPLAY_CHANGE_QUEUED = 1,
    XJ_DISPLAY_CHANGE_APPLYING = 2,
    XJ_DISPLAY_CHANGE_COMPLETE = 3,
    XJ_DISPLAY_CHANGE_FAILED = 4,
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
    uint32_t reserved[3];
};
typedef struct XJDisplayMode XJDisplayMode;

struct XJDisplayModeChangeStatus
{
    uint32_t abi_version;
    uint32_t struct_size;
    uint32_t state;
    int32_t  result;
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

#ifdef __cplusplus
}
#endif
