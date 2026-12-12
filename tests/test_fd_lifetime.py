# SPDX-License-Identifier: Apache-2.0
"""Production FD operation references, retirement and ordinary IO close races."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest
ROOT = Path(__file__).resolve().parents[1]

class FdLifetimeTests(unittest.TestCase):
    def test_concurrent_close_reuse_task_cleanup_and_io(self):
        source = (ROOT / 'OpenXJ380/kernel/syscall/sys.cpp').read_text()
        def function(marker):
            start = source.index(marker)
            first = source.index('{', start)
            depth, end = 1, first + 1
            while depth:
                depth += (source[end] == '{') - (source[end] == '}')
                end += 1
            return source[start:end]
        markers = ['sys_(close,', 'sys_(close_range,', 'static int duplicate_descriptor(',
                   'sys_(dup2,', 'sys_(dup3,', 'sys_(dup,', 'static int fd_dup_from(', 'sys_(fcntl,',
                   'static bool wait4_pid_matches(',
                   'static bool wait4_has_child(', 'static pcb_t wait4_find_zombie_child(',
                   'static uint64_t wait4_reap_child(', 'sys_(write,', 'static uint64_t read_from_handle(', 'sys_(read,', 'sys_(writev,',
                   'sys_(readv,', 'sys_(fstat,', 'sys_(pread,', 'sys_(pwrite,', 'sys_(ftruncate,',
                   'static uint64_t sync_open_file(', 'sys_(fsync,', 'sys_(pipe2,', 'static bool add_u64_i64(',
                   'sys_(lseek,', 'sys_(flock,', 'sys_(fadvise64,', 'sys_(copy_file_range,',
                   'sys_(sendfile,', 'sys_(fstatfs,']
        strip = lambda code: '\n'.join(line for line in code.splitlines() if not line.startswith('#include'))
        with tempfile.TemporaryDirectory(prefix='xj380-fd-lifetime-') as directory:
            work = Path(directory)
            types = (ROOT/'OpenXJ380/include/fs/vfs/vfs.h').read_text()
            start = types.index('enum {\n    file_none')
            (work/'fd_types.inc').write_text(types[start:types.index('};', start)+2])
            (work/'fd_api.inc').write_text(strip((ROOT/'OpenXJ380/include/syscall/fd_lifetime.h').read_text()))
            (work/'fd_production.inc').write_text(strip((ROOT/'OpenXJ380/kernel/syscall/fd_lifetime.cpp').read_text()))
            provider_headers = ('include/task/exit_status.h', 'include/graphics/render_file.h')
            dependencies = [strip((ROOT / 'OpenXJ380' / path).read_text()) for path in provider_headers]
            (work/'fd_handlers.inc').write_text('\n'.join(dependencies + [function(marker) for marker in markers]))
            source = (ROOT / 'OpenXJ380/kernel/task/pcb.cpp').read_text()
            cleanup = ['static bool fd_table_unref(pcb_t pcb)\n{', 'static void close_process_file_table(pcb_t pcb)\n{',
                       'static bool process_current_on_cpu(', 'static void abandon_quiesced_block_access(',
                       'void reap_quiesced_file_descriptors()',
                       'static int claim_process_collection(', 'static lock_node *detach_process_entry(',
                       'static bool detach_process_child(', 'void process_complete_wait(',
                       'static bool wait_owner_quiescent(', 'static void release_wait_claims(',
                       'void process_release_wait_claims(', 'void process_reap_wait_claims(']
            (work/'fd_cleanup.inc').write_text('\n'.join(function(marker) for marker in cleanup))
            binary = work/'fd'
            subprocess.run(['clang++','-std=c++17','-Wall','-Wextra','-Werror','-O1','-g','-pthread',
                            '-fsanitize=address,undefined','-fno-omit-frame-pointer','-I',str(work),
                            str(ROOT/'tests/fd_lifetime_harness.cpp'),'-o',str(binary)],check=True)
            subprocess.run([str(binary)],check=True,timeout=30,
                           env={**os.environ,'ASAN_OPTIONS':'detect_leaks=0:abort_on_error=1',
                                'UBSAN_OPTIONS':'halt_on_error=1'})
if __name__ == '__main__': unittest.main()
