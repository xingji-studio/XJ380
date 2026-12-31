# SPDX-License-Identifier: Apache-2.0
"""Production RNG with controlled CPUID, instruction, clock and task boundaries."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

from test_block_access import function


ROOT = Path(__file__).resolve().parents[1]


class RngTests(unittest.TestCase):
    def test_efi_rng_and_tpm_transport(self):
        with tempfile.TemporaryDirectory(prefix="xj380-firmware-rng-") as directory:
            binary = Path(directory) / "firmware"
            subprocess.run(["clang", "-std=c11", "-Wall", "-Wextra", "-Werror", "-O1",
                            "-fsanitize=address,undefined", str(ROOT / "tests/firmware_entropy_harness.c"),
                            "-o", str(binary)], check=True)
            subprocess.run([str(binary)], check=True, timeout=10,
                           env=dict(os.environ, ASAN_OPTIONS="detect_leaks=0", UBSAN_OPTIONS="halt_on_error=1"))

    def test_jitter_rejects_frozen_timer(self):
        # Compile the actual collector with the same flags, replacing only RDTSC.
        provider = ROOT / "OpenXJ380"
        port = provider / "kernel/jent"
        library = provider / "third_party/jitterentropy"
        with tempfile.TemporaryDirectory(prefix="xj380-jitter-") as directory:
            work = Path(directory)
            header = (port / "jitterentropy-base-user.h").read_text()
            signature = "static inline void jent_get_nstime("
            (work / "jitterentropy-base-user.h").write_text(header.replace(
                function(header, signature), signature + "uint64_t *out) { *out = 12345; }"))
            (work / "check.c").write_text("""
#include <stdint.h>
int rng_collect_jitter(unsigned char *, size_t);
int main(void)
{
    unsigned char output[44];
    return rng_collect_jitter(output, sizeof(output)) == 0;
}
""")
            sources = [library / "src" / f"jitterentropy-{name}.c"
                       for name in ("base", "gcd", "health", "noise", "sha3", "timer")]
            subprocess.run(["clang", "-std=c11", "-O0", "-nostdinc", "-ffreestanding", "-fno-builtin",
                            "-I", work, "-I", provider / "include", "-I", library, "-fsanitize=address,undefined",
                            work / "check.c", port / "collect.c", *sources, "-o", work / "check"], check=True)
            subprocess.run([work / "check"], check=True, timeout=10,
                           env=dict(os.environ, ASAN_OPTIONS="detect_leaks=0", UBSAN_OPTIONS="halt_on_error=1"))

    def test_cpuid_hardware_failures_and_public_identifier_fallback(self):
        if not shutil.which("clang++"):
            self.skipTest("clang++ is required")
        with tempfile.TemporaryDirectory(prefix="xj380-rng-") as temporary:
            work = Path(temporary)
            source = (ROOT / "OpenXJ380/kernel/rng.cpp").read_text()
            # Replace only actual machine instructions. CPUID admission,
            # bounded retries, full-buffer wiping and all software RNG code
            # remain the production implementation.
            for signature, replacement in (
                ("static bool try_rdseed64(",
                 "static bool try_rdseed64(uint64_t *value) { return host_rdseed(value); }"),
                ("static bool try_rdrand64(",
                 "static bool try_rdrand64(uint64_t *value) { return host_rdrand(value); }"),
                ("static uint64_t read_identifier_tsc(",
                 "static uint64_t read_identifier_tsc() { return host_tsc(); }"),
            ):
                source = source.replace(function(source, signature), replacement)
            (work / "rng_production.inc").write_text(source)
            shutil.copyfile(ROOT / "OpenXJ380/include/rng.h", work / "rng.h")
            self.assertEqual((ROOT / "include/rng.h").read_bytes(), (work / "rng.h").read_bytes())
            (work / "efi").mkdir()
            shutil.copyfile(ROOT / "OpenXJ380/include/efi/boot_entropy.h", work / "efi/boot_entropy.h")
            (work / "mutex.h").write_text("""#pragma once
#include <mutex>
struct mutex_t { spin_t lock; int state; void *owner, *wait; unsigned depth; bool rec; };
#define MUTEX_UNLOCKED 0
inline int mutex_trylock_recoverable(mutex_t *m, bool *) { return m->lock.value.try_lock() ? 0 : -1; }
inline void mutex_unlock(mutex_t *m) { m->lock.value.unlock(); }
inline void mutex_abort_for_process(mutex_t *, process_control_block *) {}
""")
            (work / "virtio").mkdir()
            shutil.copyfile(ROOT / "OpenXJ380/include/virtio/rng.h", work / "virtio/rng.h")
            (work / "dlinker.h").write_text("#pragma once\n#define EXPORT_SYMBOL(name)\n")
            (work / "cpu").mkdir()
            (work / "cpu/lock.h").write_text("""#pragma once
#include <mutex>
extern thread_local unsigned host_lock_depth;
struct spin_t { std::mutex value; };
#define SPIN_INIT {}
inline void spin_lock(spin_t *lock) { lock->value.lock(); ++host_lock_depth; }
inline void spin_unlock(spin_t *lock) { --host_lock_depth; lock->value.unlock(); }
""")
            (work / "krlibc.h").write_text("#pragma once\n#include <cstdint>\n#include <cstring>\n")
            (work / "proto.hpp").write_text("""#pragma once
#include <cstdint>
uint64_t nanoTime();
void write_serial_fmt(const char *, ...);
void asm_cpuid(uint32_t, uint32_t, uint32_t *, uint32_t *, uint32_t *, uint32_t *);
""")
            (work / "rtc.h").write_text("#pragma once\n#include <cstdint>\nuint64_t realtime_ns();\n")
            (work / "task").mkdir()
            (work / "task/scheduler.h").write_text(
                "#pragma once\nbool scheduler_is_enabled();\nbool are_interrupts_enabled();\n")
            (work / "task/pcb.h").write_text("#pragma once\nvoid *get_current_task();\n")
            binary = work / "rng"
            result = subprocess.run([
                "clang++", "-std=c++17", "-Wall", "-Wextra", "-Werror", "-O1", "-g",
                "-fsanitize=address,undefined", "-fno-omit-frame-pointer", "-pthread", "-I", str(work),
                str(ROOT / "tests/rng_harness.cpp"), "-o", str(binary),
            ], capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            environment = dict(os.environ, ASAN_OPTIONS="detect_leaks=0:abort_on_error=1",
                               UBSAN_OPTIONS="halt_on_error=1:print_stacktrace=1")
            result = subprocess.run([str(binary)], env=environment, capture_output=True, text=True, timeout=30)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertIn("CPUID, source priority, secure readiness, reseed and identifier fallback passed", result.stdout)
            print(result.stdout, end="", flush=True)


if __name__ == "__main__":
    unittest.main()
