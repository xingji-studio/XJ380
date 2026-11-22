"""Compare native polling against v12 under explicit independent device latency.

This is a command/pixel and scheduling model, not a measurement of Intel silicon.
The control changes only the old callback polling and initial-probe policy.
"""
from pathlib import Path
import json
import os
import re
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
V12_POLL = 'G2DStatus SkylakeBackend::poll(void *context, G2DDriverFence ticket)\n{\n    auto      &self = *static_cast<SkylakeBackend *>(context);\n    const auto same = [](G2DDriverFence a, G2DDriverFence b) {\n        return a.sequence && a.sequence == b.sequence && a.device_generation == b.device_generation;\n    };\n    if (same(ticket, self.completed_)) return G2D_OK;\n    if (!same(ticket, self.pending_)) return G2D_INVALID;\n    if (self.group_error_ != G2D_OK) return self.group_error_;\n    const G2DStatus result = self.poll_device(self.group_count_ ? self.group_ticket_ : ticket);\n    if (result != G2D_OK) return result;\n    if (self.group_count_ && ++self.group_next_ < self.group_count_)\n    {\n        const auto next = self.submit_group();\n        if (next == G2D_OK || next == G2D_PENDING) return G2D_PENDING;\n        self.group_error_ = next;\n        return next;\n    }\n    self.completed_ = self.pending_;\n    self.pending_   = {};\n    self.clear_groups();\n    return G2D_OK;\n}\n'


def function_bounds(source, signature):
    start = source.index(signature)
    opening = source.index("{", start)
    depth, end = 1, opening + 1
    while depth:
        depth += (source[end] == "{") - (source[end] == "}")
        end += 1
    return start, end


class IntelPollTests(unittest.TestCase):
    def test_independent_completion_tick_control_pixels_and_bounds(self):
        compiler = shutil.which("g++")
        if not compiler:
            self.skipTest("A host C++ compiler is required")
        source = (ROOT / "kmod/graphics/gpu/intel_skylake_backend.cpp").read_text()
        start, end = function_bounds(source, "G2DStatus SkylakeBackend::poll(void *context")
        control = source[:start] + V12_POLL + source[end:]
        first = control.index("        const auto progress = poll(this, ticket);")
        last = control.index("        return progress;", first) + len("        return progress;")
        control = control[:first] + "        return result;" + control[last:]
        reports = {}
        with tempfile.TemporaryDirectory(prefix="xj380-intel-poll-") as directory:
            work = Path(directory)
            for label, text in (("v12", control), ("current", source)):
                backend = work / (label + ".cpp")
                backend.write_text(text)
                binary = work / label
                subprocess.run([
                    compiler, "-std=c++17", "-O2", "-g", "-Wall", "-Wextra", "-Werror", "-fno-builtin",
                    "-fsanitize=address,undefined", "-fno-omit-frame-pointer", "-fno-pie", "-no-pie",
                    "-I", str(ROOT / "kmod/graphics/gpu"),
                    "-idirafter", str(ROOT / "include"), "-idirafter", str(ROOT / "OpenXJ380/include"),
                    str(ROOT / "tests/intel_skylake_device_harness.cpp"), str(backend),
                    *(str(ROOT / "kmod/graphics/gpu" / name) for name in (
                        "intel_skylake_device.cpp", "intel_skylake_ring.cpp", "intel_skylake_display.cpp",
                        "intel_skylake_cursor.cpp", "intel_memory.cpp", "intel_skylake_compute.cpp",
                        "intel_skylake_render.cpp", "managed_compositor.cpp", "intel_command.cpp")),
                    str(ROOT / "tests/graphics_perf_disabled.cpp"),
                    *(str(ROOT / "kernel/graphics2d" / name) for name in (
                        "surface.cpp", "cpu.cpp", "driver.cpp", "execution.cpp")),
                    "-Wl,--wrap=g2d_register_driver3", "-Wl,--wrap=g2d_register_display", "-o", str(binary),
                ], check=True, timeout=90)
                result = subprocess.run([binary, "--poll-model"], check=True, timeout=60, capture_output=True,
                                        text=True, env={**os.environ, "ASAN_OPTIONS": "detect_leaks=1",
                                                        "UBSAN_OPTIONS": "halt_on_error=1"})
                rows = {}
                for line in result.stdout.splitlines():
                    if line.startswith("POLL_MODEL "):
                        row = {key: int(value) for key, value in re.findall(r"(\w+)=(\d+)", line)}
                        self.assertEqual(row["exact"], 1)
                        rows[row["latency_ns"]] = row
                self.assertEqual(set(rows), {1000, 50000, 150000, 500000, 2000000})
                self.assertIn("POLL_CLOCK backwards=0 bounded=1 no_sleep=1 PASS", result.stdout)
                self.assertIn("POLL_CLOCK backwards=1 bounded=1 no_sleep=1 PASS", result.stdout)
                reports[label] = rows
        old, new = reports["v12"], reports["current"]
        self.assertEqual(new[1000]["submit_done"], 1)
        self.assertEqual(new[1000]["waits"], 0)
        self.assertEqual(old[1000]["submit_done"], 0)
        self.assertGreater(old[50000]["elapsed_ns"], 100000000)  # Timer bubbles reproduced by the v12 control.
        self.assertLess(new[50000]["elapsed_ns"], old[50000]["elapsed_ns"] * .6)
        self.assertLess(new[50000]["waits"], old[50000]["waits"] / 2)
        for latency in new:
            self.assertLessEqual(new[latency]["elapsed_ns"], old[latency]["elapsed_ns"] * 1.12)
        print("POLL_COMPARE " + json.dumps(reports, sort_keys=True), flush=True)


if __name__ == "__main__":
    unittest.main()
