# SPDX-License-Identifier: Apache-2.0
"""Private native FatFs ESP construction with actual FatFs and block lifetimes."""
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

from test_block_access import host_core, function

ROOT = Path(__file__).resolve().parents[1]


class InstallerEspTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        for tool in ('clang++', 'fsck.fat', 'mtype', 'mdir'):
            if not shutil.which(tool):
                raise unittest.SkipTest(tool + ' required')
        cls.work = Path(tempfile.mkdtemp(prefix='xj380-native-esp-'))
        work = cls.work
        def write(name, data):
            path = work / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(data)
        def copy(name):
            path = work / name
            path.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(ROOT / 'OpenXJ380/include' / name, path)
        for name in ['fs/fatfs/ff.h', 'fs/fatfs/ffconf.h', 'fs/fatfs/types.h', 'fs/fatfs/diskio.h',
                     'fs/fatfs/private.h', 'installer/esp.h', 'installer/fat32.h', 'installer/progress.h', 'installer/package.h', 'block_access.h', 'mutex.h']:
            copy(name)
        write('cpu/lock.h', '''#pragma once
struct spin_t { unsigned unused; };
#define SPIN_INIT spin_t{0}
void spin_lock(spin_t *); void spin_unlock(spin_t *); void test_relax();
#define cpu_relax() test_relax()
''')
        write('task/pcb.h', '''#pragma once
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cpu/lock.h>
struct process_control_block {};
using pcb_t = process_control_block *;
enum TaskStatus { CREATE, RUNNING, WAIT, DEATH, START, FUTEX, OUT, ZOMBIE };
struct thread_control_block { pcb_t parent_group = nullptr; TaskStatus status = RUNNING;
unsigned ime_storage_depth = 0; std::atomic<bool> referenced{false}; uint64_t tid = 1; };
using tcb_t = thread_control_block *;
tcb_t get_current_task();
''')
        write('task/scheduler.h', '''#pragma once
#include <task/pcb.h>
void scheduler_yield(); bool scheduler_task_referenced(tcb_t);
''')
        write('lock_queue.h', '''#pragma once
struct lock_queue {};
inline lock_queue *queue_init() { static lock_queue queue; return &queue; }
inline void queue_destroy(lock_queue *) {}
''')
        write('ff_host_memory.h', '''#pragma once
#include <cstddef>
extern "C" {
void *memset(void *, int, size_t) noexcept;
void *memcpy(void *, const void *, size_t) noexcept;
void *memmove(void *, const void *, size_t) noexcept;
int memcmp(const void *, const void *, size_t) noexcept;
size_t strlen(const char *) noexcept;
char *strcpy(char *, const char *) noexcept;
int strcmp(const char *, const char *) noexcept;
void *malloc(size_t) noexcept;
void free(void *) noexcept;
}
''')
        write('fs/vfs/vfs.h', '''#pragma once
#include <cstddef>
#include <cstdint>
struct vfs_node { unsigned type = 4, refcount = 1; uint64_t size = 0; unsigned id = 0; uint64_t generation = 0; };
using vfs_node_t = vfs_node *;
''')
        write('proto.hpp', '''#pragma once
#include <fs/vfs/vfs.h>
#include <ff_host_memory.h>
constexpr unsigned file_block = 4, IME_FILE_MOUNT = 1, IME_FILE_WRITE = 2;
constexpr size_t PAGE_SIZE = 4096;
#define PADDING_UP(n, a) (((n) + (a) - 1) / (a) * (a))
uint64_t alloc_frames(size_t); void *phys_to_virt(uint64_t);
size_t vfs_read(vfs_node_t, void *, uint64_t, size_t);
size_t vfs_write(vfs_node_t, void *, uint64_t, size_t);
int vfs_ioctl(vfs_node_t, size_t, void *);
void write_serial_fmt(const char *, ...);
''')
        write('krlibc.h', '#pragma once\n#include <proto.hpp>\n')
        for name in ['mm/heap.h', 'smp/smp.h']: write(name, '#pragma once\n')
        write('ioctl.h', '#pragma once\nconstexpr size_t IOBLKSYNC = 0x5461;\n')
        write('block_access_host.inc', host_core((ROOT / 'OpenXJ380/driver/block_access.cpp').read_text()))
        source = (ROOT / 'OpenXJ380/driver/fs/fatfs/fatfs.cpp').read_text()
        start = source.index('static mutex_t fatfs_operate_lock')
        write('fat_guard.inc', source[start:source.index('int fatfs_format_node(', start)])
        write('esp_production.inc', '#include <installer/fat32.h>\n#include <fs/fatfs/diskio.h>\n' + function(source, 'int fatfs_set_serial(unsigned drive') + '\n' + source[source.index('// Original Apache-2.0 private factory ESP session.'):])
        command = ['clang++', '-std=c++17', '-O1', '-g', '-pthread', '-fsanitize=address,undefined',
                   '-fno-omit-frame-pointer', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function',
                   '-Wno-unused-parameter', '-I', str(work)]
        objects = []
        for name in ['ff', 'ffunicode', 'ffsystem', 'diskio']:
            output = work / (name + '.o')
            cmd = command + ['-Wno-return-type', '-Wno-missing-field-initializers',
                             '-Wno-sign-compare', '-Wno-unused-variable', '-Wno-writable-strings']
            if name == 'ffsystem':
                cmd += ['-Dmalloc=esp_observe_malloc', '-Dfree=esp_observe_free']
            result = subprocess.run(cmd + ['-c', str(ROOT / 'OpenXJ380/driver/fs/fatfs' / (name + '.cpp')),
                                           '-o', str(output)], capture_output=True, text=True)
            if result.returncode:
                raise AssertionError(name + '\n' + result.stdout + result.stderr)
            objects.append(str(output))
        cls.binary = work / 'esp'
        result = subprocess.run(command + [str(ROOT / 'tests/installer_esp_harness.cpp'),
                                str(ROOT / 'OpenXJ380/kernel/installer/package.cpp'),
                                str(ROOT / 'OpenXJ380/kernel/task/mutex.cpp'), *objects,
                                '-Wl,--wrap=f_sync', '-Wl,--wrap=f_close', '-Wl,--wrap=f_closedir',
                                '-Wl,--wrap=f_mount', '-Wl,--wrap=f_write', '-Wl,--wrap=f_read',
                                '-o', str(cls.binary)], capture_output=True, text=True)
        if result.returncode:
            raise AssertionError(result.stdout + result.stderr)
        cls.environment = dict(os.environ, ASAN_OPTIONS='detect_leaks=0:abort_on_error=1',
                               UBSAN_OPTIONS='halt_on_error=1:print_stacktrace=1')
        cls.report = {'work': str(work), 'scope': 'Actual existing FatFs, native private session/diskio/allocator hooks, registry and mutex. No GPT/binding publication or boot claim.',
                      'checks': [], 'source_sha256': {str(p.relative_to(ROOT)): hashlib.sha256(p.read_bytes()).hexdigest()
                          for p in [*[ROOT/'OpenXJ380/driver/fs/fatfs'/n for n in ['ff.cpp','ffunicode.cpp','ffsystem.cpp','fatfs.cpp','diskio.cpp']],
                                    ROOT/'OpenXJ380/driver/block_access.cpp', ROOT/'OpenXJ380/kernel/task/mutex.cpp',
                                    *[ROOT/'OpenXJ380/include'/n for n in ['block_access.h','installer/esp.h','fs/fatfs/private.h','fs/fatfs/ff.h','fs/fatfs/ffconf.h']],
                                    ROOT/'tests/test_installer_esp.py', ROOT/'tests/installer_esp_harness.cpp']}}

    def scenario(self, name, *args):
        result = subprocess.run([str(self.binary), name, str(self.work), *map(str, args)],
                                capture_output=True, text=True, env=self.environment, timeout=30)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.report['checks'].append({'scenario': name, 'arguments': args, 'stdout': result.stdout.strip()})
        self.save_report()
        return result

    def save_report(self):
        self.report['final_source_sha256'] = {name: hashlib.sha256((ROOT/name).read_bytes()).hexdigest()
                                              for name in self.report['source_sha256']}
        self.report['sources_unchanged'] = self.report['source_sha256'] == self.report['final_source_sha256']
        self.report['result'] = 'PASS' if len(self.report['checks']) == 31 and 'linux' in self.report else 'PARTIAL'
        (self.work / 'results.json').write_text(json.dumps(self.report, indent=2) + '\n')

    def test_actual_native_fatfs_window_and_linux_readback(self):
        self.scenario('success')
        image = self.work / 'esp.img'
        result = subprocess.run(['fsck.fat', '-n', str(image)], capture_output=True)
        (self.work/'fsck.log').write_bytes(result.stdout + result.stderr)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        for name, path in [('loader.bin','/EFI/BOOT/BOOTX64.EFI'), ('kernel.bin','/system/kernel.krl')]:
            result = subprocess.run(['mtype','-i',str(image),'::'+path],capture_output=True)
            self.assertEqual(result.returncode,0,result.stderr)
            self.assertEqual(result.stdout,(self.work/name).read_bytes())
        result = subprocess.run(['mtype','-i',str(image),'::/EFI/XJ380/root.bin'],capture_output=True)
        self.assertEqual(result.returncode,0,result.stderr)
        self.assertEqual(result.stdout,bytes(96))
        self.report['linux'] = {'fsck_fat_exit': 0, 'payloads_exact': True, 'placeholder_exact_zero_bytes': 96,
                                'image_sha256': hashlib.sha256(image.read_bytes()).hexdigest(),
                                'loader_sha256': hashlib.sha256((self.work/'loader.bin').read_bytes()).hexdigest(),
                                'kernel_sha256': hashlib.sha256((self.work/'kernel.bin').read_bytes()).hexdigest()}
        self.save_report()
        self.scenario('reentry')

    def test_preflight_and_resource_refusals_issue_no_io(self):
        for scenario in ['plan','factory_not_ready','factory_poisoned','refusals','allocation','unknown_flush','slots','recursive_guard','postpin_death','postpin_geometry']:
            with self.subTest(scenario=scenario):self.scenario(scenario)

    def test_first_backend_error_and_short_requests_quarantine(self):
        for kind,index in [('R',1),('R',585),('W',1),('W',35),('W',601),('F',1),('F',3),('F',12)]:
            with self.subTest(kind=kind,index=index):self.scenario('io_error',kind,index)

    def test_late_fatfs_errors_never_clean_close_or_recycle(self):
        for operation in ['sync','last_sync','close','last_close','closedir','last_closedir','unmount','short_write','short_read']:
            with self.subTest(operation=operation):self.scenario('late_error',operation)

    def test_owner_death_retains_session_and_parent_before_tcb_reuse(self):
        for scenario in ['abandon_before_ticket','abandon_live_ticket']:
            with self.subTest(scenario=scenario):self.scenario(scenario)


if __name__ == '__main__':
    unittest.main()
