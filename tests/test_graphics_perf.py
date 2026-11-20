"""Exercise real performance collection/control without privileged locks or a GPU."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class GraphicsPerfTests(unittest.TestCase):
    def test_sessions_histograms_concurrency_and_device(self):
        compiler = shutil.which('g++')
        if not compiler:
            self.skipTest('A host C++ compiler is required')
        with tempfile.TemporaryDirectory(prefix='xj380-gfxperf-') as directory:
            work = Path(directory)
            (work / 'cpu').mkdir()
            (work / 'cpu/lock.h').write_text('''#pragma once
#include <cassert>
#include <mutex>
inline thread_local unsigned perf_spin_depth;
struct spin_t { std::mutex mutex; };
#define SPIN_INIT {}
inline void spin_lock(spin_t *lock) { assert(!perf_spin_depth); lock->mutex.lock(); ++perf_spin_depth; }
inline void spin_unlock(spin_t *lock) { assert(perf_spin_depth == 1); --perf_spin_depth; lock->mutex.unlock(); }
''')
            (work / 'device.h').write_text('''#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <cerrno>
#include <graphics/gpu_platform.h>
#define VFS_STATUS_FAILED (-1)
enum { DEVICE_STREAM };
struct device_t {
size_t (*read)(int, uint8_t *, size_t, size_t);
size_t (*write)(int, uint8_t *, size_t, size_t);
unsigned flag, type;
uint64_t size, max_size, sector_size;
char drive_name[50];
};
int regist_device(const char *, device_t);
''')
            binary = work / 'perf'
            subprocess.run([
                compiler, '-std=c++17', '-O2', '-g', '-Wall', '-Wextra', '-Werror', '-pthread',
                '-fsanitize=address,undefined', '-fno-omit-frame-pointer', '-fno-pie', '-no-pie',
                '-I', str(work), '-idirafter', str(ROOT / 'include'),
                str(ROOT / 'tests/graphics_perf_harness.cpp'),
                str(ROOT / 'graphics/perf.cpp'), str(ROOT / 'graphics/perf_device.cpp'), '-o', str(binary),
            ], check=True, timeout=60)
            subprocess.run([binary], check=True, timeout=30, env={
                **os.environ, 'ASAN_OPTIONS': 'detect_leaks=1', 'UBSAN_OPTIONS': 'halt_on_error=1'})


if __name__ == '__main__':
    unittest.main()
