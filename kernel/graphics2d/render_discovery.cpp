// SPDX-License-Identifier: Apache-2.0
// Read-only, RAM-backed discovery for the registered DRM nodes. Each device
// owns only its subtree under /sys/dev/char.
#include <errno.h>
#include <fs/vfs/vfs.h>
#include <graphics/gpu_platform.h>
#include <proto.hpp>
#include <user/permissions.h>

namespace {
struct Entry
{
    const char *text;
};
struct Discovery
{
    Entry entries[16];
    int fsid;
    vfs_node_t mounted;
    unsigned used;
};
Discovery render, primary;
char       values[7][192];

int readonly_error()
{
    permissions_set_file_error(EROFS);
    return -EROFS;
}

errno_t invalid_mount(const char *, vfs_node_t)
{
    return -ENODEV;
}
void   ignored(void *) {}
void   ignored_open(void *, const char *, vfs_node_t) {}
size_t read_text(void *opaque, void *output, size_t offset, size_t bytes)
{
    const char *text   = static_cast<Entry *>(opaque)->text;
    size_t      length = text ? strlen(text) : 0;
    if (offset >= length) return 0;
    if (bytes > length - offset) bytes = length - offset;
    memcpy(output, text + offset, bytes);
    return bytes;
}
size_t invalid_write(void *, const void *, size_t, size_t)
{
    readonly_error();
    return size_t(-1);
}
size_t read_link(vfs_node_t node, void *output, size_t offset, size_t bytes)
{
    return read_text(node->handle, output, offset, bytes);
}
errno_t invalid_mk(void *, const char *, vfs_node_t)
{
    return readonly_error();
}
errno_t stat_node(void *, vfs_node_t)
{
    return 0;
}
errno_t invalid_ioctl(void *, size_t, void *)
{
    return -ENOTTY;
}
vfs_node_t invalid_dup(vfs_node_t)
{
    return NULL;
}
errno_t poll_node(void *, size_t events)
{
    return events & 5;
}
void *invalid_map(void *, void *, size_t, size_t, size_t, size_t)
{
    return NULL;
}
void invalid_resize(void *, uint64_t)
{
    readonly_error();
}
errno_t invalid_delete(void *, vfs_node_t)
{
    return readonly_error();
}
errno_t invalid_rename(void *, const char *)
{
    return readonly_error();
}

vfs_callback callbacks = {.mount    = invalid_mount,
                          .unmount  = ignored,
                          .open     = ignored_open,
                          .close    = ignored,
                          .read     = read_text,
                          .write    = invalid_write,
                          .readlink = read_link,
                          .mkdir    = invalid_mk,
                          .mkfile   = invalid_mk,
                          .link     = invalid_mk,
                          .symlink  = invalid_mk,
                          .stat     = stat_node,
                          .ioctl    = invalid_ioctl,
                          .dup      = invalid_dup,
                          .poll     = poll_node,
                          .map      = invalid_map,
                          .resize   = invalid_resize,
                          .del      = invalid_delete,
                          .rename   = invalid_rename};

int directory(const char *path)
{
    auto *node = vfs_open(path);
    if (!node) return vfs_mkdir_mode(path, 0755, 0, 0) ? -EIO : 0;
    int result = node->type == file_dir ? 0 : -ENOTDIR;
    vfs_close(node);
    return result;
}

vfs_node_t make_node(Discovery &tree, vfs_node_t parent, const char *name, unsigned type, const char *text,
                    vfs_node_t stable_root)
{
    if (tree.used == sizeof(tree.entries) / sizeof(tree.entries[0])) return NULL;
    auto *node = vfs_node_alloc(parent, name);
    if (!node) return NULL;
    Entry *entry = &tree.entries[tree.used++];
    entry->text  = text;
    node->type   = type;
    node->mode   = type == file_dir ? 0555 : 0444;
    node->handle = entry;
    node->fsid   = tree.fsid;
    node->root   = stable_root;
    node->size   = text ? strlen(text) : 0;
    if (parent) ++node->refcount; // Cached name and permanent immutable backend pin.
    return node;
}
int prepare_tree(Discovery &tree, const char *mount_path, const char *fs_name, vfs_node_t &mountpoint)
{
    const char *paths[] = {"/sys", "/sys/dev", "/sys/dev/char", mount_path};
    for (const char *path : paths)
        if (int result = directory(path)) return result;
    mountpoint = vfs_open(mount_path);
    if (!mountpoint) return -ENOENT;
    if (const int result = vfs_regist_checked(fs_name, &callbacks, -1, 0x62656572, &tree.fsid))
    {
        vfs_close(mountpoint);
        return result;
    }
    vfs_set_managed_lifetime(tree.fsid, true);
    vfs_set_readonly(tree.fsid, true);
    vfs_set_unmount_quiescence(tree.fsid, true);
    vfs_set_reject_overmount(tree.fsid, true);
    return 0;
}

int publish_tree(Discovery &tree, vfs_node_t mountpoint, vfs_node_t prepared)
{
    for (list_t link = prepared->child; link; link = link->next)
        static_cast<vfs_node_t>(link->data)->parent = mountpoint;
    int result;
    for (unsigned attempt = 0; attempt < 100; ++attempt)
    {
        result = vfs_publish_readonly_mount(mountpoint, prepared);
        if (result != -EBUSY) break;
        gpu_sleep_ns(1000000);
    }
    if (result) return result;
    free(prepared->name);
    free(prepared);
    tree.mounted = mountpoint; // Permanent owner; refuse accidental unmount/overmount.
    return 0;
}
} // namespace

int gfx_render_publish_info(const GpuPciDevice &pci)
{
    if (render.mounted) return 0;
    vfs_node_t mountpoint;
    if (const int result = prepare_tree(render, "/sys/dev/char/226:128", "drminfo", mountpoint)) return result;
    uint32_t subsystem = gpu_pci_read32(&pci, 0x2c);
    snprintf(values[0], sizeof(values[0]), "0x%04x\n", pci.vendor);
    snprintf(values[1], sizeof(values[1]), "0x%04x\n", pci.device);
    snprintf(values[2], sizeof(values[2]), "0x%04x\n", subsystem & 0xffff);
    snprintf(values[3], sizeof(values[3]), "0x%04x\n", subsystem >> 16);
    snprintf(values[4], sizeof(values[4]), "0x%02x\n", pci.revision);
    snprintf(values[5], sizeof(values[5]), "PCI_SLOT_NAME=%04x:%02x:%02x.%u\nPCI_ID=%04X:%04X\n", pci.segment, pci.bus,
             pci.slot, pci.function, pci.vendor, pci.device);
    snprintf(values[6], sizeof(values[6]), "0x%06x\n", pci.class_code);
    auto *prepared = make_node(render, NULL, "226:128", file_dir, NULL, mountpoint);
    auto *device   = prepared ? make_node(render, prepared, "device", file_dir, NULL, mountpoint) : NULL;
    bool  complete =
        device && make_node(render, device, "drm", file_dir, NULL, mountpoint) &&
        make_node(render, prepared, "uevent", file_none, "MAJOR=226\nMINOR=128\nDEVNAME=dri/renderD128\n", mountpoint) &&
        make_node(render, prepared, "dev", file_none, "226:128\n", mountpoint) &&
        make_node(render, device, "subsystem", file_symlink, "/sys/bus/pci", mountpoint) &&
        make_node(render, device, "uevent", file_none, values[5], mountpoint);
    const char *names[] = {"vendor", "device", "subsystem_vendor", "subsystem_device", "revision", "class"};
    for (unsigned index = 0; complete && index < sizeof(names) / sizeof(names[0]); ++index)
        complete = make_node(render, device, names[index], file_none, values[index == 5 ? 6 : index], mountpoint);
    if (!complete) return -ENOMEM; // Preserve private allocations; no partially published mount.
    if (const int result = publish_tree(render, mountpoint, prepared)) return result;
    write_serial_fmt("render DRM: PCI discovery %04x:%02x:%02x.%u vendor=%04x device=%04x\n", pci.segment, pci.bus,
                     pci.slot, pci.function, pci.vendor, pci.device);
    return 0;
}

int xj380_kms_publish_info()
{
    if (primary.mounted) return 0;
    vfs_node_t mountpoint;
    if (const int result = prepare_tree(primary, "/sys/dev/char/226:0", "kmsinfo", mountpoint)) return result;
    auto *prepared = make_node(primary, NULL, "226:0", file_dir, NULL, mountpoint);
    auto *device = prepared ? make_node(primary, prepared, "device", file_dir, NULL, mountpoint) : NULL;
    auto *drm = device ? make_node(primary, device, "drm", file_dir, NULL, mountpoint) : NULL;
    // libdrm uses the platform modalias as the stable bus identity. The GOP
    // presenter is not a PCI GPU and must not be paired with renderD128.
    if (!drm || !make_node(primary, drm, "card0", file_dir, NULL, mountpoint) ||
        !make_node(primary, prepared, "dev", file_none, "226:0\n", mountpoint) ||
        !make_node(primary, prepared, "uevent", file_none, "MAJOR=226\nMINOR=0\nDEVNAME=dri/card0\n", mountpoint) ||
        !make_node(primary, device, "subsystem", file_symlink, "/sys/bus/platform", mountpoint) ||
        !make_node(primary, device, "uevent", file_none, "MODALIAS=platform:xj380-kms\n", mountpoint))
        return -ENOMEM;
    return publish_tree(primary, mountpoint, prepared);
}
