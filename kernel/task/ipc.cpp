#include "task/ipc.h"
#include "mm/heap.h"
#include <fs/vfs/vfs.h>
#include <syscall/syscall.h>
#include <task/poll.h>

static void ipc_notify_user(pcb_t process, ipc_message_t message)
{
    if (process == NULL || message == NULL) return;
    if (process->ipc_write_handle == NULL || process->ipc_write_handle->node == NULL) return;

    int poll_events = vfs_poll(process->ipc_write_handle->node, EPOLLOUT);
    if (poll_events < 0 || !(poll_events & EPOLLOUT)) return;

    ipc_packet_t packet;
    memset(&packet, 0, sizeof(packet));
    packet.pid  = message->pid;
    packet.type = message->type;
    memcpy(packet.data, message->data, sizeof(packet.data));
    vfs_write(process->ipc_write_handle->node, &packet, 0, sizeof(packet));
}

void ipc_send(pcb_t process, ipc_message_t message) {
    if (process == NULL || message == NULL) { return; }
    if (process->ipc_queue == NULL) { return; }
    size_t index   = lock_queue_enqueue(process->ipc_queue, message);
    if (index != (size_t)-1) { message->index = index; }
    ipc_notify_user(process, message);
}

bool ipc_init_channel(pcb_t process)
{
    if (process == NULL) return false;
    if (process->ipc_read_handle != NULL && process->ipc_write_handle != NULL) return true;
    if (process->ipc_read_handle != NULL || process->ipc_write_handle != NULL) {
        ipc_shutdown_channel(process);
    }
    return pipe_create_pair(NULL, 0, &process->ipc_read_handle, &process->ipc_write_handle) == 0;
}

void ipc_shutdown_channel(pcb_t process)
{
    if (process == NULL) return;
    if (process->ipc_read_handle != NULL) {
        pipe_release_handle(process->ipc_read_handle);
        process->ipc_read_handle = NULL;
    }
    if (process->ipc_write_handle != NULL) {
        pipe_release_handle(process->ipc_write_handle);
        process->ipc_write_handle = NULL;
    }
}

int ipc_open_fd(pcb_t process)
{
    if (process == NULL) return -EINVAL;
    if (!ipc_init_channel(process)) return -ENOMEM;

    fd_file_handle *dup_handle = fd_dup(process->ipc_read_handle);
    if (dup_handle == NULL) return -ENOMEM;

    size_t fd = queue_enqueue(process->file_open, dup_handle);
    if (fd == (size_t)-1) {
        pipe_release_handle(dup_handle);
        return -ENOMEM;
    }
    dup_handle->fd = fd;
    return (int)fd;
}

void ipc_free_type(uint8_t type) {
    pcb_t pcb = get_current_task()->parent_group;
    if (pcb == NULL || pcb->ipc_queue == NULL) { return; }
    size_t count = pcb->ipc_queue->size;
    for (size_t i = 0; i < count; ++i) {
        ipc_message_t message = (ipc_message_t)queue_dequeue(pcb->ipc_queue);
        if (message == NULL) { break; }
        if (message->type == type) {
            free(message);
        } else {
            size_t index = lock_queue_enqueue(pcb->ipc_queue, message);
            if (index != (size_t)-1) { message->index = index; }
        }
    }
}

ipc_message_t ipc_recv(uint8_t type) {
    pcb_t pcb = get_current_task()->parent_group;
    if (pcb == NULL || pcb->ipc_queue == NULL) { return NULL; }
    size_t count = pcb->ipc_queue->size;
    for (size_t i = 0; i < count; ++i) {
        ipc_message_t message = (ipc_message_t)queue_dequeue(pcb->ipc_queue);
        if (message == NULL) { break; }
        if (message->type == type) { return message; }
        size_t index = lock_queue_enqueue(pcb->ipc_queue, message);
        if (index != (size_t)-1) { message->index = index; }
    }
    return NULL;
}

ipc_message_t ipc_recv_wait(uint8_t type) {
    ipc_message_t message = NULL;
    do {
        __asm__ volatile("pause");
        scheduler_yield();
        message = ipc_recv(type);
    } while (message == NULL);
    return message;
}

ipc_message_t ipc_recv_wait2(uint8_t type0, uint8_t type1) {
    ipc_message_t message = NULL;
    do {
        __asm__ volatile("pause");
        scheduler_yield();
        message = ipc_recv(type0);
        if (message == NULL) { message = ipc_recv(type1); }
    } while (message == NULL);
    return message;
}

