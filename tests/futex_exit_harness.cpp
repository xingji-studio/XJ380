// SPDX-License-Identifier: Apache-2.0
#include <cassert>
#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <stdexcept>

enum TaskStatus { RUNNING, START, WAIT, DEATH, OUT };
struct Task { TaskStatus status; bool kernel_exit_pending; uint64_t signal, blocked; } task;
using tcb_t = Task *;
struct page_directory_t {} directory;
struct spin_t { bool locked; };
static unsigned spin_depth, allocations, waits, yields, wakes;
static bool memory_locked, mapped = true, enabled = true;
static uint64_t now = 100;
static std::function<void(const uint32_t *)> on_wait;

void spin_lock(spin_t *lock) { assert(!lock->locked); lock->locked = true; ++spin_depth; }
void spin_unlock(spin_t *lock) { assert(lock->locked); lock->locked = false; --spin_depth; }
void mm_op_lock_acquire() { assert(!memory_locked && !spin_depth); memory_locked = true; }
void mm_op_lock_release() { assert(memory_locked && !spin_depth); memory_locked = false; }
bool user_range_mapped(page_directory_t *, void *, size_t) { assert(memory_locked); return mapped; }
uint64_t translate_address(page_directory_t *, uint64_t address) { assert(memory_locked); return address; }
void *phys_to_virt(uint64_t address) { return reinterpret_cast<void *>(address); }
bool scheduler_is_enabled() { return enabled; }
tcb_t get_current_task() { return &task; }
using sighandler_t = void (*)(int);
#define SIG_DFL nullptr
#define SIG_IGN reinterpret_cast<sighandler_t>(1)
static constexpr int MINSIG = 1, SIGNAL_INTERNAL_IGN = 1;
static int signal_internal_decisions[2] = {};
static int last_signal(tcb_t) { return 1; }
static uint64_t signal_bit(tcb_t, int) { return 1; }
static sighandler_t handler_for(tcb_t, int) { return SIG_DFL; }
#include "signal_production.inc"
uint64_t bootNanoTime() { return now; }
void scheduler_yield() { assert(!spin_depth && !memory_locked && !allocations); ++yields; }
void scheduler_wake_task(tcb_t target) { assert(target == &task); ++wakes; }
void scheduler_wait_event(const uint32_t *event, uint64_t)
{
    assert(!spin_depth && !memory_locked);
    // A real scheduler declines WAIT publication once group exit marks the
    // task terminal. Bound that immediate return so the old loop fails fast.
    if (++waits > 2) throw std::runtime_error("terminal futex kept waiting");
    on_wait(event);
}
void *tracked_calloc(size_t count, size_t size)
{
    assert(!spin_depth && !memory_locked);
    void *result = std::calloc(count, size);
    if (result) ++allocations;
    return result;
}
void tracked_free(void *address)
{
    assert(!spin_depth && !memory_locked && allocations);
    --allocations;
    std::free(address);
}

#define calloc tracked_calloc
#define free tracked_free
#include "FUTEX_PRODUCTION_SOURCE"
#undef calloc
#undef free

static void reset()
{
    assert(!allocations && !spin_depth && !memory_locked);
    for (auto &bucket : buckets) assert(!bucket.head && !bucket.lock.locked);
    task.status = RUNNING;
    waits = yields = wakes = 0;
    mapped = enabled = true;
    task.signal = task.blocked = 0;
    task.kernel_exit_pending = false;
    now = 100;
}

int main()
{
    uint32_t value = 0;
    for (TaskStatus terminal : {DEATH, OUT})
    {
        reset();
        on_wait = [&](const uint32_t *) { task.status = terminal; };
        assert(futex_wait_user(&directory, &value, 0, true, ~0U, ~0ULL) == -EINTR);
        assert(waits == 1 && !yields && !allocations);
    }
    reset();
    task.status = DEATH;
    assert(futex_wait_user(&directory, &value, 0, true, ~0U, ~0ULL) == -EINTR);
    assert(!waits && !yields && !allocations);

    reset();
    on_wait = [&](const uint32_t *) {
        assert(futex_wake_user(&directory, &value, true, 1, 2) == 0);
        assert(futex_wake_user(&directory, &value, true, 1, 1) == 1);
    };
    assert(futex_wait_user(&directory, &value, 0, true, 1, ~0ULL) == 0);
    assert(waits == 1 && wakes == 1 && !yields);

    reset();
    on_wait = [&](const uint32_t *) { task.signal = 1; };
    assert(futex_wait_user(&directory, &value, 0, true, ~0U, ~0ULL) == -EINTR);
    reset();
    on_wait = [&](const uint32_t *) { task.kernel_exit_pending = true; };
    assert(futex_wait_user(&directory, &value, 0, true, ~0U, ~0ULL) == -EINTR);
    assert(task.status == RUNNING && waits == 1 && !allocations); // Boundary may now drop the protected pin.
    reset();
    assert(futex_wait_user(&directory, &value, 0, true, ~0U, 99) == -ETIMEDOUT);
    assert(!waits);
    reset();
    assert(futex_wait_user(&directory, &value, 1, true, ~0U, ~0ULL) == -EAGAIN);
    reset();
    mapped = false;
    assert(futex_wait_user(&directory, &value, 0, true, ~0U, ~0ULL) == -EFAULT);
    reset();
    enabled = false;
    assert(futex_wait_user(&directory, &value, 0, true, ~0U, ~0ULL) == -EWOULDBLOCK);
    reset();
}
