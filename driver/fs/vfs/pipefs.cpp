#define ALL_IMPLEMENTATION
#include "pipe.h"
#include <proto.hpp>
#include <task/poll.h>
#include <fs/vfs/vfs.h>
#include <errno.h>

vfs_node_t pipefs_root = NULL;
int        pipefs_id   = 0;
int        pipefd_id   = 0;

void pipefs_open(void *parent, const char *name, vfs_node_t node) {
    (void)parent;
    (void)name;
    node->type = file_pipe;
}

static vfs_node_t pipefs_dup(vfs_node_t node) {
    if (node == NULL || node->handle == NULL) return NULL;

    pipe_specific_t *spec = (pipe_specific_t *)node->handle;
    pipe_info_t *pipe = spec->info;
    if (pipe == NULL) return NULL;

    vfs_node_t new_node = vfs_node_alloc(node->parent, node->name);
    if (new_node == NULL) return NULL;

    pipe_specific_t *new_spec = (pipe_specific_t *)malloc(sizeof(pipe_specific_t));
    if (new_spec == NULL) return NULL;

    new_node->type        = node->type;
    new_node->fsid        = node->fsid;
    new_node->mode        = node->mode;
    new_node->flags       = node->flags;
    new_node->size        = node->size;
    new_node->permissions = node->permissions;
    new_node->realsize    = node->realsize;

    new_spec->write       = spec->write;
    new_spec->info        = pipe;
    new_spec->node        = new_node;
    new_node->handle      = new_spec;

    spin_lock(&pipe->lock);
    if (new_spec->write) pipe->write_fds++;
    else pipe->read_fds++;
    pipe->assigned = pipe->ptr;
    spin_unlock(&pipe->lock);

    return new_node;
}

size_t pipefs_read(void *file, void *addr, size_t offset, size_t size) {
    (void)offset;
    if (size > PIPE_BUFF) size = PIPE_BUFF;

    pipe_specific_t *spec = (pipe_specific_t *)file;
    if (spec == NULL) return -EINVAL;
    if (spec->write) return -EBADF;

    pipe_info_t *pipe = spec->info;
    if (pipe == NULL) return -EINVAL;

    while (true) {
        spin_lock(&pipe->lock);
        uint32_t available = pipe->ptr;
        int write_fds = pipe->write_fds;
        spin_unlock(&pipe->lock);

        if (available > 0) break;
        if (write_fds == 0) return 0;
        scheduler_yield();
    }

    spin_lock(&pipe->lock);
    uint32_t to_read = MIN((uint32_t)size, pipe->ptr);
    if (to_read == 0) {
        spin_unlock(&pipe->lock);
        return 0;
    }

    memcpy(addr, pipe->buf, to_read);
    if (pipe->ptr > to_read) {
        memmove(pipe->buf, &pipe->buf[to_read], pipe->ptr - to_read);
    }
    pipe->ptr -= to_read;
    pipe->assigned = pipe->ptr;
    spin_unlock(&pipe->lock);

    return to_read;
}

static ssize_t pipe_write_inner(void *file, const void *addr, size_t size) {
    pipe_specific_t *spec = (pipe_specific_t *)file;
    if (spec == NULL) return -EINVAL;
    if (!spec->write) return -EBADF;

    pipe_info_t *pipe = spec->info;
    if (pipe == NULL) return -EINVAL;

    while (true) {
        spin_lock(&pipe->lock);
        size_t free_space = PIPE_BUFF - pipe->ptr;
        int read_fds = pipe->read_fds;
        spin_unlock(&pipe->lock);

        if (free_space >= size) break;
        if (read_fds == 0) return -EPIPE;
        scheduler_yield();
    }

    spin_lock(&pipe->lock);
    memcpy(&pipe->buf[pipe->ptr], addr, size);
    pipe->ptr += size;
    pipe->assigned = pipe->ptr;
    spin_unlock(&pipe->lock);

    return (ssize_t)size;
}

size_t pipefs_write(void *file, const void *addr, size_t offset, size_t size) {
    (void)offset;
    pipe_specific_t *spec = (pipe_specific_t *)file;
    if (spec == NULL) return -EINVAL;
    if (!spec->write) return -EBADF;

    size_t ret       = 0;
    size_t chunks    = size / PIPE_BUFF;
    size_t remainder = size % PIPE_BUFF;
    const uint8_t *src = (const uint8_t *)addr;

    if (chunks) {
        for (size_t i = 0; i < chunks; i++) {
            size_t cycle = 0;
            while (cycle != PIPE_BUFF) {
                ssize_t written = pipe_write_inner(file, src + i * PIPE_BUFF + cycle, PIPE_BUFF - cycle);
                if (written < 0) {
                    if (ret > 0) return ret;
                    return (size_t)written;
                }
                cycle += (size_t)written;
            }
            ret += cycle;
        }
    }

    if (remainder) {
        size_t cycle = 0;
        while (cycle != remainder) {
            ssize_t written = pipe_write_inner(file, src + chunks * PIPE_BUFF + cycle, remainder - cycle);
            if (written < 0) {
                if (ret > 0) return ret;
                return (size_t)written;
            }
            cycle += (size_t)written;
        }
        ret += cycle;
    }

    return ret;
}

int pipefs_ioctl(void *file, ssize_t cmd, ssize_t arg) {
    (void)file;
    (void)arg;
    switch (cmd) {
    default: return -ENOSYS;
    }
}

bool pipefs_close(void *current) {
    pipe_specific_t *spec = (pipe_specific_t *)current;
    if (spec == NULL) return true;

    pipe_info_t *pipe = spec->info;
    if (pipe == NULL) {
        free(spec);
        return true;
    }

    spin_lock(&pipe->lock);
    if (spec->write) {
        pipe->write_fds--;
    } else {
        pipe->read_fds--;
    }
    pipe->assigned = pipe->ptr;
    int write_fds = pipe->write_fds;
    int read_fds = pipe->read_fds;
    spin_unlock(&pipe->lock);

    if (pipefs_root != NULL) {
        pipefs_root->child = list_delete(pipefs_root->child, spec->node);
    }
    free(spec);

    if (write_fds == 0 && read_fds == 0) {
        free(pipe->buf);
        free(pipe);
    }

    return true;
}

int pipefs_poll(void *file, size_t events) {
    pipe_specific_t *spec = (pipe_specific_t *)file;
    if (spec == NULL) return -EINVAL;

    pipe_info_t *pipe = spec->info;
    if (pipe == NULL) return -EINVAL;

    int out = 0;

    spin_lock(&pipe->lock);
    if (events & EPOLLIN) {
        if (!pipe->write_fds) out |= EPOLLHUP;
        if (pipe->ptr > 0) out |= EPOLLIN;
    }

    if (events & EPOLLOUT) {
        if (!pipe->read_fds) out |= EPOLLHUP;
        if (pipe->ptr < PIPE_BUFF) out |= EPOLLOUT;
    }
    spin_unlock(&pipe->lock);
    return out;
}

int pipefs_mount(const char *handle, vfs_node_t node) {
    if ((uint64_t)handle != PIEFS_REGISTER_ID) return VFS_STATUS_FAILED;
    node->fsid  = pipefs_id;
    pipefs_root = node;
    return VFS_STATUS_SUCCESS;
}

static int dummy() {
    return -ENOSYS;
}

errno_t pipefs_stat(void *file, vfs_node_t node) {
    pipe_specific_t *spec = (pipe_specific_t *)file;
    if (spec == NULL) return -EINVAL;

    pipe_info_t *pipe = spec->info;
    if (pipe == NULL) return EOK;

    spin_lock(&pipe->lock);
    node->size = pipe->ptr;
    pipe->assigned = pipe->ptr;
    spin_unlock(&pipe->lock);
    return EOK;
}

static struct vfs_callback pipefs_callbacks = {
    .mount    = pipefs_mount,
    .unmount  = (vfs_unmount_t)empty,
    .open     = (vfs_open_t)pipefs_open,
    .close    = (vfs_close_t)pipefs_close,
    .read     = pipefs_read,
    .write    = pipefs_write,
    .readlink = (vfs_readlink_t)dummy,
    .mkdir    = (vfs_mk_t)empty,
    .mkfile   = (vfs_mk_t)empty,
    .link     = (vfs_mk_t)dummy,
    .symlink  = (vfs_mk_t)dummy,
    .del      = (vfs_del_t)empty,
    .rename   = (vfs_rename_t)empty,
    .map      = (vfs_mapfile_t)empty,
    .stat     = pipefs_stat,
    .ioctl    = (vfs_ioctl_t)pipefs_ioctl,
    .poll     = pipefs_poll,
    .dup      = pipefs_dup,
};

void pipefs_setup() {
    pipefs_id = vfs_regist("pipefs", &pipefs_callbacks, PIEFS_REGISTER_ID, 0x50495045);
    if (pipefs_id == VFS_STATUS_FAILED) {
        write_serial_fmt("pipefs_setup: register failed\n");
        return;
    }

    vfs_mkdir("/pipe");
    vfs_node_t pipe_dir = vfs_open("/pipe");
    if (pipe_dir == NULL) {
        write_serial_fmt("pipefs_setup: open /pipe failed\n");
        return;
    }

    if (vfs_mount((char *)PIEFS_REGISTER_ID, pipe_dir) == VFS_STATUS_FAILED) {
        write_serial_fmt("pipefs_setup: mount /pipe failed\n");
        vfs_close(pipe_dir);
        return;
    }

    write_serial_fmt("pipefs_setup: mounted at /pipe root=%p fsid=%d\n", pipe_dir, pipefs_id);
}
