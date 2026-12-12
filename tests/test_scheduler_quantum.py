"""Run the real timer/selector at 250 Hz, 1000 Hz and 4000 Hz with a negative control."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class SchedulerQuantumTests(unittest.TestCase):
    def test_elapsed_slice_and_short_sleep_at_supported_timer_rates(self):
        source = (ROOT / "OpenXJ380/kernel/task/scheduler.cpp").read_text()
        production = (source[source.index("struct SchedulerReferences"):
                             source.index("/*\n * Keep boot/fatal")] +
                      source[source.index("static inline bool is_task_schedulable"):
                             source.index("void scheduler_yield()")] +
                      source[source.index("static uint64_t wakeup_base_vruntime_locked("):
                             source.index("EXPORT_SYMBOL(scheduler_wake_task);")])
        gate = "cpu->scheduler_ticks < TIME_SLICE && !slice_expired"
        self.assertEqual(production.count(gate), 1)
        control = production.replace(gate, "cpu->scheduler_ticks < TIME_SLICE")
        adapter = (ROOT / "tests/scheduler_fairness_harness.cpp").read_text()
        adapter = adapter[:adapter.index("int main()")]
        cases = (ROOT / "tests/scheduler_quantum_cases.inc").read_text()
        with tempfile.TemporaryDirectory(prefix="xj380-scheduler-quantum-") as directory:
            work = Path(directory)
            (work / "quantum.cpp").write_text("#include <initializer_list>\n" + adapter + cases)
            for label, code in (("production", production), ("four_tick_control", control)):
                with self.subTest(policy=label):
                    (work / "scheduler_fairness_production.inc").write_text(code)
                    binary = work / label
                    subprocess.run([os.environ.get("CXX", "c++"), "-std=c++17", "-O1", "-g", "-Wall",
                                    "-Wextra", "-Werror", "-Wno-unused-function", "-Wno-unused-variable",
                                    "-fsanitize=address,undefined", "-fno-omit-frame-pointer", "-fno-pie", "-no-pie",
                                    str(work / "quantum.cpp"), "-o", str(binary)], check=True, timeout=45)
                    result = subprocess.run([str(binary)], capture_output=True, text=True, timeout=20,
                                            env={**os.environ, "ASAN_OPTIONS": "detect_leaks=0:halt_on_error=1",
                                                 "UBSAN_OPTIONS": "halt_on_error=1"})
                    if label == "production":
                        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                        self.assertIn("tick_ns=4000000 sleeping=1 dispatch_ns=4000000", result.stdout)
                    else:
                        self.assertNotEqual(result.returncode, 0)
                        self.assertIn("elapsed == 4000000", result.stderr)


if __name__ == "__main__":
    unittest.main()
