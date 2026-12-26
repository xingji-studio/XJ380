#pragma once

#include <drm/xj380_drm.h>
#include <fs/vfs/vfs.h>

// Registration is product-owned and opt-in. A successful acquire callback
// must hold the physical display lease until release; otherwise fail closed.
int  xj380_kms_register(uint32_t width, uint32_t height, const xj380_drm::Backend &backend, bool (*can_open)(),
                        bool primary_master);
bool xj380_kms_admin_session();
bool xj380_kms_authenticated_admin_session();
bool xj380_kms_authenticated_session();
int  xj380_kms_present_gop(void *context, const xj380_drm::Framebuffer &frame, uint64_t &completed_ns);
bool xj380_kms_is_endpoint(vfs_node_t node);
bool xj380_kms_is_file(vfs_node_t node);
int  xj380_kms_open(vfs_node_t node, uint64_t flags, vfs_node_t *opened);
int  xj380_kms_ioctl(vfs_node_t node, uint32_t request, void *user);
