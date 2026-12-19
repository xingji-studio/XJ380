# SPDX-License-Identifier: Apache-2.0
"""Exercise scheduler ABI ranges and honest unsupported-policy errors."""
from pathlib import Path
import subprocess
import tempfile
import unittest
from test_elf_loader import function
from ninja_compile import compile_with_ninja

ROOT = Path(__file__).resolve().parents[1]


class SchedulerPolicyTests(unittest.TestCase):
    def test_ranges_validation_and_normal_policy(self):
        source = (ROOT / "OpenXJ380/kernel/syscall/sys.cpp").read_text()
        adapter = r'''
#include <cassert>
#include <cerrno>
#include <cstdint>
#include <cstring>
#define sys_(name, ...) uint64_t sys_##name(__VA_ARGS__)
#define SYSCALL_FAULT_(error) uint64_t(-int64_t(error))
struct Process { int pid = 10; void *scope = nullptr; } process;
struct Task { Process *parent_group = &process; int tid = 12; } task;
using tcb_t = Task *;
Task *get_current_task() { return &task; }
void *linux_process_scope(Process *p) { return p ? p->scope : nullptr; }
int linux_process_pid(Process *p, void *) { return p ? p->pid : 0; }
int linux_thread_tid(Task *t, void *) { return t ? t->tid : 0; }
void *current_user_pagedir() { return nullptr; }
bool invalid_pointer;
bool copy_from_user_pagedir(void *, void *to, const void *from, unsigned count)
{ if (invalid_pointer) return false; memcpy(to, from, count); return true; }
bool scheduler_affinity_target_exists(int pid) { return pid == 20; }
'''
        handlers = "\n".join(function(source, marker) for marker in (
            "static bool scheduler_query_is_current(", "static bool scheduler_policy_known(",
            "sys_(sched_get_priority_min,", "sys_(sched_get_priority_max,", "sys_(sched_setscheduler,"))
        cases = r'''
int main()
{
    for (int policy : {0, 3, 5, 6})
        assert(sys_sched_get_priority_min(policy) == 0 && sys_sched_get_priority_max(policy) == 0);
    for (int policy : {1, 2})
        assert(sys_sched_get_priority_min(policy) == 1 && sys_sched_get_priority_max(policy) == 99);
    for (int policy : {-1, 4, 7, 0x40000000})
        assert(int64_t(sys_sched_get_priority_min(policy)) == -EINVAL &&
               int64_t(sys_sched_get_priority_max(policy)) == -EINVAL);
    int priority = 0;
    for (int pid : {0, 10, 12}) assert(sys_sched_setscheduler(pid, 0, &priority) == 0);
    assert(int64_t(sys_sched_setscheduler(-1, 0, &priority)) == -EINVAL);
    assert(int64_t(sys_sched_setscheduler(0, 0, nullptr)) == -EINVAL);
    assert(int64_t(sys_sched_setscheduler(99, 0, &priority)) == -ESRCH);
    assert(int64_t(sys_sched_setscheduler(20, 0, &priority)) == -EPERM);
    process.scope = &process;
    assert(sys_sched_setscheduler(0, 0, &priority) == 0);
    assert(int64_t(sys_sched_setscheduler(20, 0, &priority)) == -ESRCH);
    process.scope = nullptr;
    assert(int64_t(sys_sched_setscheduler(0, 3, &priority)) == -EOPNOTSUPP);
    assert(int64_t(sys_sched_setscheduler(0, 6, &priority)) == -EINVAL);
    priority = 1;
    assert(int64_t(sys_sched_setscheduler(0, 0, &priority)) == -EINVAL);
    assert(int64_t(sys_sched_setscheduler(0, 1, &priority)) == -EPERM);
    priority = 100;
    assert(int64_t(sys_sched_setscheduler(0, 2, &priority)) == -EINVAL);
    invalid_pointer = true;
    assert(int64_t(sys_sched_setscheduler(0, 0, &priority)) == -EFAULT);
    task.parent_group = nullptr;
    assert(!scheduler_query_is_current(0));
}
'''
        with tempfile.TemporaryDirectory(prefix="xj380-sched-policy-") as temporary:
            work = Path(temporary)
            (work / "test.cpp").write_text("#include <initializer_list>\n" + adapter + handlers + cases)
            compile_with_ninja(work, ["clang++", "-std=c++17", "-Wall", "-Wextra", "-Werror", "-O2",
                            str(work / "test.cpp"), "-o", str(work / "test")])
            subprocess.run([str(work / "test")], check=True)


if __name__ == "__main__":
    unittest.main()
