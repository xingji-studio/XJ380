// SPDX-License-Identifier: Apache-2.0
#include "fd_adapters.inc"
#include "timerfd_api.inc"

constexpr int EPOLLRDNORM = 0x40;
static uint64_t now = 100;
static uint32_t generation;
static unsigned waits;
static fd_file_handle *arm_during_wait;
uint64_t bootNanoTime() { return now; }
uint32_t poll_readiness_snapshot() { return generation; }
void poll_notify_readiness() { ++generation; }
void poll_wait_readiness(uint32_t observed, uint64_t deadline, bool notifying)
{
    assert(observed == generation && notifying);
    ++waits;
    if (arm_during_wait)
    {
        assert(deadline == ~0ULL);
        LinuxTimerFdSpec spec{{}, {0, 550}};
        assert(timerfd_set_time(arm_during_wait, 1, &spec, nullptr) == 0);
        assert(generation == observed + 1);
        arm_during_wait = nullptr;
        return;
    }
    assert(deadline == (waits == 1 ? 450 : 550));
    now = deadline;
}

#include "timerfd.inc"

int main()
{
    assert(timerfd_create(-1, 0) == -EINVAL);
    assert(timerfd_create(1, 1) == -EINVAL);
    reject_install = true;
    assert(timerfd_create(1, 0) == -EMFILE);
    reject_install = false;
    int fd = timerfd_create(1, O_NONBLOCK | O_CLOEXEC);
    assert(fd >= 0);
    auto *handle = descriptors[fd];
    assert((handle->flags & (O_NONBLOCK | O_CLOEXEC)) == (O_NONBLOCK | O_CLOEXEC));
    uint64_t expires = 0;
    LinuxTimerFdSpec spec{{}, {0, 150}}, prior{};
    assert(timerfd_read_user(handle, &expires, 8, true) == -EAGAIN);
    assert(timerfd_set_time(handle, 1, &spec, &prior) == 0 && generation == 1 && !prior.value.nanoseconds);
    uint64_t deadline = 200;
    assert(timerfd_poll_events(handle->node, EPOLLIN, deadline) == 0 && deadline == 150);
    deadline = 120;
    assert(timerfd_poll_events(handle->node, EPOLLIN, deadline) == 0 && deadline == 120);
    deadline = 200;
    assert(timerfd_poll_events(handle->node, EPOLLOUT, deadline) == 0 && deadline == 200);
    assert(timerfd_get_time(handle, &prior) == 0 && prior.value.nanoseconds == 50);
    now = 150;
    assert(callbacks->poll(handle->node->handle, EPOLLIN | EPOLLOUT) == EPOLLIN);
    assert(timerfd_read_user(handle, &expires, 7, true) == -EINVAL);
    assert(timerfd_read_user(handle, reinterpret_cast<void *>(1), 8, true) == -EFAULT);
    assert(timerfd_read_user(handle, &expires, 8, true) == 8 && expires == 1);
    assert(!callbacks->poll(handle->node->handle, EPOLLIN));

    spec = {{0, 20}, {0, 10}};
    assert(timerfd_set_time(handle, 0, &spec, nullptr) == 0);
    now = 205;
    assert(timerfd_get_time(handle, &prior) == 0 && prior.interval.nanoseconds == 20 && prior.value.nanoseconds == 15);
    assert(timerfd_read_user(handle, &expires, 8, true) == 8 && expires == 3);
    deadline = 999;
    assert(timerfd_poll_events(handle->node, EPOLLIN, deadline) == 0 && deadline == 220);
    spec = {{}, {0, -1}};
    assert(timerfd_set_time(handle, 0, &spec, nullptr) == -EINVAL);
    spec = {};
    assert(timerfd_set_time(handle, 0, &spec, &prior) == 0 && prior.value.nanoseconds == 15);
    assert(timerfd_read_user(handle, &expires, 8, true) == -EAGAIN);

    spec.value.nanoseconds = 450;
    assert(timerfd_set_time(handle, 1, &spec, nullptr) == 0);
    assert(timerfd_read_user(handle, &expires, 8, false) == 8 && expires == 1 && waits == 1);
    arm_during_wait = handle;
    assert(timerfd_read_user(handle, &expires, 8, false) == 8 && expires == 1 && waits == 3 && now == 550);
    fd_retire_handle(handle);
}
