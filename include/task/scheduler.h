#pragma once
#include <stdint.h>

typedef struct thread_control_block *tcb_t;
typedef struct process_control_block *pcb_t;

extern const uint64_t TIME_SLICE;
extern const uint64_t MIN_SLICE;

// 调度器函数声明
bool scheduler_is_enabled();
void scheduler_yield();
void scheduler_sleep_ns(uint64_t nano);
void scheduler_wake_task(tcb_t task);
void scheduler_tick();
void scheduler_init_task(tcb_t task);
void scheduler_reweight_task(tcb_t task);
bool scheduler_detach_process(pcb_t process);

// tcb_t select_next_task_safe();
