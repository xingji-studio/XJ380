# SPDX-License-Identifier: Apache-2.0
"""Exercise the prepared XBPS timeout's real timer_create ENOSYS fallback.

This checks user-space fallback on the host. Kernel alarm/signal behavior is
covered separately by test_signal_wait_alarm; neither substitutes for a boot.
"""
import os
from pathlib import Path
import platform
import signal
import subprocess
import tempfile
import time
import unittest

from ninja_compile import compile_with_ninja


ROOT = Path(__file__).resolve().parents[1]


@unittest.skipUnless(platform.system() == "Linux" and platform.machine() == "x86_64",
                     "requires Linux x86-64 seccomp")
class TimeoutFallbackTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        root = ROOT / "Bf/xbps-root"
        loader = root / "usr/lib/ld-linux-x86-64.so.2"
        program = root / "usr/bin/timeout"
        if not loader.is_file() or not program.is_file():
            raise unittest.SkipTest("requires the prepared XBPS timeout and loader")
        cls.command = [str(loader), "--library-path", str(root / "usr/lib"), str(program)]
        cls.temporary = tempfile.TemporaryDirectory(prefix="xj380-timeout-fallback-")
        cls.addClassCleanup(cls.temporary.cleanup)
        work = Path(cls.temporary.name)
        cls.fixture = work / "timer-enosys"
        compile_with_ninja(work, [os.environ.get("CC", "clang"), "-std=gnu11", "-O2",
                                 "-Wall", "-Wextra", "-Werror", str(ROOT / "tests/linux_timer_enosys.c"),
                                 "-o", str(cls.fixture)])

    def run_timeout(self, arguments, child):
        command = [str(self.fixture), "--deny", *self.command, *arguments, str(self.fixture), child]
        started = time.monotonic()
        process = subprocess.Popen(command, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
                                   start_new_session=True)
        try:
            output, error = process.communicate(timeout=8)
        except BaseException:
            # All descendants belong to this test's newly created session.
            # Kill the group on failure so a broken timeout cannot leak a waiter.
            try:
                os.killpg(process.pid, signal.SIGKILL)
            except ProcessLookupError:
                pass
            process.communicate()
            raise
        self.assertIn("[timer-enosys] timer_create=ENOSYS", output, output + error)
        self.assertEqual(error, "", output + error)
        if child != "--exit":
            self.assertIn("[timer-enosys] child-ready", output)
        return process.returncode, time.monotonic() - started

    def test_normal_exit_preserves_status(self):
        status, _ = self.run_timeout(["-k", "2s", "10s"], "--exit")
        self.assertEqual(status, 7)

    def test_enosys_fallback_expires_and_rounds_subsecond_duration(self):
        status, elapsed = self.run_timeout(["-k", "0.1s", "0.1s"], "--wait")
        self.assertEqual(status, 124)
        self.assertGreaterEqual(elapsed, 0.9, "alarm fallback rounds the deadline up to a whole second")

    def test_ignored_term_escalates_to_kill(self):
        status, elapsed = self.run_timeout(["-k", "0.1s", "0.1s"], "--ignore-term")
        self.assertEqual(status, -signal.SIGKILL)
        self.assertGreaterEqual(elapsed, 1.8, "both alarm deadlines round up")

    def test_preserve_status_reports_term_instead_of_timeout(self):
        status, _ = self.run_timeout(["--preserve-status", "0.1s"], "--wait")
        self.assertEqual(status, 128 + signal.SIGTERM)


if __name__ == "__main__":
    unittest.main()
