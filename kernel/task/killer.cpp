#include <proto.hpp>
#include <task/killer.h>

lock_queue        *death_proc_queue; // 死亡进程队列
extern lock_queue *pcb_group_queue;

_Noreturn void halt_service() {
    while (1)
     {
        open_interrupt;
        tcb_t task = NULL;
        spin_lock(get_current_cpu()->death_queue->lock);
        queue_foreach(get_current_cpu()->death_queue, node) {
            task = (tcb_t)node->data;
            if (task == NULL) continue;
            break;
        }
        spin_unlock(get_current_cpu()->death_queue->lock);
        if (task == NULL || task->status != DEATH) {
            scheduler_yield();
            continue;
        }
        queue_remove_at(get_current_cpu()->death_queue, task->death_index);
        kill_thread0(task);
        queue_remove_at(task->parent_group->thread_queue, task->group_index);
        free(task);
    }
}

_Noreturn void killer_service() {
    while(1) {
        // 释放无线程进程
        spin_lock(pcb_group_queue->lock);
        pcb_t death_proc = NULL;
        queue_foreach(pcb_group_queue, node) {
            pcb_t process = (pcb_t)node->data;
            if (process == NULL) continue;
            if (process->thread_queue->size == 0 && process->status == RUNNING) {
                death_proc = process;
            }
        }
        spin_unlock(pcb_group_queue->lock);
        if (death_proc != NULL) {
            write_serial_fmt("Process %s has no thread, kill it.\n", death_proc->name);
            kill_proc(death_proc, 0, true);
        }
        if (death_proc_queue->size == 0) {
            __asm__ volatile("pause" ::: "memory");
            scheduler_yield();
            continue;
        }

        // 释放死亡进程
        pcb_t task = NULL;
        queue_foreach(death_proc_queue, node) {
            task = (pcb_t)node->data;
            if (task == NULL) continue;
            bool is_out = true;
            spin_lock(task->thread_queue->lock);
            queue_foreach(task->thread_queue, node0) {
                tcb_t thread = (tcb_t)node0->data;
                if (thread == NULL) continue;
                if (thread->status != OUT) {
                    is_out = false;
                    break;
                }
            }
            spin_unlock(task->thread_queue->lock);
            if (is_out) break;
            task = NULL;
        }
        if (task == NULL) continue;
        queue_remove_at(death_proc_queue, task->death_index);
        kill_proc0(task);
    }
}

void add_death_proc(pcb_t task) {
    if (task == NULL) return;
    task->death_index = lock_queue_enqueue(death_proc_queue, task);
    spin_unlock(death_proc_queue->lock);
}

void killer_setup() {
    death_proc_queue = queue_init();
    create_kernel_thread((void *)killer_service, NULL, "KillerService", NULL, __SIZE_MAX__);
}