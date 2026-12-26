// SPDX-License-Identifier: Apache-2.0
#include <cassert>
#include <cerrno>
#include <climits>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <mutex>
#include <sys/time.h>
#include <thread>

#define sigset_t uint64_t
#define sys_(name, ...) uint64_t sys_##name(__VA_ARGS__)
#define SYSCALL_FAULT_(error) uint64_t(-int64_t(error))
constexpr int MINSIG = 1, MAXSIG = 32, SIGALRM = 14, SIGKILL = 9, SIGSTOP = 19;
constexpr int SIG_BLOCK = 0, SIG_UNBLOCK = 1, SIG_SETMASK = 2, EOK = 0;
enum TaskStatus { RUNNING, WAIT, DEATH, OUT, ZOMBIE };
enum { SIGNAL_INTERNAL_TERM, SIGNAL_INTERNAL_IGN };
using sighandler_t = void (*)();
#define SIG_DFL ((sighandler_t)0)
#define SIG_IGN ((sighandler_t)1)
static void handler() {}
int signal_internal_decisions[65];
struct spin_t { std::mutex mutex; bool held = false; };
void spin_lock(spin_t *lock) { lock->mutex.lock(); assert(!lock->held); lock->held = true; }
void spin_unlock(spin_t *lock) { assert(lock->held); lock->held = false; lock->mutex.unlock(); }
struct lock_node { void *data; lock_node *next = nullptr; };
struct lock_queue { spin_t lock; lock_node *head = nullptr; };
#define queue_foreach(queue, node) for (lock_node *node = (queue)->head; node; node = node->next)
struct Process
{
    uint64_t pid = 10, process_group_id = 10;
    TaskStatus status = RUNNING;
    bool linux_abi = true;
    lock_queue *thread_queue = nullptr;
    spin_t alarm_lock;
    uint64_t alarm_deadline_ns = 0;
    uint64_t alarm_interval_ns = 0;
};
using pcb_t = Process *;
struct Task
{
    pcb_t parent_group;
    TaskStatus status = RUNNING;
    uint64_t signal = 0, blocked = 0;
    bool kernel_exit_pending = false;
    uint64_t wait_saved_sigmask = 0;
    bool wait_restore_sigmask = false;
    sighandler_t actions[65] = {};
};
using tcb_t = Task *;
static Process process, peer, other;
static Task task{&process}, peer_task{&peer}, other_task{&other};
static tcb_t current = &task;
tcb_t get_current_task() { return current; }
struct LinuxPidNamespace {};
pcb_t kernel_group;
LinuxPidNamespace *linux_process_scope(pcb_t) { return nullptr; }
int32_t linux_process_pid(pcb_t p, const LinuxPidNamespace *) { return int32_t(p->pid); }
int32_t linux_process_group(pcb_t p, const LinuxPidNamespace *) { return int32_t(p->process_group_id); }
bool signal_user_permitted(pcb_t, pcb_t, int) { return true; }
bool signal_queue_allowed(tcb_t, int, bool) { return true; }
bool pid_init_ignores_default(tcb_t, int) { return false; }
static lock_queue processes, threads, peer_threads, other_threads;
lock_queue *pcb_group_queue = &processes;
static uint64_t now = 5000000000ULL;
uint64_t bootNanoTime() { return now; }
static bool bad_copy;
void *current_user_pagedir() { return nullptr; }
bool copy_from_user_pagedir(void *, void *to, const void *from, unsigned bytes)
{ if (!from || bad_copy) return false; memcpy(to, from, bytes); return true; }
bool copy_to_user_pagedir(void *, void *to, const void *from, unsigned bytes)
{ if (!to || bad_copy) return false; memcpy(to, from, bytes); return true; }
struct LinuxItimerval { timeval interval; timeval value; };
static uint64_t signal_bit(tcb_t, int sig) { return 1ULL << (sig - 1); }
static uint64_t unmaskable(tcb_t t) { return signal_bit(t, SIGKILL) | signal_bit(t, SIGSTOP); }
static int last_signal(tcb_t t) { return t->parent_group->linux_abi ? 64 : 32; }
static sighandler_t handler_for(tcb_t t, int sig) { return t->actions[sig]; }
static unsigned wakeups;
void scheduler_wake_task(tcb_t t)
{
    assert(t->parent_group->thread_queue->lock.held);
    __atomic_fetch_add(&wakeups, 1U, __ATOMIC_RELAXED);
}
static unsigned waits, wait_mode;
bool signals_pending_quick(tcb_t);
void scheduler_wait_event(const uint32_t *event, uint64_t duration)
{
    assert(event && !*event && duration && !signals_pending_quick(current));
    ++waits;
    assert(waits <= 2); // Busy loops or ignored-signal returns cannot pass.
    if (wait_mode == 1 && waits == 1) current->signal |= signal_bit(current, 10);
    else current->signal |= signal_bit(current, SIGALRM);
}

#include "production.inc"

int main()
{
    lock_node thread_node{&task}, peer_thread_node{&peer_task}, other_thread_node{&other_task};
    threads.head = &thread_node; process.thread_queue = &threads;
    peer_threads.head = &peer_thread_node; peer.thread_queue = &peer_threads;
    other_threads.head = &other_thread_node; other.thread_queue = &other_threads;
    peer.pid = 11; peer.process_group_id = 10; other.pid = 12; other.process_group_id = 12;
    lock_node third{&other}, second{&peer, &third}, first{&process, &second};
    processes.head = &first;
    task.actions[SIGALRM] = handler;

    // Replacing/cancelling follows Linux's rounding, including subsecond tails.
    assert(sys_alarm(3) == 0);
    now += 1500000001ULL;
    assert(sys_alarm(4) == 1);
    assert(sys_alarm(0) == 4 && process.alarm_deadline_ns == 0);
    assert(sys_alarm(0) == 0);
    for (uint64_t remaining : {1ULL, 499999999ULL, 500000000ULL, 1000000000ULL,
                               1499999999ULL, 1500000000ULL, 1999999999ULL})
    {
        process.alarm_deadline_ns = now + remaining;
        uint64_t expected = remaining >= 1500000000ULL ? 2 : 1;
        assert(sys_alarm(0) == expected);
    }
    assert(sys_alarm(UINT32_MAX) == 0);
    assert(process.alarm_deadline_ns == now + uint64_t(UINT32_MAX) * 1000000000ULL);
    sys_alarm(0);

    // A delayed expiration forwards the periodic timer; it does not emit a
    // burst of missed standard signals or turn it into a one-shot.
    LinuxItimerval period{{0, 200000}, {0, 100000}}, snapshot{};
    assert(sys_setitimer(0, &period, &snapshot) == 0 && !snapshot.value.tv_usec);
    assert(sys_getitimer(0, &snapshot) == 0);
    assert(snapshot.value.tv_usec == 100000 && snapshot.interval.tv_usec == 200000);
    now += 550000000ULL;
    syscall_alarm_tick();
    syscall_alarm_tick();
    assert(wakeups == 1 && task.signal == signal_bit(&task, SIGALRM));
    assert(sys_getitimer(0, &snapshot) == 0 && snapshot.value.tv_usec == 150000);
    assert(sys_alarm(2) == 1 && sys_getitimer(0, &snapshot) == 0);
    assert(snapshot.value.tv_sec == 2 && !snapshot.interval.tv_usec);
    assert(int64_t(sys_setitimer(-1, &period, nullptr)) == -EINVAL);
    assert(int64_t(sys_setitimer(1, &period, nullptr)) == -ENOSYS);
    period.value.tv_usec = 1000000;
    assert(int64_t(sys_setitimer(0, &period, nullptr)) == -EINVAL);
    assert(sys_setitimer(0, nullptr, &snapshot) == 0 && snapshot.value.tv_sec == 2);
    assert(sys_getitimer(0, &snapshot) == 0 && !snapshot.value.tv_sec && !snapshot.interval.tv_usec);
    assert(int64_t(sys_getitimer(0, nullptr)) == -EFAULT);
    task.signal = 0; wakeups = 0;

    assert(sys_alarm(1) == 0);
    now += 999999999ULL;
    syscall_alarm_tick(); assert(wakeups == 0);
    ++now;
    std::thread a(syscall_alarm_tick), b(syscall_alarm_tick);
    a.join(); b.join(); // Competing expiry scans send exactly once.
    assert(wakeups == 1 && process.alarm_deadline_ns == 0 && signals_pending_quick(&task));
    syscall_alarm_tick(); assert(wakeups == 1);
    task.signal = 0;
    // Expiry also wakes an otherwise blocked process, without a sigsuspend call.
    task.status = WAIT; sys_alarm(1); now += 1000000000ULL;
    syscall_alarm_tick(); assert(wakeups == 2 && task.signal == signal_bit(&task, SIGALRM));
    task.status = RUNNING; task.signal = 0;
    process.status = ZOMBIE; process.alarm_deadline_ns = now;
    syscall_alarm_tick(); assert(wakeups == 2);
    process.status = RUNNING; process.alarm_deadline_ns = 0;
    now = UINT64_MAX - 10;
    sys_alarm(1); assert(process.alarm_deadline_ns == UINT64_MAX);
    now = UINT64_MAX; syscall_alarm_tick(); assert(wakeups == 3);
    now = 5000000000ULL; task.signal = 0;

    uint64_t mask = 0, saved = signal_bit(&task, SIGALRM);
    task.blocked = saved;
    assert(int64_t(sys_rt_sigsuspend(&mask, 16)) == -EINVAL && task.blocked == saved);
    bad_copy = true;
    assert(int64_t(sys_rt_sigsuspend(&mask, 8)) == -EFAULT && task.blocked == saved);
    bad_copy = false;
    assert(int64_t(sys_rt_sigsuspend(nullptr, 8)) == -EFAULT && task.blocked == saved);
    task.signal = signal_bit(&task, SIGALRM); waits = 0;
    assert(int64_t(sys_rt_sigsuspend(&mask, 8)) == -EINTR && waits == 0);
    assert(task.blocked == 0 && task.wait_restore_sigmask && task.wait_saved_sigmask == saved);
    // The original mask is retained for the handler's sigreturn, not restored early.
    task.signal = 0; task.blocked = saved; task.wait_restore_sigmask = false;
    waits = 0; wait_mode = 1; task.actions[10] = SIG_IGN;
    mask = unmaskable(&task);
    assert(int64_t(sys_rt_sigsuspend(&mask, 8)) == -EINTR && waits == 2);
    assert(task.blocked == 0 && task.wait_saved_sigmask == saved);
    task.signal = 0; task.kernel_exit_pending = true; waits = 0;
    assert(int64_t(sys_rt_sigsuspend(&mask, 8)) == -EINTR && waits == 0);
    task.kernel_exit_pending = false;
    signal_finish_wait(saved, false); assert(task.blocked == saved && !task.wait_restore_sigmask);

    // timeout's kill(0, sig) and kill(-pgid, sig) target all group members.
    task.signal = peer_task.signal = other_task.signal = 0;
    assert(sys_kill(0, 15) == 0 && task.signal && peer_task.signal && !other_task.signal);
    task.signal = peer_task.signal = 0;
    assert(sys_kill(-10, 0) == 0 && !task.signal && !peer_task.signal);
    assert(sys_kill(-10, 15) == 0 && task.signal && peer_task.signal && !other_task.signal);
    assert(sys_kill(12, 15) == 0 && other_task.signal);
    assert(int64_t(sys_kill(99, 0)) == -ESRCH);
    assert(int64_t(sys_kill(INT_MIN, 15)) == -ESRCH);
    assert(int64_t(sys_kill(10, 65)) == -EINVAL);
    assert(int64_t(sys_kill(-99, 15)) == -ESRCH);
    pcb_group_queue = nullptr; syscall_alarm_tick();
}
