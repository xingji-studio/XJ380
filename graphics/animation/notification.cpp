#include <graphics/animation_notification.h>
#include <fs/vfs/vfs.h>
#include <pipe.h>
#include <syscall/pxapi.h>
#include <syscall/syscall.h>
#include <xanimation.h>

static lock_queue *notification_file_table(WINDOWLS *window)
{
    if (window == NULL || window->WinMPf == NULL || window->w_task == NULL) return NULL;
    tcb_t task = window->w_task;
    if (task->parent_group == NULL || task->status == DEATH || task->status == OUT) return NULL;
    if (task->message_pipe_read_fd < 0 || task->message_pipe_write_fd < 0 ||
        task->message_pipe_read_fd == task->message_pipe_write_fd)
        return NULL;
    return task->parent_group->file_open;
}

// The file-table lock pins both descriptors against sys_close() before the pipe
// lock is acquired. Do not use queue_get(): its returned pointer is unpinned.
static pipe_info_t *notification_pipe_locked(WINDOWLS *window, lock_queue *files, uint64_t *inode_out)
{
    tcb_t           task         = window->w_task;
    fd_file_handle *read_handle  = NULL;
    fd_file_handle *write_handle = NULL;
    for (lock_node *node = files->head; node != NULL; node = node->next)
    {
        if (node->index == (size_t)task->message_pipe_read_fd) read_handle = (fd_file_handle *)node->data;
        if (node->index == (size_t)task->message_pipe_write_fd) write_handle = (fd_file_handle *)node->data;
    }
    if (read_handle == NULL || write_handle == NULL || read_handle->node == NULL || write_handle->node == NULL)
        return NULL;

    vfs_node_t read_node  = read_handle->node;
    vfs_node_t write_node = write_handle->node;
    if (!(read_node->type & file_pipe) || !(write_node->type & file_pipe) ||
        read_node->inode != write_node->inode || read_node->dev != write_node->dev)
        return NULL;

    pipe_specific_t *read_spec  = (pipe_specific_t *)read_node->handle;
    pipe_specific_t *write_spec = (pipe_specific_t *)write_node->handle;
    if (read_spec == NULL || write_spec == NULL || read_spec->write || !write_spec->write ||
        read_spec->info == NULL || read_spec->info != write_spec->info)
        return NULL;

    pipe_info_t *pipe = write_spec->info;
    if (pipe->read_spec != read_spec || pipe->write_spec != write_spec) return NULL;
    *inode_out = write_node->inode;
    return pipe;
}

bool animation_notification_channel(WINDOWLS *window, uint64_t *inode_out)
{
    if (inode_out == NULL) return false;
    lock_queue *files = notification_file_table(window);
    if (files == NULL) return false;

    uint64_t inode = 0;
    spin_lock(&files->lock);
    pipe_info_t *pipe  = notification_pipe_locked(window, files, &inode);
    bool         valid = false;
    if (pipe != NULL)
    {
        spin_lock(&pipe->lock);
        valid = pipe->buf != NULL && pipe->read_fds > 0 && pipe->write_fds > 0;
        spin_unlock(&pipe->lock);
    }
    spin_unlock(&files->lock);
    if (valid) *inode_out = inode;
    return valid;
}

bool animation_try_notify(WINDOWLS *window, uint64_t animation_id, uint64_t tag, uint64_t expected_pipe_inode)
{
    lock_queue *files = notification_file_table(window);
    if (files == NULL) return false;

    MessageInfoFormat message = {};
    message.WinMpf   = window->WinMPf;
    message.msg_type = MSG_ANIMATION;
    message.hData    = animation_id;
    message.lData    = tag;

    task_block_list_t *waiters = NULL;
    bool               written = false;
    uint64_t           inode   = 0;
    spin_lock(&files->lock);
    pipe_info_t *pipe = notification_pipe_locked(window, files, &inode);
    if (pipe != NULL && inode == expected_pipe_inode)
    {
        spin_lock(&pipe->lock);
        if (pipe->buf != NULL && pipe->read_fds > 0 && pipe->write_fds > 0 && pipe->ptr <= PIPE_BUFF &&
            PIPE_BUFF - pipe->ptr >= sizeof(message))
        {
            memcpy(pipe->buf + pipe->ptr, &message, sizeof(message));
            pipe->ptr += sizeof(message);
            waiters                 = pipe->blocking_read.next;
            pipe->blocking_read.next = NULL;
            // Match pipefs's waiter lifetime boundary: wake while the pipe is
            // pinned, rather than retaining raw TCBs after unlocking. This
            // scheduler operation only updates state/EEVDF fields; it neither
            // waits, allocates nor acquires another lock. Free nodes afterward.
            for (task_block_list_t *waiter = waiters; waiter != NULL; waiter = waiter->next)
            {
                scheduler_wake_task(waiter->thread);
            }
            written = true;
        }
        spin_unlock(&pipe->lock);
    }
    spin_unlock(&files->lock);

    while (waiters != NULL)
    {
        task_block_list_t *next = waiters->next;
        free(waiters);
        waiters = next;
    }
    return written;
}
