#include "task/pcb.h"
#include "cpu/regio.h"
#include "krlibc.h"
#include "mm/heap.h"
#include "mm/page.h"
#include "proto.h"
#include "elf_util.h"
#include "pctable/idt.h"
#include "sysuser.h"

#define PUSH_STACK(stack, value) *(--stack) = value
static size_t now_pid         = 0;
size_t        now_tid         = 0;
lock_queue   *pcb_group_queue = NULL;
pcb_t         kernel_group    = NULL;

[[noreturn]] void process_exit()
{
    uint64_t rax = 0;
    __asm__("movq %%rax,%0" ::"r"(rax) :);
    write_serial_string("Kernel thread exit, Code: ");
    write_serial_dec(rax);
    write_serial_string("\n");
    //    kill_thread(get_current_task());
    while (true)
        __asm__ volatile("hlt");
}

size_t create_kernel_thread(void *_start, void *args, char *name, pcb_t pcb)
{
    close_interrupt;
    disable_scheduler();
    tcb_t new_task = (tcb_t)malloc(KERNEL_STACK_SIZE);

    memset(new_task, 0, KERNEL_STACK_SIZE);

    if (pcb == NULL)
    {
        new_task->group_index  = queue_enqueue(kernel_group->thread_queue, new_task);
        new_task->tid          = now_tid++;
        new_task->parent_group = kernel_group;
    }
    else
    {
        queue_enqueue(pcb->thread_queue, new_task);
        new_task->tid          = now_tid++;
        new_task->parent_group = pcb;
    }

    new_task->task_level = TASK_KERNEL_LEVEL;
    new_task->cpu_id     = get_current_cpu()->processor_id;
    memcpy(new_task->name, name, strlen(name) + 1);

    ptr_cast_t cast;
    cast.ptr             = new_task;
    cast.val            += KERNEL_STACK_SIZE;
    uint64_t *stack_top  = (uint64_t *)(cast.ptr);
    PUSH_STACK(stack_top, (uint64_t)args);
    PUSH_STACK(stack_top, (uint64_t)process_exit);
    PUSH_STACK(stack_top, (uint64_t)_start);
    new_task->context0.rflags = 0x202;
    new_task->context0.rip    = (uint64_t)_start;
    new_task->context0.rsp    = (uint64_t)stack_top;                        // 设置上下文
    new_task->kernel_stack    = (new_task->context0.rsp &= ~(uint64_t)0xF); // 栈16字节对齐
    new_task->context0.cs     = 0x8;
    new_task->context0.ss     = 0x10;
    new_task->context0.es     = 0x10;
    new_task->context0.ds     = 0x10;
    new_task->status          = CREATE;

    new_task->fs_base = (uint64_t)new_task;
    add_task(new_task);
    enable_scheduler();
    open_interrupt;
    return new_task->tid;
}

void process_setup()
{
    pcb_group_queue     = queue_init();
    pcb_t kernel_pcb    = (pcb_t)malloc(sizeof(struct process_control_block));
    kernel_pcb->pid     = now_pid++;
    kernel_pcb->pagedir = get_kernel_pagedir();
    strcpy(kernel_pcb->name, "XSK System");
    kernel_pcb->parent_task = kernel_pcb;
    kernel_pcb->status      = RUNNING;
    kernel_pcb->queue_index = queue_enqueue(pcb_group_queue, kernel_pcb);
    kernel_group            = kernel_pcb;

    tcb_t idle_thread         = (tcb_t)malloc(KERNEL_STACK_SIZE);
    idle_thread->tid          = now_tid++;
    idle_thread->parent_group = kernel_pcb;
    idle_thread->kernel_stack = get_rsp();
    idle_thread->status       = RUNNING;
    strcpy(idle_thread->name, "idle thread");
    idle_thread->group_index  = queue_enqueue(kernel_pcb->thread_queue, idle_thread);
    idle_thread->context0.rsp = get_rsp();
    set_kernel_stack(get_rsp());
    idle_thread->queue_index = queue_enqueue(get_current_cpu()->scheduler_queue, idle_thread);

    write_serial_fmt("Setup process <%s> PID:%zu\n", kernel_pcb->name, kernel_pcb->pid);
}

static uint64_t push_slice(uint64_t ustack, uint8_t *slice, uint64_t len) {
    uint64_t tmp_stack  = ustack;
    tmp_stack          -= len;
    tmp_stack          -= (tmp_stack % 0x08);
    memcpy((void *)tmp_stack, slice, len);
    return tmp_stack;
}

static uint64_t build_user_stack(tcb_t task, uint64_t sp, uint64_t entry_point, uint64_t link_start,
                                 uint8_t *link_data, size_t link_size) {
    // uint64_t env_i  = 0;
    uint64_t argv_i = 0;

    ucb_t user = task->parent_group->user;
    char *argv[50];
    int   argc = cmd_parse(task->parent_group->cmdline, argv, ' ');

    // char **envp = task->parent_group->envp ? task->parent_group->envp : user->envp;

    uint64_t tmp_stack = sp;
    tmp_stack          = push_slice(tmp_stack, (uint8_t *)task->name, strlen(task->name) + 1);

    uint64_t execfn_ptr = tmp_stack;

    // uint64_t *envps = (uint64_t *)malloc(1024);
    // memset(envps, 0, 1024);
    uint64_t *argvps = (uint64_t *)malloc(1024);
    memset(argvps, 0, 1024);
    /*
    if (envp != NULL) {
        for (env_i = 0; env_i < (task->parent_group->envp ? task->parent_group->envc : user->envc);
             env_i++) {
            tmp_stack    = push_slice(tmp_stack, (uint8_t *)envp[env_i], strlen(envp[env_i]) + 1);
            envps[env_i] = tmp_stack;
        }
    }
    */
    if (argv != NULL) {
        for (argv_i = 0; argv_i < argc; argv_i++) {
            tmp_stack = push_slice(tmp_stack, (uint8_t *)argv[argv_i], strlen(argv[argv_i]) + 1);
            argvps[argv_i] = tmp_stack;
        }
    }

    uint64_t total_length = 2 * sizeof(uint64_t) + 7 * 2 * sizeof(uint64_t) +
                            (argv_i + 0) * sizeof(uint64_t) + sizeof(uint64_t) + sizeof(uint64_t);
    tmp_stack -= (tmp_stack - total_length) % 0x10;

    // push auxv
    uint8_t *tmp = (uint8_t *)malloc(2 * sizeof(uint64_t));
    memset(tmp, 0, 2 * sizeof(uint64_t));
    tmp_stack = push_slice(tmp_stack, tmp, 2 * sizeof(uint64_t));

    page_map_range_to_random(get_current_directory(), EHDR_START_ADDR,
                             get_current_task()->parent_group->elf_size,
                             PTE_PRESENT | PTE_WRITEABLE | PTE_USER);
    memcpy((void *)EHDR_START_ADDR, get_current_task()->parent_group->elf_file,
           get_current_task()->parent_group->elf_size);

    if (link_data != NULL) {
        page_map_range_to_random(get_current_directory(), INTERPRETER_EHDR_ADDR, link_size,
                                 PTE_PRESENT | PTE_WRITEABLE | PTE_USER);
        memcpy((void *)INTERPRETER_EHDR_ADDR, link_data, link_size);
    }

    Elf64_Ehdr *ehdr = (Elf64_Ehdr *)EHDR_START_ADDR;

    Elf64_Phdr *phdrs =
        (Elf64_Phdr *)(ehdr->e_phoff + get_current_task()->parent_group->load_start);

    ((uint64_t *)tmp)[0] = AT_NULL;
    ((uint64_t *)tmp)[1] = 0;

    if (link_data != NULL) {
        ((uint64_t *)tmp)[0] = AT_PHDR;
        ((uint64_t *)tmp)[1] = (uint64_t)phdrs;
        tmp_stack            = push_slice(tmp_stack, tmp, 2 * sizeof(uint64_t));

        ((uint64_t *)tmp)[0] = AT_PHENT;
        ((uint64_t *)tmp)[1] = sizeof(Elf64_Phdr);
        tmp_stack            = push_slice(tmp_stack, tmp, 2 * sizeof(uint64_t));

        ((uint64_t *)tmp)[0] = AT_PHNUM;
        ((uint64_t *)tmp)[1] = ehdr->e_phnum;
        tmp_stack            = push_slice(tmp_stack, tmp, 2 * sizeof(uint64_t));
    }
    ((uint64_t *)tmp)[0] = AT_ENTRY;
    ((uint64_t *)tmp)[1] = entry_point;
    tmp_stack            = push_slice(tmp_stack, tmp, 2 * sizeof(uint64_t));

    ((uint64_t *)tmp)[0] = AT_EXECFN;
    ((uint64_t *)tmp)[1] = execfn_ptr;
    tmp_stack            = push_slice(tmp_stack, tmp, 2 * sizeof(uint64_t));

    if (link_start != 0) {
        ((uint64_t *)tmp)[0] = AT_BASE;
        ((uint64_t *)tmp)[1] = link_start;
        tmp_stack            = push_slice(tmp_stack, tmp, 2 * sizeof(uint64_t));
    }

    ((uint64_t *)tmp)[0] = AT_PAGESZ;
    ((uint64_t *)tmp)[1] = PAGE_SIZE;
    tmp_stack            = push_slice(tmp_stack, tmp, 2 * sizeof(uint64_t));

    memset(tmp, 0, 2 * sizeof(uint64_t));

    tmp_stack = push_slice(tmp_stack, tmp, sizeof(uint64_t));
    // tmp_stack = push_slice(tmp_stack, (uint8_t *)envps, env_i * sizeof(uint64_t));

    tmp_stack = push_slice(tmp_stack, tmp, sizeof(uint64_t));
    tmp_stack = push_slice(tmp_stack, (uint8_t *)argvps, argv_i * sizeof(uint64_t));

    tmp_stack = push_slice(tmp_stack, (uint8_t *)&argv_i, sizeof(uint64_t));

    free(tmp);
    // free(envps);
    free(argvps);
    free(link_data);

    return tmp_stack;
}

void switch_to_user_mode(uint64_t func) {
    disable_intr();
    uint64_t rsp                        = (uint64_t)get_current_task()->user_stack_top;
    get_current_task()->context0.rflags = 0 << 12 | 0b10 | 1 << 9;
    func                                = get_current_task()->main;

    elf_start main_func = (elf_start)func;
    if (is_dynamic(get_current_task()->parent_group->elf_file)) {
        // logkf("Dynamic %s\n", get_current_task()->name);
        uint64_t  linker_start = UINT64_MAX;
        elf_start linker_main;
        uint8_t  *link_data = NULL;
        size_t    link_size = 0;

        linker_main =
            load_interpreter_elf(get_current_task()->parent_group->elf_file,
                                 get_current_directory(), &linker_start, &link_data, &link_size);
        if (linker_main == NULL) {
            // kerror("Cannot load libc module.");
            process_exit();
        }
        linker_main = linker_main + linker_start;

        // logkf("Linker main: %p | Program main: %p\n", linker_main, func);
        rsp = build_user_stack(get_current_task(), rsp, func, linker_start, link_data, link_size);
        main_func = linker_main;
    } else {
        rsp = build_user_stack(get_current_task(), rsp, func, 0, NULL, 0);
    }

    /*
    fd_file_handle *stdout = (fd_file_handle *)malloc(sizeof(fd_file_handle));
    stdout->node           = stdio;
    stdout->offset         = 0;
    fd_file_handle *stdin  = (fd_file_handle *)malloc(sizeof(fd_file_handle));
    stdin->node            = stdio;
    stdin->offset          = 0;
    fd_file_handle *stderr = (fd_file_handle *)malloc(sizeof(fd_file_handle));
    stderr->node           = stdio;
    stderr->offset         = 0;
    stdin->fd  = queue_enqueue(get_current_task()->parent_group->file_open, stdin);  // stdin
    stdout->fd = queue_enqueue(get_current_task()->parent_group->file_open, stdout); // stdout
    stderr->fd = queue_enqueue(get_current_task()->parent_group->file_open, stderr); // stderr
    */
    __asm__ volatile("mov %0, %%es\n"
                     "mov %0, %%ds\n"
                     "pushq %5\n" // SS
                     "pushq %1\n" // RSP
                     "pushq %2\n" // RFLAGS
                     "pushq %3\n" // CS
                     "pushq %4\n" // RIP
                     "iretq\n"
                     :
                     : "r"((uint64_t)GET_SEL(4 * 8, 3)), "r"(rsp),
                       "r"(get_current_task()->context0.rflags), "r"((uint64_t)0x23),
                       "r"(main_func), "r"((uint64_t)0x1b)
                     : "memory");
}