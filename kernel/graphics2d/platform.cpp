#include <cpu/lock.h>
#include <cpu/regio.h>
#include <graphics/accel2d_queue.h>
#include <task/kernel_worker.h>
#include <task/pcb.h>
#include <task/scheduler.h>

#include "internal.h"

extern uint64_t nanoTime();

namespace {
spin_t state_lock = SPIN_INIT;
tcb_t  worker_task;
uint32_t worker_event;

void worker(void *)
{
    __atomic_store_n(&worker_task, get_current_task(), __ATOMIC_RELEASE);
    for (;;)
    {
        __atomic_store_n(&worker_event, 0U, __ATOMIC_RELEASE);
        const uint64_t started  = nanoTime();
        bool           progress = false;
        unsigned       steps    = 0;
        do
        {
            g2d_service_step(&progress);
            ++steps;
        } while (progress && steps < 64 && nanoTime() - started < 1000000ULL);
        // Bound CPU work even for a CPU-fallback queue. A pending device with
        // no progress keeps the timed poll until its backend supports IRQs.
        if (progress)
            scheduler_yield();
        else
            scheduler_wait_event(&worker_event, 1000000ULL);
    }
}
} // namespace

bool g2d_platform_can_run()
{
    // IF also rejects sheet/dock spin-lock holders and interrupt handlers in the normal kernel entry path.
    return (get_rflags() & (1ULL << 9)) && scheduler_is_enabled();
}

bool g2d_platform_is_worker()
{
    tcb_t owner = __atomic_load_n(&worker_task, __ATOMIC_ACQUIRE);
    return owner && get_current_task() == owner;
}

void g2d_state_lock()
{
    spin_lock(&state_lock);
}

void g2d_state_unlock()
{
    spin_unlock(&state_lock);
}

uint64_t g2d_platform_now()
{
    return nanoTime();
}

void g2d_platform_sleep(uint64_t duration_ns)
{
    scheduler_sleep_ns(duration_ns);
}

G2DStatus g2d_platform_start_worker()
{
    __SIZE_TYPE__ tid = create_kernel_worker((void *)worker, nullptr, "graphics2d");
    return (int64_t)tid < 0 ? G2D_NO_MEMORY : G2D_OK;
}

void g2d_platform_notify_worker()
{
    __atomic_store_n(&worker_event, 1U, __ATOMIC_RELEASE);
    tcb_t owner = __atomic_load_n(&worker_task, __ATOMIC_ACQUIRE);
    if (owner) scheduler_wake_task(owner);
}
