#include "apic/apic.h"
#include "cpu/fpu.h"
#include "cpu/fsgsbase.h"
#include "cpu/lock.h"
#include "dlinker.h"
#include "krlibc.h"
#include "lock_queue.h"
#include "proto.hpp"
#include "fs/vfs/anonfs.h"
#include "smp/smp.h"
#include "task/pcb.h"
#include <syscall/syscall.h>

static volatile bool scheduler_started = false;
extern lock_queue   *pcb_group_queue;
extern XSK_SMP_INFO *xsi;
extern bool          no_interrupt;
const uint64_t       TIME_SLICE = 4;
const uint64_t       MIN_SLICE  = 1;
static constexpr uint64_t EEVDF_TICK_NS        = 1000000ULL;
static constexpr uint64_t EEVDF_BASE_SLICE_NS  = TIME_SLICE * EEVDF_TICK_NS;
static constexpr uint64_t EEVDF_MIN_SLICE_NS   = MIN_SLICE * EEVDF_TICK_NS;
static constexpr uint64_t EEVDF_WAKEUP_CREDIT  = EEVDF_BASE_SLICE_NS;
static constexpr uint64_t EEVDF_SLEEPER_CREDIT = EEVDF_BASE_SLICE_NS * 2;
static constexpr uint64_t EEVDF_DEFAULT_WEIGHT = 1024ULL;
static size_t             next_cpu_hint         = 0;
static constexpr uint32_t EEVDF_NICE_WEIGHTS[] = {
    88761, 71755, 56483, 46273, 36291, 29154, 23254, 18705, 14949, 11916,
    9548,  7620,  6100,  4904,  3906,  3121,  2501,  1991,  1586,  1277,
    1024,  820,   655,   526,   423,   335,   272,   215,   172,   137,
    110,   87,    70,    56,    45,    36,    29,    23,    18,    15,
};

void enable_scheduler()
{
    if (xsi != NULL)
    {
        PROCESSOR_INFO *cpu = get_current_cpu();
        if (cpu != NULL) cpu->scheduler_disabled = false;
    }
    scheduler_started = true;
}

void disable_scheduler()
{
    if (!scheduler_started) return;

    PROCESSOR_INFO *cpu = xsi != NULL ? get_current_cpu() : NULL;
    if (cpu != NULL)
    {
        cpu->scheduler_disabled = true;
        return;
    }
    scheduler_started = false;
}

bool scheduler_is_enabled()
{
    if (!scheduler_started) return false;

    PROCESSOR_INFO *cpu = xsi != NULL ? get_current_cpu() : NULL;
    return cpu == NULL || !cpu->scheduler_disabled;
}

tcb_t get_current_task()
{
    return get_current_cpu()->current_task;
}
EXPORT_SYMBOL(get_current_task);

__attribute__((naked)) void save_registers()
{
    __asm__ volatile(".intel_syntax noprefix\n\t"
                     "cli\n\t"
                     "push 0\n\t" // 对齐
                     "push 0\n\t" // 对齐
                     "push r15\n\t"
                     "push r14\n\t"
                     "push r13\n\t"
                     "push r12\n\t"
                     "push r11\n\t"
                     "push r10\n\t"
                     "push r9\n\t"
                     "push r8\n\t"
                     "push rdi\n\t"
                     "push rsi\n\t"
                     "push rbp\n\t"
                     "push rdx\n\t"
                     "push rcx\n\t"
                     "push rbx\n\t"
                     "push rax\n\t"
                     "mov rax, es\n\t"
                     "push rax\n\t"
                     "mov rax, ds\n\t"
                     "push rax\n\t"
                     "mov rdi, rsp\n\t"
                     "call timer_handle\n\t"
                     "mov rsp, rax\n\t"
                     "pop rax\n\t"
                     "mov ds, rax\n\t"
                     "pop rax\n\t"
                     "mov es, rax\n\t"
                     "pop rax\n\t"
                     "pop rbx\n\t"
                     "pop rcx\n\t"
                     "pop rdx\n\t"
                     "pop rbp\n\t"
                     "pop rsi\n\t"
                     "pop rdi\n\t"
                     "pop r8\n\t"
                     "pop r9\n\t"
                     "pop r10\n\t"
                     "pop r11\n\t"
                     "pop r12\n\t"
                     "pop r13\n\t"
                     "pop r14\n\t"
                     "pop r15\n\t"
                     "add rsp, 16\n\t" // 越过对齐
                     // Let iretq restore IF from the saved RFLAGS. Forcing sti here
                     // can re-enter interrupts before the full return frame is restored.
                     "iretq\n\t");
}

void change_proccess(registers_t *reg, tcb_t current_task0, tcb_t target)
{
    current_task0->fs_base = read_fsbase();

    switch_page_directory(target->parent_group->pagedir);
    set_kernel_stack(target->kernel_stack);
    write_kgsbase((uint64_t)get_current_cpu());

    if ((target->context0.cs & 0x3) == 0x3) {
        // Returning to user mode: keep user GSBASE clear and leave CPU-local
        // data in KGSBASE for the next syscall/swapgs entry.
        write_gsbase(0);
        __asm__ __volatile__("movq %0, %%fs\n\t" ::"r"(target->fs));
    } else {
        // Returning to kernel mode (for example, resuming inside a syscall):
        // kernel code expects %gs to point at the current CPU area.
        uint64_t fs_selector = target->fs;
        if (target->task_level != TASK_APPLICATION_LEVEL && fs_selector == 0)
        {
            fs_selector = 0x10;
        }
        write_gsbase((uint64_t)get_current_cpu());
        __asm__ __volatile__("movq %0, %%fs\n\t" ::"r"(fs_selector));
    }
    write_fsbase(target->fs_base);

    save_fpu_context(&current_task0->fpu_context);
    restore_fpu_context(&target->fpu_context);

    current_task0->context0.r15    = reg->r15;
    current_task0->context0.r14    = reg->r14;
    current_task0->context0.r13    = reg->r13;
    current_task0->context0.r12    = reg->r12;
    current_task0->context0.r11    = reg->r11;
    current_task0->context0.r10    = reg->r10;
    current_task0->context0.r9     = reg->r9;
    current_task0->context0.r8     = reg->r8;
    current_task0->context0.rax    = reg->rax;
    current_task0->context0.rbx    = reg->rbx;
    current_task0->context0.rcx    = reg->rcx;
    current_task0->context0.rdx    = reg->rdx;
    current_task0->context0.rdi    = reg->rdi;
    current_task0->context0.rsi    = reg->rsi;
    current_task0->context0.rbp    = reg->rbp;
    current_task0->context0.rflags = reg->rflags;
    current_task0->context0.rip    = reg->rip;
    current_task0->context0.rsp    = reg->rsp;
    current_task0->context0.ss     = reg->ss;
    current_task0->context0.es     = reg->es;
    current_task0->context0.cs     = reg->cs;
    current_task0->context0.ds     = reg->ds;

    reg->r15    = target->context0.r15;
    reg->r14    = target->context0.r14;
    reg->r13    = target->context0.r13;
    reg->r12    = target->context0.r12;
    reg->r11    = target->context0.r11;
    reg->r10    = target->context0.r10;
    reg->r9     = target->context0.r9;
    reg->r8     = target->context0.r8;
    reg->rax    = target->context0.rax;
    reg->rbx    = target->context0.rbx;
    reg->rcx    = target->context0.rcx;
    reg->rdx    = target->context0.rdx;
    reg->rdi    = target->context0.rdi;
    reg->rsi    = target->context0.rsi;
    reg->rbp    = target->context0.rbp;
    reg->rflags = target->context0.rflags;
    reg->rip    = target->context0.rip;
    reg->rsp    = target->context0.rsp;
    reg->ss     = target->context0.ss;
    reg->es     = target->context0.es;
    reg->ds     = target->context0.ds;
    reg->cs     = target->context0.cs;
}

spin_t scheduler_lock = SPIN_INIT;

static inline bool is_task_schedulable(tcb_t task, tcb_t current)
{
    if (task == NULL) return false;
    if (task == current) return false;
    if (task->status != RUNNING && task->status != START && task->status != CREATE) return false;
    if (task->task_level == TASK_IDLE_LEVEL) return false;
    if (task->parent_group == NULL) return false;
    if (task->parent_group->status == DEATH || task->parent_group->status == FUTEX ||
        task->parent_group->status == OUT || task->parent_group->status == WAIT) {
        return false;
    }
    return true;
}

static inline bool is_current_task_runnable(tcb_t task)
{
    if (task == NULL) return false;
    if (task->status != RUNNING && task->status != START && task->status != CREATE) return false;
    if (task->parent_group == NULL) return false;
    if (task->parent_group->status == DEATH || task->parent_group->status == FUTEX ||
        task->parent_group->status == OUT || task->parent_group->status == WAIT) {
        return false;
    }
    return true;
}

static inline uint64_t task_sched_slice(tcb_t task)
{
    if (task == NULL || task->eevdf_slice < EEVDF_MIN_SLICE_NS) return EEVDF_BASE_SLICE_NS;
    return task->eevdf_slice;
}

static inline uint32_t task_sched_weight(tcb_t task)
{
    int nice = task != NULL && task->parent_group != NULL ? task->parent_group->nice : 0;
    if (nice < -20) nice = -20;
    if (nice > 19) nice = 19;
    return EEVDF_NICE_WEIGHTS[nice + 20];
}

static inline uint64_t task_vruntime_delta(tcb_t task, uint64_t runtime_ns)
{
    uint64_t weight = task_sched_weight(task);
    return (runtime_ns / weight) * EEVDF_DEFAULT_WEIGHT +
           ((runtime_ns % weight) * EEVDF_DEFAULT_WEIGHT) / weight;
}

static inline uint64_t task_virtual_slice(tcb_t task)
{
    uint64_t slice  = task_sched_slice(task);
    uint64_t weight = task_sched_weight(task);
    return (slice / weight) * EEVDF_DEFAULT_WEIGHT +
           ((slice % weight) * EEVDF_DEFAULT_WEIGHT + weight - 1) / weight;
}

static inline uint64_t task_virtual_deadline(tcb_t task)
{
    uint64_t slice = task_virtual_slice(task);
    return task->eevdf_vruntime > (uint64_t)-1 - slice ? (uint64_t)-1 : task->eevdf_vruntime + slice;
}

static inline void renew_eevdf_request(tcb_t task)
{
    if (task == NULL) return;
    task->eevdf_deadline = task_virtual_deadline(task);
}

static inline void apply_eevdf_wakeup_credit(tcb_t task, uint64_t base_vruntime)
{
    if (task == NULL || task->task_level == TASK_IDLE_LEVEL) return;

    uint64_t credit = task_vruntime_delta(task, EEVDF_WAKEUP_CREDIT);
    uint64_t max_credit = task_vruntime_delta(task, EEVDF_SLEEPER_CREDIT);
    if (credit > max_credit) credit = max_credit;

    uint64_t placed_vruntime = base_vruntime > credit ? base_vruntime - credit : 0;
    if (task->eevdf_vruntime < placed_vruntime) {
        uint64_t placement_delta = placed_vruntime - task->eevdf_vruntime;
        task->eevdf_vruntime = placed_vruntime;
        if (task->eevdf_deadline > (uint64_t)-1 - placement_delta) {
            task->eevdf_deadline = (uint64_t)-1;
        } else {
            task->eevdf_deadline += placement_delta;
        }
    }
    if (task->eevdf_deadline <= task->eevdf_vruntime) renew_eevdf_request(task);
}

static inline bool wake_sleeping_task(tcb_t task, uint64_t now, uint64_t base_vruntime)
{
    if (task == NULL) return false;
    if ((task->status == WAIT || task->status == FUTEX) && task->wakeup_time != 0 && now >= task->wakeup_time) {
        task->wakeup_time = 0;
        task->status = START;
        apply_eevdf_wakeup_credit(task, base_vruntime);
        return true;
    }
    return false;
}

static inline bool deadline_before(tcb_t left, tcb_t right)
{
    if (right == NULL) return true;
    if (left == NULL) return false;
    if (left->eevdf_deadline != right->eevdf_deadline) return left->eevdf_deadline < right->eevdf_deadline;
    return left->eevdf_vruntime < right->eevdf_vruntime;
}

static bool charge_current_eevdf_runtime(tcb_t current, uint64_t now)
{
    if (current == NULL || current->task_level == TASK_IDLE_LEVEL) return false;
    if (current->status != RUNNING) return false;

    uint64_t last_start = current->eevdf_last_start;
    current->eevdf_last_start = now;
    if (last_start == 0 || now <= last_start) return false;
    uint64_t runtime_ns = now - last_start;

    __atomic_fetch_add(&current->cpu_runtime_ns, runtime_ns, __ATOMIC_RELAXED);
    PROCESSOR_INFO *cpu = get_current_cpu();
    if (cpu != NULL) __atomic_fetch_add(&cpu->cpu_runtime_ns, runtime_ns, __ATOMIC_RELAXED);

    uint64_t vruntime_delta = task_vruntime_delta(current, runtime_ns);
    if (current->eevdf_vruntime > (uint64_t)-1 - vruntime_delta) {
        current->eevdf_vruntime = (uint64_t)-1;
    } else {
        current->eevdf_vruntime += vruntime_delta;
    }

    if (current->eevdf_deadline != 0 && current->eevdf_vruntime < current->eevdf_deadline) return false;
    renew_eevdf_request(current);
    return true;
}

static inline bool is_eevdf_runnable(tcb_t task, tcb_t current)
{
    if (task == NULL || task->task_level == TASK_IDLE_LEVEL) return false;
    return task == current ? is_current_task_runnable(task) : is_task_schedulable(task, current);
}

static inline uint64_t weighted_average_step(uint64_t average, uint64_t value, uint64_t weight,
                                             uint64_t total_weight)
{
    // Keep the eligibility average weighted without accumulating vruntime * weight in 64 bits.
    uint64_t delta = value >= average ? value - average : average - value;
    uint64_t adjustment = (delta / total_weight) * weight + ((delta % total_weight) * weight) / total_weight;
    return value >= average ? average + adjustment : average - adjustment;
}

static uint64_t queue_average_vruntime(lock_queue *queue, tcb_t current, uint64_t now, tcb_t *fallback, tcb_t *idle)
{
    uint64_t average = 0;
    uint64_t total_weight = 0;
    if (fallback != NULL) *fallback = NULL;
    if (idle != NULL) *idle = NULL;

    lock_node *node = queue->head;
    while (node != NULL) {
        tcb_t candidate = (tcb_t)node->data;
        uint64_t wake_base = current != NULL ? current->eevdf_vruntime : candidate->eevdf_vruntime;
        wake_sleeping_task(candidate, now, wake_base);
        if (candidate != current && candidate != NULL && candidate->task_level == TASK_IDLE_LEVEL && idle != NULL) {
            *idle = candidate;
        }
        if (is_eevdf_runnable(candidate, current)) {
            uint64_t weight = task_sched_weight(candidate);
            uint64_t new_total_weight = total_weight + weight;
            if (total_weight == 0) {
                average = candidate->eevdf_vruntime;
            } else {
                average = weighted_average_step(average, candidate->eevdf_vruntime, weight, new_total_weight);
            }
            total_weight = new_total_weight;
            if (fallback != NULL && deadline_before(candidate, *fallback)) *fallback = candidate;
        }
        node = node->next;
    }

    return total_weight == 0 ? 0 : average;
}

static void init_task_eevdf_entity(tcb_t task, uint64_t base_vruntime, uint64_t now)
{
    if (task == NULL) return;
    uint64_t slice = task_sched_slice(task);
    task->eevdf_slice = slice;
    uint64_t credit = task_vruntime_delta(task, EEVDF_WAKEUP_CREDIT);
    task->eevdf_vruntime = base_vruntime > credit ? base_vruntime - credit : 0;
    renew_eevdf_request(task);
    task->eevdf_last_start = now;
}

void scheduler_init_task(tcb_t task)
{
    init_task_eevdf_entity(task, 0, nanoTime());
}

static void mark_task_dispatched(tcb_t task, uint64_t now)
{
    if (task == NULL) return;
    if (task->eevdf_slice < EEVDF_MIN_SLICE_NS) {
        task->eevdf_slice = EEVDF_BASE_SLICE_NS;
    }
    if (task->eevdf_deadline == 0) renew_eevdf_request(task);
    task->eevdf_last_start = now;
}

static uint64_t java_debug_last_ns = 0;

static void debug_java_runqueue_locked(PROCESSOR_INFO *cpu, uint64_t now)
{
    if (cpu == NULL || cpu->scheduler_queue == NULL) return;

    bool has_java = false;
    queue_foreach(cpu->scheduler_queue, node)
    {
        tcb_t task = (tcb_t)node->data;
        if (task != NULL && strstr(task->name, "java") != NULL)
        {
            has_java = true;
            break;
        }
    }
    if (!has_java) return;

    uint64_t last = __atomic_load_n(&java_debug_last_ns, __ATOMIC_RELAXED);
    if (now - last < 1000000000ULL ||
        !__atomic_compare_exchange_n(&java_debug_last_ns, &last, now, false, __ATOMIC_RELAXED, __ATOMIC_RELAXED))
        return;

    tcb_t current = cpu->current_task;
    write_serial_fmt("[DEBUG-java-hang] runqueue cpu=%llu current=%s/%llu status=%d\n",
                     (unsigned long long)cpu->processor_id,
                     current != NULL ? current->name : "?",
                     (unsigned long long)(current != NULL ? current->tid : 0),
                     current != NULL ? current->status : -1);
    size_t shown = 0;
    queue_foreach(cpu->scheduler_queue, node)
    {
        tcb_t task = (tcb_t)node->data;
        if (task == NULL || strstr(task->name, "java") == NULL) continue;
        write_serial_fmt("[DEBUG-java-hang] task tid=%llu status=%d vruntime=%llu deadline=%llu last=%llu\n",
                         (unsigned long long)task->tid,
                         task->status,
                         (unsigned long long)task->eevdf_vruntime,
                         (unsigned long long)task->eevdf_deadline,
                         (unsigned long long)task->eevdf_last_start);
        if (++shown == 32) break;
    }
}

static tcb_t select_next_task_locked(PROCESSOR_INFO *cpu)
{
    if (cpu == NULL) return NULL;

    lock_queue *queue = cpu->scheduler_queue;
    if (queue == NULL || queue->head == NULL) return NULL;

    tcb_t current = get_current_task();
    uint64_t now = nanoTime();
    debug_java_runqueue_locked(cpu, now);
    wake_sleeping_task(current, now, current != NULL ? current->eevdf_vruntime : 0);

    tcb_t fallback = NULL;
    tcb_t idle = NULL;
    const uint64_t avg_vruntime = queue_average_vruntime(queue, current, now, &fallback, &idle);
    tcb_t best = NULL;

    lock_node *node = queue->head;
    while (node != NULL) {
        tcb_t candidate = (tcb_t)node->data;
        if (is_eevdf_runnable(candidate, current) && candidate->eevdf_vruntime <= avg_vruntime &&
            deadline_before(candidate, best)) {
            best = candidate;
        }
        node = node->next;
    }

    if (best == NULL) best = fallback;

    tcb_t result = best != NULL ? best : (is_current_task_runnable(current) ? current : idle);
    if (result != NULL) mark_task_dispatched(result, now);
    return result;
}

tcb_t select_next_task_safe()
{
    PROCESSOR_INFO *cpu = get_current_cpu();
    lock_queue *queue = cpu != NULL ? cpu->scheduler_queue : NULL;
    if (queue == NULL) return NULL;

    spin_lock(&queue->lock);
    tcb_t result = select_next_task_locked(cpu);
    spin_unlock(&queue->lock);
    return result;
}

tcb_t select_next_task()
{
    tcb_t next = select_next_task_safe();
    
    // 如果没有找到合适的任务，返回当前任务（如果可运行）
    if (next == NULL) {
        tcb_t current = get_current_task();
        if (current && (current->status == RUNNING || current->status == START)) {
            return current;
        }
        return NULL;
    }
    
    return next;
}

extern pcb_t kernel_group;
static registers_t *scheduler_interrupt_handle(registers_t *reg, bool timer_tick)
{
    if (!scheduler_is_enabled()) {
        send_eoi();
        return reg;
    }

    if (timer_tick)
    {
        anonfs_timerfd_check_wakeup();
        syscall_itimer_tick();
    }

    tcb_t current = get_current_task();
    if (current == NULL) {
        send_eoi();
        return reg;
    }

    PROCESSOR_INFO *cpu = get_current_cpu();
    if (likely(current->status == RUNNING && current->task_level != TASK_IDLE_LEVEL)) {
        uint64_t now = nanoTime();
        bool request_expired = charge_current_eevdf_runtime(current, now);
        if (timer_tick)
        {
            cpu->scheduler_ticks++;
            if (!request_expired && cpu->scheduler_ticks < TIME_SLICE)
            {
                send_eoi();
                return reg;
            }
        }
    } else {
        cpu->scheduler_ticks = 0;
    }

    lock_queue *queue = cpu->scheduler_queue;
    if (queue == NULL) {
        cpu->scheduler_ticks = 0;
        send_eoi();
        return reg;
    }

    // Selection and current_task publication form one runqueue transaction.
    // A reaper holding the same lock can then distinguish queued from on-CPU tasks.
    spin_lock(&queue->lock);
    tcb_t best = select_next_task_locked(cpu);
    if (best == NULL || best == current) {
        cpu->scheduler_ticks = 0;
        spin_unlock(&queue->lock);
        send_eoi();
        return reg;
    }

    // 记录当前线程运行时最新的 FSBASE，避免调度后丢失用户态 TLS 环境。
    current->fs_base = read_fsbase();

    // 任务寻父处理
    if (best->parent_group && 
        (best->parent_group->parent_task == NULL || 
         best->parent_group->parent_task->status == DEATH || 
         best->parent_group->parent_task->status == OUT)) {
        best->parent_group->parent_task = kernel_group;
    }

    // 正式切换
    if (get_current_cpu()->current_task != best) {
        disable_scheduler();
        
        // 更新任务状态
        if (current->status == RUNNING) { 
            current->status = START; 
        }
        if (best->status == START || best->status == CREATE) { 
            best->status = RUNNING; 
        }
        
        // 只有上下文有效的任务才切换
        if (best->context0.rip != 0) {
            cpu->scheduler_ticks = 0;
            change_proccess(reg, current, best);
            cpu->current_task = best;
        } else {
            // 如果上下文无效，不切换并恢复状态
            current->status = RUNNING;
            cpu->scheduler_ticks = 0;
        }
        
        enable_scheduler();
    }
    spin_unlock(&queue->lock);
    send_eoi();
    return reg;
}

extern "C" registers_t *timer_handle(registers_t *reg)
{
    return scheduler_interrupt_handle(reg, true);
}

extern "C" registers_t *c_ipi_reschedule_handler(registers_t *reg)
{
    return scheduler_interrupt_handle(reg, false);
}

void scheduler_yield()
{
    if (!scheduler_is_enabled()) return;
    get_current_cpu()->scheduler_ticks = TIME_SLICE;
    __asm__ volatile("int %0" ::"i"(32));
}
EXPORT_SYMBOL(scheduler_yield);

void scheduler_sleep_ns(uint64_t nano)
{
    if (!scheduler_is_enabled() || nano == 0) {
        scheduler_yield();
        return;
    }

    tcb_t current = get_current_task();
    if (current == NULL || current->task_level == TASK_IDLE_LEVEL) {
        scheduler_yield();
        return;
    }

    uint64_t now = nanoTime();
    uint64_t wakeup_time = now + nano;
    if (wakeup_time < now) wakeup_time = (uint64_t)-1;

    current->wakeup_time = wakeup_time;
    current->status = WAIT;
    do {
        scheduler_yield();
    } while (current->status == WAIT);

    if (current->status == START) current->status = RUNNING;
}
EXPORT_SYMBOL(scheduler_sleep_ns);

void scheduler_wake_task(tcb_t task)
{
    if (task == NULL || (task->status != WAIT && task->status != FUTEX)) return;

    PROCESSOR_INFO *target_cpu = task->cpu_id < get_cpu_num() ? get_cpu(task->cpu_id) : NULL;
    lock_queue *target_queue = target_cpu != NULL ? target_cpu->scheduler_queue : NULL;
    if (target_queue == NULL) {
        task->wakeup_time = 0;
        task->status = START;
        return;
    }

    spin_lock(&target_queue->lock);
    if (task->status != WAIT && task->status != FUTEX) {
        spin_unlock(&target_queue->lock);
        return;
    }

    // Per-CPU run queues have independent vruntime timelines. A cross-CPU
    // wakeup must use the target queue's timeline, not the waker's vruntime.
    uint64_t base_vruntime = queue_average_vruntime(target_queue, NULL, nanoTime(), NULL, NULL);
    task->wakeup_time = 0;
    task->status = START;
    apply_eevdf_wakeup_credit(task, base_vruntime);
    tcb_t current = target_cpu->current_task;
    bool should_reschedule =
        current == NULL || current->task_level == TASK_IDLE_LEVEL || deadline_before(task, current);
    if (should_reschedule)
    {
        __atomic_store_n(&target_cpu->scheduler_ticks, TIME_SLICE, __ATOMIC_RELEASE);
    }
    spin_unlock(&target_queue->lock);

    if (should_reschedule && target_cpu != get_current_cpu())
    {
        lapic_send_fixed_ipi(target_cpu->lapic_id, LAPIC_RESCHEDULE_VECTOR);
    }
}
EXPORT_SYMBOL(scheduler_wake_task);

void scheduler_reweight_task(tcb_t task)
{
    if (task == NULL || task->task_level == TASK_IDLE_LEVEL) return;
    renew_eevdf_request(task);
}

void debug_sched_queue(lock_queue *q)
{
    if (q == NULL) return;
    spin_lock(&q->lock);
    lock_node *current = q->head;
    write_serial_fmt("Process %d Scheduler Queue: ", get_current_cpu()->lapic_id);
    while (current != NULL)
    {
        write_serial_fmt("-> %s", ((tcb_t)current->data)->name);
        current = current->next;
    }
    write_serial_string("\n");
    spin_unlock(&q->lock);
}

static size_t scheduler_runnable_load(PROCESSOR_INFO *cpu)
{
    if (cpu == NULL || cpu->scheduler_queue == NULL) return (size_t)-1;

    size_t runnable = 0;
    spin_lock(&cpu->scheduler_queue->lock);
    queue_foreach(cpu->scheduler_queue, node)
    {
        tcb_t task = (tcb_t)node->data;
        if (task == cpu->current_task)
        {
            if (is_current_task_runnable(task) && task->task_level != TASK_IDLE_LEVEL) runnable++;
        }
        else if (is_task_schedulable(task, cpu->current_task))
        {
            runnable++;
        }
    }
    spin_unlock(&cpu->scheduler_queue->lock);
    return runnable;
}

size_t add_task(tcb_t new_task)
{
    if (new_task == NULL) return -1;

    spin_lock(&scheduler_lock);

    // 确保任务有基本设置
    if (new_task->status == CREATE)
    {
        new_task->status = START;
    }
    
    bool uses_user_address_space =
        new_task->task_level == TASK_APPLICATION_LEVEL ||
        (new_task->parent_group != NULL && new_task->parent_group != kernel_group);

    // Without cross-CPU TLB shootdown, a user page table is assigned once and never migrated.
    struct PROCESSOR_INFO *min_cpu = NULL;
    size_t min_cpu_index = TASK_CPU_UNASSIGNED;
    if (uses_user_address_space && new_task->parent_group->home_cpu < get_cpu_num())
    {
        min_cpu_index = new_task->parent_group->home_cpu;
        min_cpu = get_cpu(min_cpu_index);
    }

    if (min_cpu == NULL || min_cpu->scheduler_queue == NULL)
    {
        size_t cpu_count = get_cpu_num();
        size_t best_load = (size_t)-1;
        size_t start_cpu = cpu_count != 0 ? next_cpu_hint % cpu_count : 0;
        for (size_t offset = 0; offset < cpu_count; offset++)
        {
            size_t i = (start_cpu + offset) % cpu_count;
            struct PROCESSOR_INFO *candidate = get_cpu(i);
            if (candidate == NULL || candidate->scheduler_queue == NULL) continue;
            size_t load = scheduler_runnable_load(candidate);
            if (min_cpu == NULL || load < best_load)
            {
                min_cpu = candidate;
                min_cpu_index = i;
                best_load = load;
                if (load == 0) break;
            }
        }
        if (cpu_count != 0 && min_cpu_index != TASK_CPU_UNASSIGNED)
            next_cpu_hint = (min_cpu_index + 1) % cpu_count;
    }

    if (min_cpu == NULL || min_cpu_index == TASK_CPU_UNASSIGNED)
    {
        spin_unlock(&scheduler_lock);
        return (size_t)-1;
    }

    if (uses_user_address_space && new_task->parent_group->home_cpu == TASK_CPU_UNASSIGNED)
    {
        new_task->parent_group->home_cpu = min_cpu_index;
    }

    uint64_t now = nanoTime();
    spin_lock(&min_cpu->scheduler_queue->lock);
    uint64_t base_vruntime = queue_average_vruntime(min_cpu->scheduler_queue, NULL, now, NULL, NULL);
    spin_unlock(&min_cpu->scheduler_queue->lock);
    init_task_eevdf_entity(new_task, base_vruntime, now);
    new_task->cpu_id      = min_cpu_index;
    new_task->queue_index = queue_enqueue_ref(min_cpu->scheduler_queue, new_task, &new_task->sched_node);

    // debug_sched_queue(min_cpu->scheduler_queue);
    
    spin_unlock(&scheduler_lock);
    return new_task->queue_index;
}

void remove_task(tcb_t task) {
    if (task == NULL) return;
    spin_lock(&scheduler_lock);

    if (task->cpu_id < get_cpu_num()) {
        PROCESSOR_INFO *cpu = get_cpu(task->cpu_id);
        if (cpu != NULL &&
            cpu->scheduler_queue != NULL &&
            task->sched_node != NULL &&
            task->sched_node->data == task) {
            queue_remove_node(cpu->scheduler_queue, task->sched_node);
            task->sched_node = NULL;
            spin_unlock(&scheduler_lock);
            return;
        }
    }

    for (size_t i = 0; i < get_cpu_num(); i++) {
        PROCESSOR_INFO *cpu = get_cpu(i);
        if (cpu == NULL || cpu->scheduler_queue == NULL) continue;
        lock_node *node = cpu->scheduler_queue->head;
        while (node != NULL && node->data != task) node = node->next;
        if (node == NULL) continue;

        task->cpu_id = i;
        task->sched_node = node;
        queue_remove_node(cpu->scheduler_queue, task->sched_node);
        task->sched_node = NULL;
        break;
    }

    spin_unlock(&scheduler_lock);
}

bool scheduler_detach_process(pcb_t process)
{
    if (process == NULL) return false;

    spin_lock(&scheduler_lock);
    process->status = DEATH;

    // First establish that no thread from this address space is current. Once
    // the process is DEATH, a later selection cannot make one current.
    for (size_t i = 0; i < get_cpu_num(); i++) {
        PROCESSOR_INFO *cpu = get_cpu(i);
        lock_queue *queue = cpu != NULL ? cpu->scheduler_queue : NULL;
        if (queue == NULL) continue;

        spin_lock(&queue->lock);
        tcb_t current = cpu->current_task;
        if (current != NULL && current->parent_group == process) {
            spin_unlock(&queue->lock);
            spin_unlock(&scheduler_lock);
            return false;
        }
        spin_unlock(&queue->lock);
    }

    for (size_t i = 0; i < get_cpu_num(); i++) {
        PROCESSOR_INFO *cpu = get_cpu(i);
        lock_queue *queue = cpu != NULL ? cpu->scheduler_queue : NULL;
        if (queue == NULL) continue;

        spin_lock(&queue->lock);
        lock_node *node = queue->head;
        while (node != NULL) {
            lock_node *next = node->next;
            tcb_t task = (tcb_t)node->data;
            if (task != NULL && task->parent_group == process) {
                task->status = DEATH;
                task->sched_node = NULL;
                queue_remove_node_locked(queue, node);
            }
            node = next;
        }
        spin_unlock(&queue->lock);
    }
    spin_unlock(&scheduler_lock);
    return true;
}
