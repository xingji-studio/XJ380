// SPDX-License-Identifier: Apache-2.0
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <limits>

static uint64_t now, ready_at, dispatch_delay, worker_ticks;
static unsigned sleeps, updates;
static bool initialized;
static uint64_t nanoTime() { return now; }
static bool native_network_ready() { return initialized && now >= ready_at; }
static void xj380_update_net_state() { ++updates; }
static void scheduler_sleep_ns(uint64_t duration)
{
    assert(duration > 0 && duration <= 10000000ULL);
    // A network worker and ordinary tasks get CPU time while the caller waits.
    ++worker_ticks;
    ++sleeps;
    now += duration + dispatch_delay;
}

#include "production.inc"

static void reset()
{
    now = 1000000000ULL;
    ready_at = now;
    dispatch_delay = worker_ticks = sleeps = updates = 0;
    initialized = true;
}

int main()
{
    reset();
    assert(xj380_wait_network_ready() && !sleeps && !updates);
    reset(); ready_at = now + 25000000ULL;
    assert(xj380_wait_network_ready() && sleeps == 3 && worker_ticks == 3);
    reset(); initialized = false;
    uint64_t start = now;
    assert(!xj380_wait_network_ready() && now - start == 10000000000ULL && sleeps == 1000);
    reset(); initialized = false; dispatch_delay = 15000000ULL;
    start = now;
    assert(!xj380_wait_network_ready() && now - start == 10000000000ULL && sleeps == 400);
    reset(); initialized = false; dispatch_delay = 11000000000ULL;
    assert(!xj380_wait_network_ready() && sleeps == 1 && worker_ticks == 1);
    reset(); ready_at = now + 9999000000ULL; dispatch_delay = 13000000ULL;
    assert(xj380_wait_network_ready());
    reset(); now = std::numeric_limits<uint64_t>::max() - 5000000ULL; initialized = false;
    start = now;
    assert(!xj380_wait_network_ready() && now - start == 10000000000ULL);
    puts("socket readiness: bounded total deadline, sleep, worker progress and counter wrap PASS");
}
