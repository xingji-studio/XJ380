// SPDX-License-Identifier: Apache-2.0
#include <cassert>
#include <initializer_list>
#include <stddef.h>

enum TaskStatus { WAIT, START, RUNNING };
struct Task { size_t tid; TaskStatus status; int cpu_id; };
using tcb_t = Task *;
struct lock_node { void *data; lock_node *next; };
struct lock_queue { bool lock; lock_node *head; };
struct Process { lock_queue *thread_queue; };
using pcb_t = Process *;

static lock_queue groups, threads;
static lock_queue *pcb_group_queue;
static unsigned wake_calls, requests, requested_cpu;

static void spin_lock(bool *lock)
{
    assert(!*lock);
    if (lock == &threads.lock) assert(groups.lock);
    *lock = true;
}

static void spin_unlock(bool *lock)
{
    assert(*lock);
    if (lock == &groups.lock) assert(!threads.lock);
    *lock = false;
}

static int scheduler_wake_task_cpu(tcb_t task)
{
    assert(groups.lock && threads.lock);
    ++wake_calls;
    if (task->status != WAIT) return -1;
    task->status = START;
    return task->cpu_id;
}

static void scheduler_request_reschedule(unsigned cpu)
{
    assert(!groups.lock && !threads.lock);
    ++requests;
    requested_cpu = cpu;
}

#include "pipe_wake.inc"

int main()
{
    Task waiter{42, WAIT, 0}, stale{42, WAIT, 3};
    lock_node thread{&waiter, nullptr};
    threads.head = &thread;
    Process process{&threads};
    lock_node group{&process, nullptr};
    groups.head = &group;

    pipe_wake_live_waiter(&waiter, 42); // No process list during early boot.
    pcb_group_queue = &groups;
    pipe_wake_live_waiter(&stale, 42);  // Same TID, identity is no longer published.
    pipe_wake_live_waiter(&waiter, 41); // Reused address, detached waiter has the old TID.
    assert(!wake_calls && !requests && waiter.status == WAIT && stale.status == WAIT);

    for (unsigned cpu : {0U, 3U})
    {
        waiter.cpu_id = cpu;
        waiter.status = WAIT;
        wake_calls = requests = 0;
        requested_cpu = 99;
        pipe_wake_live_waiter(&waiter, 42);
        assert(wake_calls == 1 && waiter.status == START && requests == 1 && requested_cpu == cpu);
        pipe_wake_live_waiter(&waiter, 42);
        waiter.status = RUNNING;
        pipe_wake_live_waiter(&waiter, 42);
        assert(wake_calls == 3 && requests == 1 && waiter.status == RUNNING);
        assert(!groups.lock && !threads.lock);
    }
}
