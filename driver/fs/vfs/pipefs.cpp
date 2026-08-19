#define ALL_IMPLEMENTATION
#include "pipe.h"
#include <proto.hpp>
#include <task/poll.h>
#include <fs/vfs/vfs.h>
#include <errno.h>

vfs_node_t pipefs_root = NULL;
int        pipefs_id   = 0;
int        pipefd_id   = 0;

static bool pipe_waiter_contains(task_block_list_t *head, tcb_t task) {
    task_block_list_t *node = head->next;
    while (node != NULL) {
        if (node->thread == task) return true;
        node = node->next;
    }
    return false;
}

static bool pipe_add_waiter(task_block_list_t *head, tcb_t task) {
    if (task == NULL) return false;
    if (pipe_waiter_contains(head, task)) return true;

    task_block_list_t *node = (task_block_list_t *)malloc(sizeof(task_block_list_t));
    if (node == NULL) return false;
    node->thread = task;
    node->next = head->next;
    head->next = node;
    return true;
}

static task_block_list_t *pipe_take_waiters(task_block_list_t *head) {
    task_block_list_t *node = head->next;
    head->next = NULL;
    return node;
}

static void pipe_wake_waiters(task_block_list_t *node) {
    while (node != NULL) {
        task_block_list_t *next = node->next;
        scheduler_wake_task(node->thread);
        free(node);
        node = next;
    }
}

static bool pipe_can_destroy_locked(pipe_info_t *pipe) {
    return pipe->write_fds == 0 && pipe->read_fds == 0 && pipe->read_spec == NULL &&
           pipe->write_spec == NULL && pipe->active_operations == 0;
}

static void pipe_destroy(pipe_info_t *pipe) {
    free(pipe->buf);
    free(pipe);
}

static pipe_info_t *pipe_begin_operation(pipe_specific_t *spec) {
    if (spec == NULL || spec->info == NULL) return NULL;

    pipe_info_t *pipe = spec->info;
    spin_lock(&pipe->lock);
    pipe->active_operations++;
    spin_unlock(&pipe->lock);
    return pipe;
}

static size_t pipe_finish_operation(pipe_info_t *pipe, size_t result) {
    bool destroy = false;
    spin_lock(&pipe->lock);
    if (pipe->active_operations != 0) pipe->active_operations--;
    destroy = pipe_can_destroy_locked(pipe);
    spin_unlock(&pipe->lock);

    if (destroy) pipe_destroy(pipe);
    return result;
}

static void pipe_wait_on(pipe_info_t *pipe, task_block_list_t *head) {
    tcb_t current = get_current_task();
    if (current == NULL || current->task_level == TASK_IDLE_LEVEL) {
        spin_unlock(&pipe->lock);
        scheduler_yield();
        return;
    }

    if (!pipe_add_waiter(head, current)) {
        spin_unlock(&pipe->lock);
        scheduler_sleep_ns(1000000ULL);
        return;
    }

    current->wakeup_time = 0;
    current->status = WAIT;
    spin_unlock(&pipe->lock);

    while (current->status == WAIT) {
        scheduler_yield();
    }
    if (current->status == START) current->status = RUNNING;
}

void pipefs_open(void *parent, const char *name, vfs_node_t node) {
    (void)parent;
    (void)name;
    node->type = file_pipe;
}

size_t pipefs_read(void *file, void *addr, size_t offset, size_t size) {
    (void)offset;
    if (size == 0) return 0;
    if (size > PIPE_BUFF) size = PIPE_BUFF;

    pipe_specific_t *spec = (pipe_specific_t *)file;
    pipe_info_t *pipe = pipe_begin_operation(spec);
    if (pipe == NULL) return -EINVAL;

    while (true) {
        spin_lock(&pipe->lock);
        if (pipe->ptr != 0) {
            bool was_full = pipe->ptr == PIPE_BUFF;
            uint32_t to_read = MIN(size, pipe->ptr);
            memcpy(addr, pipe->buf, to_read);
            if (pipe->ptr > to_read) {
                memmove(pipe->buf, pipe->buf + to_read, pipe->ptr - to_read);
            }
            pipe->ptr -= to_read;
            task_block_list_t *waiters = pipe_take_waiters(&pipe->blocking_write);
            spin_unlock(&pipe->lock);
            pipe_wake_waiters(waiters);
            if (was_full) poll_notify_event();
            return pipe_finish_operation(pipe, to_read);
        }
        if (pipe->write_fds == 0) {
            spin_unlock(&pipe->lock);
            return pipe_finish_operation(pipe, 0);
        }
        pipe_wait_on(pipe, &pipe->blocking_read);
    }
}

static size_t pipe_write_inner(pipe_info_t *pipe, const void *addr, size_t size) {
    while (true) {
        spin_lock(&pipe->lock);
        if (pipe->read_fds == 0) {
            spin_unlock(&pipe->lock);
            return (size_t)-EPIPE;
        }
        if ((PIPE_BUFF - pipe->ptr) >= size) {
            bool was_empty = pipe->ptr == 0;
            memcpy(&pipe->buf[pipe->ptr], addr, size);
            pipe->ptr += size;
            task_block_list_t *waiters = pipe_take_waiters(&pipe->blocking_read);
            spin_unlock(&pipe->lock);
            pipe_wake_waiters(waiters);
            if (was_empty) poll_notify_event();
            return size;
        }
        pipe_wait_on(pipe, &pipe->blocking_write);
    }
}

size_t pipefs_write(void *file, const void *addr, size_t offset, size_t size) {
    (void)offset;
    if (size == 0) return 0;

    pipe_specific_t *spec = (pipe_specific_t *)file;
    pipe_info_t *pipe = pipe_begin_operation(spec);
    if (pipe == NULL) return -EINVAL;

    size_t ret       = 0;
    size_t chunks    = size / PIPE_BUFF;
    size_t remainder = size % PIPE_BUFF;
    if (chunks)
        for (size_t i = 0; i < chunks; i++) {
            size_t cycle = 0;
            while (cycle != PIPE_BUFF)
            {
                size_t wrote =
                    pipe_write_inner(pipe, (const char *)addr + i * PIPE_BUFF + cycle, PIPE_BUFF - cycle);
                if (wrote == (size_t)-EPIPE) return pipe_finish_operation(pipe, ret ? ret : wrote);
                cycle += wrote;
            }
            ret += cycle;
        }

    if (remainder) {
        size_t cycle = 0;
        while (cycle != remainder)
        {
            size_t wrote =
                pipe_write_inner(pipe, (const char *)addr + chunks * PIPE_BUFF + cycle, remainder - cycle);
            if (wrote == (size_t)-EPIPE) return pipe_finish_operation(pipe, ret ? ret : wrote);
            cycle += wrote;
        }
        ret += cycle;
    }

    return pipe_finish_operation(pipe, ret);
}

int pipefs_ioctl(void *file, ssize_t cmd, ssize_t arg) {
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

    bool release_spec = spec->node == NULL || spec->node->refcount == 0;
    bool free_pipe    = false;
    bool notify_poll  = false;
    task_block_list_t *read_waiters = NULL;
    task_block_list_t *write_waiters = NULL;

    spin_lock(&pipe->lock);
    if (spec->write) {
        if (pipe->write_fds > 0) pipe->write_fds--;
        if (pipe->write_fds == 0) {
            read_waiters = pipe_take_waiters(&pipe->blocking_read);
            notify_poll = true;
        }
    } else {
        if (pipe->read_fds > 0) pipe->read_fds--;
        if (pipe->read_fds == 0) {
            write_waiters = pipe_take_waiters(&pipe->blocking_write);
            notify_poll = true;
        }
    }
    if (release_spec) {
        if (spec->write && pipe->write_spec == spec) pipe->write_spec = NULL;
        if (!spec->write && pipe->read_spec == spec) pipe->read_spec = NULL;
        if (spec->node != NULL && spec->node->handle == spec) spec->node->handle = NULL;
        spec->info = NULL;
    }
    free_pipe = pipe_can_destroy_locked(pipe);
    spin_unlock(&pipe->lock);

    pipe_wake_waiters(read_waiters);
    pipe_wake_waiters(write_waiters);
    if (notify_poll) poll_notify_event();

    if (release_spec) {
        free(spec);
    }
    if (free_pipe) {
        pipe_destroy(pipe);
    }

    return true;
}

int pipefs_poll(void *file, size_t events) {
    pipe_specific_t *spec = (pipe_specific_t *)file;
    if (spec == NULL || spec->info == NULL) return EPOLLERR;

    pipe_info_t     *pipe = spec->info;

    int out = 0;

    spin_lock(&pipe->lock);
    if (spec->write) {
        if (pipe->read_fds == 0) out |= EPOLLERR | EPOLLHUP;
    } else if (pipe->write_fds == 0) {
        out |= EPOLLHUP;
    }

    if ((events & EPOLLIN) && pipe->ptr > 0) out |= EPOLLIN;

    if (events & EPOLLOUT) {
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
    pipe_info_t     *pipe = spec->info;
    if(pipe == NULL) return EOK;
    node->size = pipe->ptr;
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
    .del   = (vfs_del_t)empty,
    .rename   = (vfs_rename_t)empty,
    .map      = (vfs_mapfile_t)empty,
    .stat     = pipefs_stat,
    .ioctl    = (vfs_ioctl_t)pipefs_ioctl,
    .poll     = pipefs_poll,
    .dup      = (vfs_dup_t)empty,
    .resize   = (vfs_resize_t)dummy,
};

void pipefs_setup() {
    pipefs_id = vfs_regist("pipefs", &pipefs_callbacks, PIEFS_REGISTER_ID, 0x50495045);
    vfs_mkdir("/pipe");
    vfs_node_t node = vfs_open("/pipe");
    if (node == NULL) {
        write_serial_string("pipefs: open /pipe failed\n");
        return;
    }
    if (vfs_mount((const char *)PIEFS_REGISTER_ID, node) == VFS_STATUS_FAILED) {
        write_serial_string("pipefs: mount failed\n");
        return;
    }
}
