#include <cpu/msr.h>
#include <errno.h>
#include <mm/frame.h>
#include <pctable/gdt.h>
#include <pctable/idt.h>
#include <proto.hpp>
#include <stdint.h>
#include <syscall/syscall.h>
#include <task/pcb.h>

// 信号恢复函数
__attribute__((naked)) __attribute__((section(".text.revert"))) void message_revert()
{
    // 通过系统调用返回
    __asm__ __volatile__("syscall" : : "a"(SXAH_SYSCALL_RETURN) : "rcx", "r11", "memory");
}

extern uint8_t _revert_func_start[], _revert_func_end[];

void do_message(uint64_t msg_type, uint64_t hData, uint64_t lData, MsgPrcor WinMpf, tcb_t ftask)
{
    tcb_t current = ftask;

    // 看看需不需要getch?
    if (current->parent_group->xtttp_stc->wait_for_getch && msg_type == MSG_CHAR)
    {
        current->parent_group->xtttp_stc->char_for_getch = lData;
        current->parent_group->xtttp_stc->wait_for_getch = false;
    }

    // 检查是否有注册的信号处理函数
    if (WinMpf != NULL)
    {
        page_map_range(current->parent_group->pagedir, XJ380_PRIVATE_MESSAGE_REVERT_ADDRESS,
                       translate_address(get_kernel_pagedir(), (uint64_t)&_revert_func_start), 1,
                       PTE_PRESENT | PTE_WRITEABLE | PTE_USER);

        // current->parent_group->msgprci = true;
        // 准备信号处理栈
        create_signal_thread((void *)WinMpf, msg_type, hData, lData, XJ380_PRIVATE_MESSAGE_REVERT_ADDRESS,
                             current->parent_group);
    }
    // 空的就不用管了
}

void message_end()
{
    // get_current_task()->parent_group->msgprci = false;
    kill_thread(get_current_task()); // 他紫砂了
    while (true)
    {
        scheduler_yield();
        __asm__ volatile("pause\n\t");
    }
}

void init_message()
{
    write_serial_fmt("XJ380 Message Initialize Success.\n");
}
