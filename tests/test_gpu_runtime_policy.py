"""Execute Intel startup policy against independently failing renderer/display callbacks."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

from test_gpu_present_damage import function

ROOT = Path(__file__).resolve().parents[1]


class GpuRuntimePolicyTests(unittest.TestCase):
    def test_partial_capability_admission_and_failure_ownership(self):
        compiler = shutil.which("g++")
        if not compiler:
            self.skipTest("A host C++ compiler is required")
        source = (ROOT / "kmod/graphics/gpu/runtime.cpp").read_text()
        policy = function(source, "struct IntelStartup") + ";\n"
        policy += function(source, "template <class Backend>")
        with tempfile.TemporaryDirectory(prefix="xj380-gpu-admission-") as folder:
            work = Path(folder)
            (work / "policy.inc").write_text(policy)
            (work / "policy.cpp").write_text('''#include <cassert>
#include <vector>
#include <graphics/gpu_platform.h>
static void write_serial_fmt(const char *, ...) {}
static void write_serial_string(const char *) {}
#include "policy.inc"
struct Backend
{
    G2DStatus init, configure, driver, display;
    std::vector<int> calls;
    G2DStatus initialize(const GpuPciDevice &) { calls.push_back(1); return init; }
    G2DStatus configure_display(const G2DSurfaceDesc &, uint64_t) { calls.push_back(2); return configure; }
    G2DStatus install() { calls.push_back(3); return driver; }
    G2DStatus install_display() { calls.push_back(4); return display; }
};
int main()
{
    const G2DStatus statuses[]{G2D_OK, G2D_UNSUPPORTED, G2D_BUSY, G2D_DEVICE_LOST, G2D_NO_MEMORY, G2D_TIMED_OUT};
    for (const char *name : {"skylake-initialize", "haswell-initialize"})
        for (const auto init : statuses)
            for (const auto configure : statuses)
                for (const auto driver : statuses)
                    for (const auto display : statuses)
                    {
                        Backend backend{init, configure, driver, display, {}};
                        const auto result = initialize_intel_output(backend, {}, {}, 0, name);
                        std::vector<int> expected{1};
                        G2DStatus status = init;
                        bool registered = false, firmware = false;
                        if (init == G2D_OK)
                        {
                            expected.push_back(2);
                            status = configure;
                            if (configure == G2D_OK || configure == G2D_UNSUPPORTED)
                            {
                                firmware = configure == G2D_UNSUPPORTED;
                                expected.push_back(3);
                                status = driver;
                                registered = driver == G2D_OK;
                                if (registered && !firmware)
                                {
                                    expected.push_back(4);
                                    status = display;
                                }
                            }
                        }
                        assert(backend.calls == expected && result.status == status);
                        assert(result.registered == registered && result.firmware_display == firmware);
                    }
}
''')
            binary = work / "policy"
            subprocess.run([
                compiler, "-std=c++17", "-O2", "-Wall", "-Wextra", "-Werror",
                "-fsanitize=address,undefined", "-fno-omit-frame-pointer", "-fno-pie", "-no-pie",
                "-I", str(work), "-idirafter", str(ROOT / "include"), str(work / "policy.cpp"),
                "-o", str(binary),
            ], check=True, timeout=60)
            subprocess.run([binary], check=True, timeout=30, env={
                **os.environ, "ASAN_OPTIONS": "detect_leaks=1", "UBSAN_OPTIONS": "halt_on_error=1"})


if __name__ == "__main__":
    unittest.main()
