#pragma once

#include <fs/vfs/vfs.h>

int  xj380_kde_mouse_register();
void xj380_kde_mouse_set_active(bool active);
void xj380_kde_mouse_report(int dx, int dy, uint8_t buttons, int wheel, uint8_t source);
bool xj380_kde_mouse_is_endpoint(vfs_node_t node);
bool xj380_kde_mouse_is_file(vfs_node_t node);
int  xj380_kde_mouse_open(vfs_node_t endpoint, uint64_t flags, vfs_node_t *opened);
int  xj380_kde_mouse_ioctl(vfs_node_t node, uint32_t request, void *user);
