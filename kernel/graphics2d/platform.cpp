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

void worker(void *)
{
    __atomic_store_n(&worker_task, get_current_task(), __ATOMIC_RELEASE);
    for (;;)
    {
        g2d_service();
        scheduler_sleep_ns(1000000ULL);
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
