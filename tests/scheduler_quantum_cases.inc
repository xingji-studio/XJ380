// SPDX-License-Identifier: Apache-2.0

static void test_tick_cadence()
{
    registers_t frame;
    for (const uint64_t tick_ns : {1000000ULL, 4000000ULL})
    {
        for (bool sleeping : {false, true})
        {
            reset(2);
            const uint64_t start = clock_ns;
            if (sleeping) { tasks[1].status = WAIT; tasks[1].wakeup_time = start + 1000000; }
            unsigned ticks = 0;
            while (cpus[0].current_task == &tasks[0] && ticks < 5)
            {
                clock_ns += tick_ns;
                timer_handle(&frame);
                ++ticks;
            }
            assert(cpus[0].current_task == &tasks[1]);
            const auto elapsed = clock_ns - start;
            assert(elapsed == 4000000);
            printf("QUANTUM tick_ns=%llu sleeping=%u dispatch_ns=%llu\n",
                   (unsigned long long)tick_ns, unsigned(sleeping), (unsigned long long)elapsed);
        }
    }
    // A task dispatched between periodic ticks gets the remainder of its
    // nanosecond slice, rather than four additional interrupt periods.
    reset(2);
    clock_ns += 1000000;
    timer_handle(&frame);
    assert(cpus[0].current_task == &tasks[0]);
    clock_ns += 4000000;
    timer_handle(&frame);
    assert(cpus[0].current_task == &tasks[1]);
    reset(2);
    tasks[0].eevdf_slice = 1000000;
    clock_ns += 1000000;
    timer_handle(&frame);
    assert(cpus[0].current_task == &tasks[1]); // The existing short worker slice is honored.
    reset(2);
    clock_ns += 100000;
    timer_handle(&frame);
    assert(cpus[0].current_task == &tasks[0]); // No premature preemption.
    cpus[0].scheduler_ticks = TIME_SLICE;
    timer_handle(&frame);
    assert(cpus[0].current_task == &tasks[1]); // Explicit yield remains immediate.
    for (bool backwards : {false, true})
    {
        reset(2);
        if (backwards) --clock_ns;
        for (unsigned i = 0; i < 4; ++i) timer_handle(&frame);
        assert(cpus[0].current_task == &tasks[1]); // Clock failure retains bounded tick fallback.
    }
    reset(2);
    tasks[0].status = WAIT;
    tasks[0].wakeup_time = clock_ns + 100000000;
    timer_handle(&frame);
    assert(cpus[0].current_task == &tasks[1]); // A blocker does not consume the remaining slice.
    reset(2);
    cpus[0].scheduler_disable_depth = 1;
    clock_ns += 40000000;
    timer_handle(&frame);
    assert(cpus[0].current_task == &tasks[0]);
    cpus[0].scheduler_disable_depth = 0;
    timer_handle(&frame);
    assert(cpus[0].current_task == &tasks[1]);
}

int main() { test_tick_cadence(); }
