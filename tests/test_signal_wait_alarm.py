# SPDX-License-Identifier: Apache-2.0
"""Exercise alarm, sigsuspend and process-group sends through production code."""
from pathlib import Path
import subprocess
import tempfile
import unittest
from test_elf_loader import function
from ninja_compile import compile_with_ninja

ROOT = Path(__file__).resolve().parents[1]


class SignalWaitAlarmTests(unittest.TestCase):
    def test_standalone_probe_on_host_linux(self):
        with tempfile.TemporaryDirectory(prefix="xj380-linux-signal-wait-") as temporary:
            binary = Path(temporary) / "probe"
            compile_with_ninja(Path(temporary), ["clang", "-std=gnu11", "-O2", "-Wall", "-Wextra", "-Werror",
                                                str(ROOT / "tests/linux_signal_wait_probe.c"), "-o", str(binary)])
            result = subprocess.run([str(binary)], check=True, capture_output=True, text=True, timeout=10)
            self.assertIn("phase=mask-restored result=PASS", result.stdout)
            self.assertIn("phase=fork-no-alarm result=PASS", result.stdout)
            self.assertIn("phase=exec-keeps-alarm result=PASS", result.stdout)
            self.assertTrue(result.stdout.endswith("[xj380-signal-wait] PASS\n"))

    def test_wait_masks_alarm_expiry_and_process_groups(self):
        calls = (ROOT / "OpenXJ380/kernel/syscall/sys.cpp").read_text()
        signals = (ROOT / "OpenXJ380/kernel/syscall/signal.cpp").read_text()
        pieces = [function(signals, marker) for marker in (
            "bool signals_pending_quick(", "int signal_setmask(", "void signal_finish_wait(",
            "static int signal_send_process_in_view(", "int signal_send_process(", "int signal_kill(")]
        pieces += [function(calls, marker) for marker in (
            "static uint64_t alarm_deadline(", "static bool alarm_timeval_ns(",
            "static timeval alarm_ns_timeval(", "static LinuxItimerval alarm_snapshot(",
            "void syscall_alarm_tick(", "sys_(alarm,", "sys_(getitimer,", "sys_(setitimer,",
            "sys_(rt_sigsuspend,", "sys_(kill,")]
        with tempfile.TemporaryDirectory(prefix="xj380-signal-wait-") as temporary:
            work = Path(temporary)
            (work / "production.inc").write_text("\n\n".join(pieces))
            binary = work / "signal-wait"
            compile_with_ninja(work, ["clang++", "-std=c++17", "-O1", "-g", "-Wall", "-Wextra", "-Werror",
                                     "-pthread", "-fsanitize=address,undefined", "-fno-omit-frame-pointer",
                                     "-I", str(work), str(ROOT / "tests/signal_wait_alarm_harness.cpp"),
                                     "-o", str(binary)])
            subprocess.run([str(binary)], check=True, timeout=20)


if __name__ == "__main__":
    unittest.main()
