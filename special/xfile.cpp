/* Product XAPI file implementation must stay outside provider CLEAR_RUN. */
#include "../OpenXJ380/kernel/syscall/xapi/xfile.cpp"

#include <fs/ext4/ext4.h>
#include <xmount.h>

uint64_t do_xapi_QueryMountInfo(uint64_t user_path, uint64_t user_info)
{
    page_directory_t *pagedir = xapi_current_pagedir();
    if (!pagedir || !user_info) return (uint64_t)-EFAULT;

    char *path = NULL;
    int error = xapi_copy_string_from_user(&path, (const char *)user_path, XAPI_USER_PATH_MAX);
    if (error < 0) return (uint64_t)error;
    vfs_node_t node = vfs_open(path);
    free(path);
    if (!node) return (uint64_t)-vfs_last_error();
    if (!vfs_check_access(node, NULL, IME_FILE_STAT))
    {
        error = -vfs_last_error();
        vfs_close(node);
        return (uint64_t)error;
    }
    if (!node->is_mount || !(node->type & file_dir))
    {
        vfs_close(node);
        return (uint64_t)-ENODEV;
    }

    XMountInfo info = {};
    const char *name = node->name && node->name[0] ? node->name : "/";
    strncpy(info.name, name, sizeof(info.name) - 1);
    vfs_filesystem_t filesystem = get_filesystem_node(node);
    if (filesystem) strncpy(info.filesystem, filesystem->name, sizeof(info.filesystem) - 1);

    // Holding the open mount vnode prevents unmount while its backend reports
    // usage. Do not use statfs's compatibility defaults for other filesystems.
    struct statfs usage = {};
    error = -EOPNOTSUPP;
    if (ext4fs_owns_node(node)) error = ext4fs_statfs(node, &usage);
    else if (filesystem && !strcmp(filesystem->name, "fatfs")) error = fatfs_statfs(node, &usage);
    if (error == 0)
    {
        uint64_t block_size = usage.f_frsize ? usage.f_frsize : usage.f_bsize;
        if (block_size && usage.f_blocks <= (uint64_t)-1 / block_size)
        {
            uint64_t free_blocks = MIN(usage.f_bfree, usage.f_blocks);
            uint64_t available_blocks = MIN(usage.f_bavail, free_blocks);
            info.total_bytes = usage.f_blocks * block_size;
            info.free_bytes = free_blocks * block_size;
            info.available_bytes = available_blocks * block_size;
            info.flags |= XMOUNT_CAPACITY_VALID;
        }
        if (usage.f_flags & 1) info.flags |= XMOUNT_READ_ONLY;
    }
    vfs_close(node);
    if (!copy_to_user_pagedir(pagedir, (void *)user_info, &info, sizeof(info))) return (uint64_t)-EFAULT;
    return 0;
}
