# SPDX-License-Identifier: Apache-2.0
"""Exercise the production network readiness wait with delayed single-CPU dispatch."""
from pathlib import Path
import os
import subprocess
import tempfile
import unittest
from test_file_io_scope import function

ROOT = Path(__file__).resolve().parents[1]


class SocketReadinessTests(unittest.TestCase):
    def test_deadline_sleep_ready_and_network_worker_progress(self):
        source = (ROOT / "OpenXJ380/kmod/netserver/netserver.cpp").read_text()
        helper = function(source, "static bool xj380_wait_network_ready()")
        provider = function(source, "static int xj380_provider_create(")
        self.assertIn("if (!xj380_wait_network_ready()) return -ENETDOWN;", provider)
        self.assertNotIn("delay_ms_hp", provider)
        with tempfile.TemporaryDirectory(prefix="xj380-socket-ready-") as temporary:
            work = Path(temporary)
            (work / "production.inc").write_text(helper)
            harness = ROOT / "tests/socket_readiness_harness.cpp"
            binary = work / "ready"
            subprocess.run(["clang++", "-std=c++17", "-Wall", "-Wextra", "-Werror", "-O1", "-g",
                            "-fsanitize=address,undefined", "-fno-omit-frame-pointer", "-I", str(work),
                            str(harness), "-o", str(binary)], check=True)
            subprocess.run([str(binary)], check=True, timeout=15,
                           env={**os.environ, "ASAN_OPTIONS": "detect_leaks=0:abort_on_error=1",
                                "UBSAN_OPTIONS": "halt_on_error=1"})


if __name__ == "__main__":
    unittest.main()
