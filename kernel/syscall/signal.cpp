#include <proto.hpp>
#include <cpu/fpu.h>
#include <fs/vfs/anonfs.h>
#include <cpu/longm.h>
#include <mm/uaccess.h>
#include <pctable/gdt.h>
#include <syscall/signal.h>
#include <task/pcb.h>

extern lock_queue *pcb_group_queue;

enum {
    X64_REG_R8 = 0,
    X64_REG_R9,
    X64_REG_R10,
    X64_REG_R11,
    X64_REG_R12,
    X64_REG_R13,
    X64_REG_R14,
    X64_REG_R15,
    X64_REG_RDI,
    X64_REG_RSI,
    X64_REG_RBP,
    X64_REG_RBX,
    X64_REG_RDX,
    X64_REG_RAX,
    X64_REG_RCX,
    X64_REG_RSP,
    X64_REG_RIP,
    X64_REG_EFL,
    X64_REG_CSGSFS,
    X64_REG_ERR,
    X64_REG_TRAPNO,
    X64_REG_OLDMASK,
    X64_REG_CR2,
};

struct signal_frame_layout {
    uint64_t rsp;
    uint64_t ucontext;
    uint64_t siginfo;
    uint64_t fpstate;
};

static_assert(sizeof(siginfo_t) == 128, "siginfo_t must match the Linux x86_64 ABI");
static_assert(__builtin_offsetof(siginfo_t, _sifields._sigfault.si_addr) == 16,
              "siginfo_t.si_addr must match the Linux x86_64 ABI");
static_assert(sizeof(linux_x64_fpstate_t) == 512, "FXSAVE signal image must be 512 bytes");
static_assert(__builtin_offsetof(linux_x64_ucontext_t, uc_mcontext) == 40,
              "ucontext mcontext offset must match glibc");
static_assert(__builtin_offsetof(linux_x64_ucontext_t, uc_sigmask) == 296,
              "ucontext sigmask offset must match glibc");
static_assert(sizeof(linux_x64_ucontext_t) == 968, "ucontext size must match glibc x86_64");

signal_internal_t signal_internal_decisions[MAXSIG + 1];

static bool signal_copy_to_user(page_directory_t *pagedir, void *dst, const void *src, size_t size)
{
    return copy_to_user_pagedir(pagedir, dst, src, size);
}

static bool signal_copy_from_user(page_directory_t *pagedir, void *dst, const void *src, size_t size)
{
    return copy_from_user_pagedir(pagedir, dst, src, size);
}

static uint64_t signal_align_up(uint64_t value, uint64_t alignment)
{
    return (value + alignment - 1) & ~(alignment - 1);
}

static bool signal_user_range(uint64_t address, size_t size)
{
    constexpr uint64_t USER_CANONICAL_END = 1ULL << 47;
    if (address >= USER_CANONICAL_END) return false;
    return size <= USER_CANONICAL_END - address;
}

static bool signal_validate_ucontext(const linux_x64_ucontext_t *ucontext)
{
    if (ucontext == NULL) return false;

    const uint64_t *gregs = ucontext->uc_mcontext.gregs;
    uint64_t csgsfs = gregs[X64_REG_CSGSFS];
    if ((csgsfs & 0xffff) != SELECTOR_USER_CS || ((csgsfs >> 48) & 0xffff) != SELECTOR_USER_DS)
        return false;
    return signal_user_range(gregs[X64_REG_RIP], 1) && signal_user_range(gregs[X64_REG_RSP], 1);
}

static void signal_sanitize_fpstate(fpu_context_t *context)
{
    constexpr uint32_t SAFE_MXCSR_MASK = 0x0000ffbf;
    uint32_t mxcsr = 0;
    memcpy(&mxcsr, context->fxsave_area + 24, sizeof(mxcsr));
    mxcsr &= SAFE_MXCSR_MASK;
    memcpy(context->fxsave_area + 24, &mxcsr, sizeof(mxcsr));
    memcpy(context->fxsave_area + 28, &SAFE_MXCSR_MASK, sizeof(SAFE_MXCSR_MASK));
}

static bool signal_build_frame_layout(uint64_t user_rsp, signal_frame_layout *layout)
{
    if (layout == NULL || user_rsp <= 128) return false;

    constexpr uint64_t RED_ZONE_SIZE = 128;
    constexpr uint64_t FP_ALIGNMENT  = 64;
    uint64_t top = user_rsp - RED_ZONE_SIZE;
    uint64_t reserve = sizeof(uint64_t) + sizeof(linux_x64_ucontext_t) + sizeof(siginfo_t) +
                       FP_ALIGNMENT - 1 + sizeof(linux_x64_fpstate_t);
    if (top <= reserve) return false;

    uint64_t rsp = (top - reserve) & ~(FP_ALIGNMENT - 1);
    rsp += sizeof(uint64_t);
    if (rsp > top - reserve) rsp -= FP_ALIGNMENT;

    layout->rsp      = rsp;
    layout->ucontext = rsp + sizeof(uint64_t);
    layout->siginfo  = layout->ucontext + sizeof(linux_x64_ucontext_t);
    layout->fpstate  = signal_align_up(layout->siginfo + sizeof(siginfo_t), FP_ALIGNMENT);
    return layout->fpstate + sizeof(linux_x64_fpstate_t) <= top;
}

static void signal_fill_ucontext(linux_x64_ucontext_t *ucontext, const struct X64_REGS *regs, tcb_t task,
                                 uint64_t fpstate_address, int sig, const siginfo_t *info)
{
    memset(ucontext, 0, sizeof(*ucontext));
    ucontext->uc_flags          = 0x2 | 0x4;
    ucontext->uc_stack.ss_sp    = task->sas_ss_sp;
    ucontext->uc_stack.ss_size  = task->sas_ss_size;
    ucontext->uc_stack.ss_flags = task->sas_ss_flags;
    ucontext->uc_sigmask[0]     = task->blocked;
    ucontext->uc_mcontext.fpregs = (linux_x64_fpstate_t *)fpstate_address;

    uint64_t *gregs = ucontext->uc_mcontext.gregs;
    gregs[X64_REG_R8]      = regs->r8;
    gregs[X64_REG_R9]      = regs->r9;
    gregs[X64_REG_R10]     = regs->r10;
    gregs[X64_REG_R11]     = regs->r11;
    gregs[X64_REG_R12]     = regs->r12;
    gregs[X64_REG_R13]     = regs->r13;
    gregs[X64_REG_R14]     = regs->r14;
    gregs[X64_REG_R15]     = regs->r15;
    gregs[X64_REG_RDI]     = regs->rdi;
    gregs[X64_REG_RSI]     = regs->rsi;
    gregs[X64_REG_RBP]     = regs->rbp;
    gregs[X64_REG_RBX]     = regs->rbx;
    gregs[X64_REG_RDX]     = regs->rdx;
    gregs[X64_REG_RAX]     = regs->rax;
    gregs[X64_REG_RCX]     = regs->rcx;
    gregs[X64_REG_RSP]     = regs->rsp;
    gregs[X64_REG_RIP]     = regs->rip;
    gregs[X64_REG_EFL]     = regs->rflags;
    gregs[X64_REG_CSGSFS]  = (regs->cs & 0xffff) | ((regs->ss & 0xffff) << 48);
    gregs[X64_REG_ERR]     = regs->errcode;
    gregs[X64_REG_TRAPNO]  = sig == SIGSEGV ? 14 : 0;
    gregs[X64_REG_OLDMASK] = 0;
    gregs[X64_REG_CR2]     = sig == SIGSEGV ? info->_sifields._sigfault.si_addr : 0;
}

static void signal_restore_regs(struct X64_REGS *regs, const linux_x64_ucontext_t *ucontext)
{
    const uint64_t *gregs = ucontext->uc_mcontext.gregs;
    regs->r8              = gregs[X64_REG_R8];
    regs->r9              = gregs[X64_REG_R9];
    regs->r10             = gregs[X64_REG_R10];
    regs->r11             = gregs[X64_REG_R11];
    regs->r12             = gregs[X64_REG_R12];
    regs->r13             = gregs[X64_REG_R13];
    regs->r14             = gregs[X64_REG_R14];
    regs->r15             = gregs[X64_REG_R15];
    regs->rdi             = gregs[X64_REG_RDI];
    regs->rsi             = gregs[X64_REG_RSI];
    regs->rbp             = gregs[X64_REG_RBP];
    regs->rbx             = gregs[X64_REG_RBX];
    regs->rdx             = gregs[X64_REG_RDX];
    regs->rax             = gregs[X64_REG_RAX];
    regs->rcx             = gregs[X64_REG_RCX];
    regs->rsp             = gregs[X64_REG_RSP];
    regs->rip             = gregs[X64_REG_RIP];
    constexpr uint64_t USER_RFLAGS_MASK = (1ULL << 0) | (1ULL << 2) | (1ULL << 4) | (1ULL << 6) |
                                          (1ULL << 7) | (1ULL << 8) | (1ULL << 9) | (1ULL << 10) |
                                          (1ULL << 11) | (1ULL << 16) | (1ULL << 18) | (1ULL << 21);
    regs->rflags = (gregs[X64_REG_EFL] & USER_RFLAGS_MASK) | (1ULL << 1) | (1ULL << 9);
    regs->cs     = SELECTOR_USER_CS;
    regs->ss     = SELECTOR_USER_DS;
    regs->errcode = gregs[X64_REG_ERR];
}

static bool signal_setup_user_frame(tcb_t task, struct X64_REGS *regs, int sig, const sigaction_t *action,
                                    const siginfo_t *info)
{
    if (task == NULL || task->parent_group == NULL || regs == NULL || action == NULL || info == NULL ||
        action->sa_restorer == NULL)
        return false;

    bool use_altstack = (action->sa_flags & SA_ONSTACK) && !(task->sas_ss_flags & SS_DISABLE) &&
                        !(task->sas_ss_flags & SS_ONSTACK) && task->sas_ss_sp != NULL && task->sas_ss_size != 0;
    uint64_t stack_top = use_altstack ? (uint64_t)task->sas_ss_sp + task->sas_ss_size : regs->rsp;
    if (use_altstack && stack_top < (uint64_t)task->sas_ss_sp) return false;

    signal_frame_layout layout;
    if (!signal_build_frame_layout(stack_top, &layout)) return false;

    save_fpu_context(&task->fpu_context);
    linux_x64_ucontext_t ucontext;
    signal_fill_ucontext(&ucontext, regs, task, layout.fpstate, sig, info);
    memcpy(ucontext.fpregs_mem.bytes, task->fpu_context.fxsave_area, sizeof(ucontext.fpregs_mem.bytes));

    page_directory_t *pagedir = task->parent_group->pagedir;
    uint64_t restorer = (uint64_t)action->sa_restorer;
    if (!signal_copy_to_user(pagedir, (void *)layout.fpstate, task->fpu_context.fxsave_area,
                             sizeof(task->fpu_context.fxsave_area)) ||
        !signal_copy_to_user(pagedir, (void *)layout.siginfo, info, sizeof(*info)) ||
        !signal_copy_to_user(pagedir, (void *)layout.ucontext, &ucontext, sizeof(ucontext)) ||
        !signal_copy_to_user(pagedir, (void *)layout.rsp, &restorer, sizeof(restorer)))
        return false;

    if (use_altstack) task->sas_ss_flags |= SS_ONSTACK;
    regs->rip    = (uint64_t)action->sa_handler;
    regs->rsp    = layout.rsp;
    regs->rdi    = sig;
    regs->rsi    = (action->sa_flags & SA_SIGINFO) ? layout.siginfo : 0;
    regs->rdx    = (action->sa_flags & SA_SIGINFO) ? layout.ucontext : 0;
    regs->rflags |= (1ULL << 9);
    return true;
}

static bool signal_deliver_user(tcb_t task, struct X64_REGS *regs, int sig, const siginfo_t *info)
{
    sigaction_t *action = &task->actions[sig];
    if (action->sa_handler == SIG_DFL || action->sa_handler == SIG_IGN) return false;
    if (!signal_setup_user_frame(task, regs, sig, action, info)) return false;

    task->blocked |= action->sa_mask;
    if (!(action->sa_flags & SA_NODEFER)) task->blocked |= SIGMASK(sig);
    task->blocked &= ~(SIGMASK(SIGKILL) | SIGMASK(SIGSTOP));
    if (action->sa_flags & SA_RESETHAND) action->sa_handler = SIG_DFL;
    return true;
}

bool signals_pending_quick(tcb_t task) {
    if (task == NULL) return false;
    sigset_t pending_list   = task->signal;
    sigset_t unblocked_list = pending_list & (~task->blocked);
    for (int i = MINSIG; i <= MAXSIG; i++) {
        if (!(unblocked_list & SIGMASK(i))) continue;
        sigaction_t *action       = &task->actions[i];
        sighandler_t user_handler = action->sa_handler;
        if (user_handler == SIG_IGN) continue;
        if (user_handler == SIG_DFL && signal_internal_decisions[i] == SIGNAL_INTERNAL_IGN)
            continue;

        return true;
    }
    return false;
}

int signal_setmask(int how, const sigset_t *nset, sigset_t *oset)
{
    tcb_t task = get_current_task();
    if (task == NULL) return -ESRCH;

    if (oset) *oset = task->blocked;
    if (nset) {
        uint64_t safe = *nset;
        safe         &= ~(SIGMASK(SIGKILL) | SIGMASK(SIGSTOP));
        switch (how) {
        case SIG_BLOCK: task->blocked |= safe; break;
        case SIG_UNBLOCK: task->blocked &= ~(safe); break;
        case SIG_SETMASK: task->blocked = safe; break;
        default: return -EINVAL;
        }
    }
    return EOK;
}

int syscall_ssetmask(int how, sigset_t *nset, sigset_t *oset) {
    tcb_t task = get_current_task();
    if (task == NULL) return -ESRCH;

    page_directory_t *pagedir = task->parent_group ? task->parent_group->pagedir : NULL;

    sigset_t oldset = 0;
    sigset_t newset = 0;
    if (nset) {
        if (!signal_copy_from_user(pagedir, &newset, nset, sizeof(newset))) return -EFAULT;
    }

    int ret = signal_setmask(how, nset ? &newset : NULL, oset ? &oldset : NULL);
    if (ret < 0) return ret;
    if (oset && !signal_copy_to_user(pagedir, oset, &oldset, sizeof(oldset))) return -EFAULT;
    return EOK;
}

int syscall_sig_action(int sig, sigaction_t *action, sigaction_t *oldaction) {
    if (sig < MINSIG || sig > MAXSIG || sig == SIGKILL || sig == SIGSTOP) { return -EINVAL; }

    tcb_t task = get_current_task();
    if (task == NULL || task->parent_group == NULL) return -ESRCH;

    page_directory_t *pagedir = task->parent_group->pagedir;
    sigaction_t *ptr = &task->actions[sig];
    if (oldaction && !signal_copy_to_user(pagedir, oldaction, ptr, sizeof(*ptr))) return -EFAULT;

    if (action && !signal_copy_from_user(pagedir, ptr, action, sizeof(*ptr))) return -EFAULT;

    return 0;
}

int syscall_sigaltstack(stack_t *ss, stack_t *old_ss)
{
    tcb_t task = get_current_task();
    if (task == NULL || task->parent_group == NULL) return -ESRCH;

    page_directory_t *pagedir = task->parent_group->pagedir;
    if (old_ss != NULL)
    {
        stack_t current;
        current.ss_sp    = task->sas_ss_sp;
        current.ss_flags = task->sas_ss_flags;
        current.ss_size  = task->sas_ss_size;
        if (!signal_copy_to_user(pagedir, old_ss, &current, sizeof(current))) return -EFAULT;
    }

    if (ss != NULL)
    {
        stack_t requested;
        if (!signal_copy_from_user(pagedir, &requested, ss, sizeof(requested))) return -EFAULT;
        if ((requested.ss_flags & ~(SS_DISABLE)) != 0) return -EINVAL;

        if (requested.ss_flags & SS_DISABLE)
        {
            task->sas_ss_sp    = NULL;
            task->sas_ss_size  = 0;
            task->sas_ss_flags = SS_DISABLE;
        }
        else
        {
            if (requested.ss_size < MINSIGSTKSZ) return -ENOMEM;
            task->sas_ss_sp    = requested.ss_sp;
            task->sas_ss_size  = requested.ss_size;
            task->sas_ss_flags = 0;
        }
    }

    return 0;
}

int signal_send_process_info(pcb_t process, int sig, const siginfo_t *info)
{
    if (process == NULL) return -EINVAL;
    if (sig == 0) return 0;
    if (sig < MINSIG || sig > MAXSIG) return -EINVAL;
    if (process->thread_queue == NULL) return -ESRCH;

    anonfs_notify_signal(process, sig, info);
    if (sig == SIGCHLD) return 0;

    bool queued = false;
    spin_lock(&process->thread_queue->lock);
    queue_foreach(process->thread_queue, node)
    {
        tcb_t thread = (tcb_t)node->data;
        if (thread == NULL || thread->status == DEATH || thread->status == OUT) continue;
        thread->signal |= SIGMASK(sig);
        queued = true;
    }
    spin_unlock(&process->thread_queue->lock);
    if (!queued) return -ESRCH;
    return 0;
}

int signal_send_process(pcb_t process, int sig)
{
    return signal_send_process_info(process, sig, NULL);
}

int signal_send_process_group(size_t pgid, int sig)
{
    if (pcb_group_queue == NULL || pgid == 0) return -ESRCH;

    int delivered = 0;
    spin_lock(&pcb_group_queue->lock);
    queue_foreach(pcb_group_queue, node)
    {
        pcb_t process = (pcb_t)node->data;
        if (process == NULL || process->pgid != pgid || process->status == DEATH ||
            process->status == OUT || process->status == ZOMBIE)
            continue;
        if (signal_send_process(process, sig) == 0) delivered++;
    }
    spin_unlock(&pcb_group_queue->lock);
    return delivered > 0 ? 0 : -ESRCH;
}

static int find_deliverable_signal(tcb_t task)
{
    if (task == NULL) return 0;
    sigset_t deliverable = task->signal & ~task->blocked;
    for (int sig = MINSIG; sig <= MAXSIG; sig++) {
        if (deliverable & SIGMASK(sig)) return sig;
    }
    return 0;
}

bool signal_deliver_pending(struct X64_REGS *regs)
{
    tcb_t task = get_current_task();
    if (task == NULL || task->parent_group == NULL || regs == NULL) return false;
    if ((regs->cs & 0x3) != 0x3) return false;

    int sig = find_deliverable_signal(task);
    if (sig == 0) return false;

    sigaction_t *action = &task->actions[sig];
    sighandler_t handler = action->sa_handler;
    task->signal &= ~SIGMASK(sig);

    if (handler == SIG_IGN) return false;
    if (handler == SIG_DFL) {
        signal_internal_t decision = signal_internal_decisions[sig];
        if (decision == SIGNAL_INTERNAL_IGN || decision == SIGNAL_INTERNAL_CONT) return false;
        if (decision == SIGNAL_INTERNAL_STOP) {
            task->status = FUTEX;
            return false;
        }
        kill_proc(task->parent_group, 128 + sig, true);
        open_interrupt;
        while (true) __asm__ volatile("hlt");
    }

    siginfo_t info;
    memset(&info, 0, sizeof(info));
    info.si_signo = sig;
    if (!signal_deliver_user(task, regs, sig, &info)) {
        task->signal |= SIGMASK(sig);
        return false;
    }
    return true;
}

bool signal_deliver_sync(struct X64_REGS *regs, int sig, const siginfo_t *info)
{
    tcb_t task = get_current_task();
    if (task == NULL || task->parent_group == NULL || regs == NULL || info == NULL) return false;
    if ((regs->cs & 3) != 3 || sig < MINSIG || sig > MAXSIG) return false;
    if (task->blocked & SIGMASK(sig)) return false;

    if (sig == SIGSEGV &&
        (strstr(task->name, "java") != NULL || strstr(task->parent_group->name, "java") != NULL))
    {
        uint64_t entry[2] = {};
        bool entry_ok = signal_copy_from_user(task->parent_group->pagedir, entry, (void *)regs->r12, sizeof(entry));
        write_serial_fmt("[DEBUG-java-cds] sigsegv tid=%llu rip=%llx addr=%llx r12=%llx entry_ok=%d "
                         "entry=%llx,%llx r13=%llx r15=%llx r8=%llx rsi=%llx rdi=%llx\n",
                         (unsigned long long)task->tid,
                         (unsigned long long)regs->rip,
                         (unsigned long long)info->_sifields._sigfault.si_addr,
                         (unsigned long long)regs->r12,
                         entry_ok,
                         (unsigned long long)entry[0],
                         (unsigned long long)entry[1],
                         (unsigned long long)regs->r13,
                         (unsigned long long)regs->r15,
                         (unsigned long long)regs->r8,
                         (unsigned long long)regs->rsi,
                         (unsigned long long)regs->rdi);
    }
    return signal_deliver_user(task, regs, sig, info);
}

uint64_t signal_return(struct X64_REGS *regs)
{
    tcb_t task = get_current_task();
    if (task == NULL || task->parent_group == NULL || regs == NULL) return (uint64_t)-EFAULT;
    if (!signal_user_range(regs->rsp, sizeof(linux_x64_ucontext_t))) return (uint64_t)-EFAULT;

    linux_x64_ucontext_t ucontext;
    if (!signal_copy_from_user(task->parent_group->pagedir, &ucontext, (void *)regs->rsp, sizeof(ucontext))) {
        return (uint64_t)-EFAULT;
    }
    if (!signal_validate_ucontext(&ucontext)) return (uint64_t)-EFAULT;

    if (strstr(task->name, "java") != NULL || strstr(task->parent_group->name, "java") != NULL)
        write_serial_fmt("[DEBUG-java-cds] sigreturn tid=%llu saved_rip=%llx\n",
                         (unsigned long long)task->tid,
                         (unsigned long long)ucontext.uc_mcontext.gregs[X64_REG_RIP]);

    if (ucontext.uc_mcontext.fpregs != NULL)
    {
        uint64_t fpstate = (uint64_t)ucontext.uc_mcontext.fpregs;
        if (!signal_user_range(fpstate, sizeof(task->fpu_context.fxsave_area))) return (uint64_t)-EFAULT;

        fpu_context_t restored_fpu;
        if (!signal_copy_from_user(task->parent_group->pagedir, restored_fpu.fxsave_area,
                                   ucontext.uc_mcontext.fpregs, sizeof(restored_fpu.fxsave_area)))
            return (uint64_t)-EFAULT;
        signal_sanitize_fpstate(&restored_fpu);
        memcpy(task->fpu_context.fxsave_area, restored_fpu.fxsave_area, sizeof(restored_fpu.fxsave_area));
        restore_fpu_context(&task->fpu_context);
    }

    task->blocked = ucontext.uc_sigmask[0] & ~(SIGMASK(SIGKILL) | SIGMASK(SIGSTOP));
    task->sas_ss_flags &= ~SS_ONSTACK;
    signal_restore_regs(regs, &ucontext);
    return regs->rax;
}

void signal_init() {
    for (int sig = MINSIG; sig <= MAXSIG; sig++)
        signal_internal_decisions[sig] = SIGNAL_INTERNAL_TERM;

    signal_internal_decisions[SIGABRT] = SIGNAL_INTERNAL_CORE;
    signal_internal_decisions[SIGALRM] = SIGNAL_INTERNAL_TERM;
    signal_internal_decisions[SIGBUS]  = SIGNAL_INTERNAL_CORE;
    signal_internal_decisions[SIGCHLD] = SIGNAL_INTERNAL_IGN;
    // signal_internal_decisions[SIGCLD] = SIGNAL_INTERNAL_IGN;
    signal_internal_decisions[SIGCONT] = SIGNAL_INTERNAL_CONT;
    // signal_internal_decisions[SIGEMT] = SIGNAL_INTERNAL_TERM;
    signal_internal_decisions[SIGFPE]  = SIGNAL_INTERNAL_CORE;
    signal_internal_decisions[SIGHUP]  = SIGNAL_INTERNAL_TERM;
    signal_internal_decisions[SIGILL]  = SIGNAL_INTERNAL_CORE;
    signal_internal_decisions[SIGINT]  = SIGNAL_INTERNAL_TERM;
    signal_internal_decisions[SIGIO]   = SIGNAL_INTERNAL_TERM;
    signal_internal_decisions[SIGIOT]  = SIGNAL_INTERNAL_CORE;
    signal_internal_decisions[SIGKILL] = SIGNAL_INTERNAL_TERM;
    // signal_internal_decisions[SIGLOST] = SIGNAL_INTERNAL_TERM;
    signal_internal_decisions[SIGPIPE]   = SIGNAL_INTERNAL_TERM;
    signal_internal_decisions[SIGPOLL]   = SIGNAL_INTERNAL_TERM;
    signal_internal_decisions[SIGPROF]   = SIGNAL_INTERNAL_TERM;
    signal_internal_decisions[SIGPWR]    = SIGNAL_INTERNAL_TERM;
    signal_internal_decisions[SIGQUIT]   = SIGNAL_INTERNAL_CORE;
    signal_internal_decisions[SIGSEGV]   = SIGNAL_INTERNAL_CORE;
    signal_internal_decisions[SIGSTKFLT] = SIGNAL_INTERNAL_TERM;
    signal_internal_decisions[SIGSTOP]   = SIGNAL_INTERNAL_STOP;
    signal_internal_decisions[SIGTSTP]   = SIGNAL_INTERNAL_STOP;
    signal_internal_decisions[SIGSYS]    = SIGNAL_INTERNAL_CORE;
    signal_internal_decisions[SIGTERM]   = SIGNAL_INTERNAL_TERM;
    signal_internal_decisions[SIGTRAP]   = SIGNAL_INTERNAL_CORE;
    signal_internal_decisions[SIGTTIN]   = SIGNAL_INTERNAL_STOP;
    signal_internal_decisions[SIGTTOU]   = SIGNAL_INTERNAL_STOP;
    signal_internal_decisions[SIGUNUSED] = SIGNAL_INTERNAL_CORE;
    signal_internal_decisions[SIGURG]    = SIGNAL_INTERNAL_IGN;
    signal_internal_decisions[SIGUSR1]   = SIGNAL_INTERNAL_TERM;
    signal_internal_decisions[SIGUSR2]   = SIGNAL_INTERNAL_TERM;
    signal_internal_decisions[SIGVTALRM] = SIGNAL_INTERNAL_TERM;
    signal_internal_decisions[SIGXCPU]   = SIGNAL_INTERNAL_CORE;
    signal_internal_decisions[SIGXFSZ]   = SIGNAL_INTERNAL_CORE;
    signal_internal_decisions[SIGWINCH]  = SIGNAL_INTERNAL_IGN;
}
