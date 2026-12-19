# SPDX-License-Identifier: Apache-2.0
"""Run real unknown dispatch and bounded serial diagnostics under SMP load."""
from pathlib import Path
import subprocess
import tempfile
import unittest
from test_elf_loader import function
from ninja_compile import compile_with_ninja

ROOT = Path(__file__).resolve().parents[1]


class UnknownSyscallTests(unittest.TestCase):
    def test_enosys_complete_records_and_per_number_rate_limit(self):
        header = (ROOT / "include/syscall/unknown.h").read_text()
        self.assertEqual(header, (ROOT / "OpenXJ380/include/syscall/unknown.h").read_text())
        helper = function(header, "static inline void syscall_log_unknown(")
        dispatchers = []
        for filename, name in (("special/syscall.cpp", "root"),
                               ("OpenXJ380/kernel/syscall/syscall.cpp", "provider")):
            source = (ROOT / filename).read_text().split('extern "C" uint64_t c_syscall_handler', 1)[1]
            start = source.index("    default:\n")
            end = source.index("        break;", start)
            dispatchers.append("void dispatch_" + name + "(Regs *regs, uint64_t syscall_number)\n{\n" +
                               source[start + len("    default:\n"):end] + "}\n")
        adapter = r'''
#include <cassert>
#include <cerrno>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
struct Process { uint64_t pid = 42; } process;
struct Task { Process *parent_group = &process; uint64_t tid = 43; const char *name = "timeout"; } task;
using tcb_t = Task *;
using pcb_t = Process *;
Task *get_current_task() { return &task; }
std::mutex records_lock;
std::vector<std::string> records;
void write_serial_fmt(const char *format, ...)
{
    char line[256]; va_list args; va_start(args, format);
    int length = vsnprintf(line, sizeof(line), format, args); va_end(args);
    assert(length > 0 && unsigned(length) < sizeof(line) && line[length - 1] == '\n');
    std::lock_guard<std::mutex> guard(records_lock); records.emplace_back(line);
}
struct Regs { uint64_t rax = 0; };
'''
        cases = r'''
int main()
{
    for (auto dispatch : {dispatch_root, dispatch_provider})
    {
        Regs regs; dispatch(&regs, 222); assert(int64_t(regs.rax) == -ENOSYS);
    }
    assert(records.size() == 2 && records[0].find("nr=222 pid=42 tid=43 task=timeout count=1 scope=nr") !=
           std::string::npos);
    records.clear();
    std::vector<std::thread> workers;
    for (int cpu = 0; cpu < 4; ++cpu) workers.emplace_back([] {
        for (int i = 0; i < 1024; ++i) syscall_log_unknown(130);
    });
    for (auto &worker : workers) worker.join();
    assert(records.size() == 13); // 1, 2, 4, ... 4096: every call still counted.
    bool counts[13] = {};
    for (const auto &record : records)
    {
        assert(record.find("nr=130 pid=42 tid=43 task=timeout") != std::string::npos);
        unsigned long long count = 0;
        assert(sscanf(record.c_str() + record.find("count="), "count=%llu", &count) == 1);
        assert(count && !(count & (count - 1)) && count <= 4096);
        unsigned bit = __builtin_ctzll(count); assert(!counts[bit]); counts[bit] = true;
    }
    syscall_log_unknown(333); assert(records.size() == 14);
    syscall_log_unknown(UINT64_MAX); syscall_log_unknown(1024); syscall_log_unknown(1025);
    assert(records.size() == 16 && records.back().find("count=2 scope=other") != std::string::npos);
    task.parent_group = nullptr;
    syscall_log_unknown(444); assert(records.back().find("pid=0 tid=43") != std::string::npos);
}
'''
        with tempfile.TemporaryDirectory(prefix="xj380-unknown-syscall-") as temporary:
            work = Path(temporary)
            source = work / "test.cpp"
            source.write_text(adapter + helper + "\n" + "\n".join(dispatchers) + cases)
            binary = work / "test"
            compile_with_ninja(work, ["clang++", "-std=c++17", "-O2", "-Wall", "-Wextra", "-Werror", "-pthread",
                            str(source), "-o", str(binary)])
            subprocess.run([str(binary)], check=True, timeout=10)


if __name__ == "__main__":
    unittest.main()
