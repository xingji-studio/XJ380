# SPDX-License-Identifier: Apache-2.0
"""Validate production Linux XSAVE signal frames, including hostile headers."""
from pathlib import Path
import os
import subprocess
import tempfile
import unittest
from ninja_compile import compile_with_ninja

ROOT = Path(__file__).resolve().parents[1]

HARNESS = r'''
#include <cpu/fpu_signal.h>
#include <cassert>
#include <cstring>

template<class T> void put(unsigned char *p, T value) { memcpy(p, &value, sizeof(value)); }
int main()
{
    for (unsigned mask : {0U, 3U, 7U})
    {
        fpu_xsave_mask = mask;
        fpu_context_t before, after;
        initialize_fpu_context(&before);
        for (unsigned i = 0; i < 256; ++i)
        {
            before.fxsave_area[160 + i] = i * 7 + 13;
            before.fxsave_area[576 + i] = i * 11 + 29;
        }
        put<uint64_t>(before.fxsave_area + 512, mask);
        // Reserved bytes must never expose a previous stack/TCB occupant.
        memset(before.fxsave_area + 416, 0xab, 96);
        unsigned char frame[FPU_SIGNAL_MAX_BYTES], bad[FPU_SIGNAL_MAX_BYTES];
        unsigned bytes = export_fpu_signal(frame, &before);
        assert(bytes == (mask == 7 ? 836U : mask == 3 ? 580U : 512U));
        assert(fpu_signal_frame_size(frame) == bytes);
        for (unsigned i = 416; i < 464; ++i) assert(!frame[i]);
        assert(import_fpu_signal(&after, frame, bytes));
        assert(!memcmp(before.fxsave_area + 160, after.fxsave_area + 160, 256));
        if (mask & 4) assert(!memcmp(before.fxsave_area + 576, after.fxsave_area + 576, 256));
        assert(!import_fpu_signal(&after, frame, 511));
        if (mask)
        {
            memcpy(bad, frame, bytes); bad[bytes - 1] ^= 1;
            assert(!import_fpu_signal(&after, bad, bytes));
            // Unsupported xfeatures, compact format and every reserved header byte.
            memcpy(bad, frame, bytes); put<uint64_t>(bad + 472, 0x20007);
            assert(!fpu_signal_frame_size(bad));
            memcpy(bad, frame, bytes); put<uint64_t>(bad + 512, 0x80000000);
            assert(!import_fpu_signal(&after, bad, bytes));
            for (unsigned i = 520; i < 576; ++i)
            {
                memcpy(bad, frame, bytes); bad[i] = 1;
                assert(!import_fpu_signal(&after, bad, bytes));
            }
            memcpy(bad, frame, bytes); put<uint32_t>(bad + 480, 0xffffffff);
            assert(!fpu_signal_frame_size(bad));
            memcpy(bad, frame, bytes); put<uint32_t>(bad + 468, 0xffffffff);
            assert(!fpu_signal_frame_size(bad));
            // Legacy handlers may remove the extension: upper YMM must reset.
            memcpy(bad, frame, 512); put<uint32_t>(bad + 464, 0);
            assert(import_fpu_signal(&after, bad, 512));
            for (unsigned i = 576; i < 832; ++i) assert(!after.fxsave_area[i]);
        }
    }
}
'''


class FpuSignalTests(unittest.TestCase):
    def test_export_import_and_invalid_xstate(self):
        with tempfile.TemporaryDirectory(prefix="xj380-fpu-signal-") as temporary:
            work = Path(temporary)
            (work / "krlibc.h").write_text("#include <cstring>\n")
            (work / "harness.cpp").write_text("#include <initializer_list>\n" + HARNESS)
            binary = work / "test"
            compile_with_ninja(work, ["clang++", "-std=c++17", "-Wall", "-Wextra", "-Werror", "-O1", "-g",
                            "-fsanitize=address,undefined", "-I", str(work),
                            "-I", str(ROOT / "OpenXJ380/include"), str(work / "harness.cpp"),
                            str(ROOT / "OpenXJ380/kernel/cpu/fpu.cpp"),
                            str(ROOT / "OpenXJ380/kernel/cpu/fpu_signal.cpp"),
                            str(ROOT / "OpenXJ380/kernel/cpu/fpu_state.S"), "-o", str(binary)])
            subprocess.run([str(binary)], check=True, env={**os.environ,
                "ASAN_OPTIONS": os.environ.get("XJ380_HARNESS_ASAN_OPTIONS", "detect_leaks=1:halt_on_error=1"),
                "UBSAN_OPTIONS": "halt_on_error=1"})


if __name__ == "__main__":
    unittest.main()
