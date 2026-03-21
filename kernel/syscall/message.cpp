#include <cpu/msr.h>
#include <errno.h>
#include <pctable/gdt.h>
#include <pctable/idt.h>
#include <proto.hpp>
#include <stdint.h>
#include <fs/vfs/vfs.h>
#include <syscall/syscall.h>
#include <task/pcb.h>
#include <mm/frame.h>
#include <task/poll.h>

bool init_message_channel(tcb_t task)
{
    if (task == NULL) return false;
    if (task->message_read_handle != NULL && task->message_write_handle != NULL) return true;
    if (task->message_read_handle != NULL || task->message_write_handle != NULL) {
        destroy_message_channel(task);
    }
    return pipe_create_pair(NULL, 0, &task->message_read_handle, &task->message_write_handle) == 0;
}

void destroy_message_channel(tcb_t task)
{
    if (task == NULL) return;
    if (task->message_read_handle != NULL) {
        pipe_release_handle(task->message_read_handle);
        task->message_read_handle = NULL;
    }
    if (task->message_write_handle != NULL) {
        pipe_release_handle(task->message_write_handle);
        task->message_write_handle = NULL;
    }
}

int message_open_fd(tcb_t task)
{
    if (task == NULL) return -EINVAL;
    if (!init_message_channel(task)) return -ENOMEM;

    fd_file_handle *dup_handle = fd_dup(task->message_read_handle);
    if (dup_handle == NULL) return -ENOMEM;

    size_t fd = queue_enqueue(task->parent_group->file_open, dup_handle);
    if (fd == (size_t)-1) {
        pipe_release_handle(dup_handle);
        return -ENOMEM;
    }
    dup_handle->fd = fd;
    return (int)fd;
}

void init_window_message(WINDOWLSP window, MsgPrcor func)
{
    tcb_t current = window->w_task;
    window->WinMPf = func;

    if (current->message_queue == NULL)
    {
        current->message_queue = queue_init();
        create_message_thread((void *)(XJ380_PRIVATE_MESSAGE_REVERT_ADDRESS + XPSR_OFFEST),
                            "Window Message Thread", current->parent_group,
                            strdup(current->str_cwd), current);
    }
    init_message_channel(current);
}

// Message thread
void message_thread(tcb_t task)
{
    uint64_t msg_type, hData, lData;
    MsgPrcor func;
    while (true)
    {
        uint64_t      ret = 0;
        register long r10 __asm__("r10") = (uint64_t)&func;
        register long r8 __asm__("r8")   = (uint64_t)task;
        __asm__ __volatile__("syscall"
                            : "=a"(ret)
                            : "a"(SXAH_MESSAGE_ASK), "D"((uint64_t)&msg_type), "S"((uint64_t)&hData), "d"((uint64_t)&lData), "r"(r10), "r"(r8)
                            : "rcx", "r11", "memory");
        if (ret)
        {
            func(msg_type, hData, lData);
        }
        __asm__ volatile("pause\n\t");
    }
}

uint64_t message_ask(uint64_t msg_type_p, uint64_t hdatap, uint64_t ldatap, uint64_t funcp, uint64_t taskp)
{
    uint64_t *msg_type = (uint64_t *)msg_type_p;
    uint64_t *hData    = (uint64_t *)hdatap;
    uint64_t *lData    = (uint64_t *)ldatap;
    MsgPrcor *func     = (MsgPrcor *)funcp;
    tcb_t     current  = (tcb_t)taskp;

    if (current->message_queue != NULL && current->message_queue->size > 0)
    {
        lock_node *qc        = current->message_queue->head;
        MessageInfoFormat *mif = (MessageInfoFormat *)qc->data;
        *func     = mif->WinMpf;
        *msg_type = mif->msg_type;
        *hData    = mif->hData;
        *lData    = mif->lData;
        free(mif);
        queue_remove_at(current->message_queue, qc->index);
        return 1;
    }
    return 0;
}

void do_message(uint64_t msg_type, uint64_t hData, uint64_t lData, MsgPrcor WinMpf, tcb_t ftask)
{
    tcb_t current = ftask;

    if (current->parent_group->xtttp_stc->wait_for_getch && msg_type == MSG_CHAR)
    {
        current->parent_group->xtttp_stc->char_for_getch = lData;
        current->parent_group->xtttp_stc->wait_for_getch = false;
    }

    if (WinMpf != NULL && ftask->message_queue != NULL)
    {
        MessageInfoFormat *mif = (MessageInfoFormat *)malloc(sizeof(MessageInfoFormat));
        mif->WinMpf   = WinMpf;
        mif->msg_type = msg_type;
        mif->hData    = hData;
        mif->lData    = lData;
        queue_enqueue(ftask->message_queue, mif);
    }

    if (init_message_channel(ftask) && ftask->message_write_handle != NULL && ftask->message_write_handle->node != NULL)
    {
        int poll_events = vfs_poll(ftask->message_write_handle->node, EPOLLOUT);
        if (poll_events & EPOLLOUT)
        {
            XGuiEventPacket packet = {
                .msg_type = msg_type,
                .hData    = hData,
                .lData    = lData,
            };
            vfs_write(ftask->message_write_handle->node, &packet, 0, sizeof(packet));
        }
    }
}

void init_message()
{
    page_map_range_to_random(get_current_directory(),
                             XJ380_PRIVATE_MESSAGE_REVERT_ADDRESS, 1,
                             PTE_PRESENT | PTE_WRITEABLE | PTE_USER);

    memcpy((void *)(XJ380_PRIVATE_MESSAGE_REVERT_ADDRESS + XPSR_OFFEST),
           (void *)message_thread, 0xff);
    write_serial_fmt("XJ380 Message Initialize Success.\n");
}
