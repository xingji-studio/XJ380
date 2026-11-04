"""Exercise production GUI queues, descriptor tickets and atomic pipe writes."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


def function(source, marker):
    start = source.index(marker)
    end = source.index('{', start) + 1
    depth = 1
    while depth:
        depth += (source[end] == '{') - (source[end] == '}')
        end += 1
    return source[start:end]


class MessageQueueTests(unittest.TestCase):
    def test_full_pipe_fifo_fairness_close_reuse_and_producer_exit(self):
        strip = lambda text: '\n'.join(line for line in text.splitlines() if not line.startswith('#include'))
        message = (ROOT / 'OpenXJ380/kernel/syscall/message.cpp').read_text()
        pipe = (ROOT / 'OpenXJ380/driver/fs/vfs/pipefs.cpp').read_text()
        with tempfile.TemporaryDirectory(prefix='xj380-message-queue-') as directory:
            work = Path(directory)
            (work / 'fd_api.inc').write_text(strip((ROOT / 'OpenXJ380/include/syscall/fd_lifetime.h').read_text()))
            (work / 'fd.inc').write_text(strip((ROOT / 'OpenXJ380/kernel/syscall/fd_lifetime.cpp').read_text()))
            (work / 'pipe_api.inc').write_text(strip((ROOT / 'OpenXJ380/include/pipe.h').read_text()))
            wake = pipe[pipe.index('// A detached wake list'):pipe.index('void pipefs_open(')]
            (work / 'pipe.inc').write_text(wake + '\n' + '\n'.join(function(pipe, name) for name in (
                'size_t pipefs_read(', 'size_t pipe_write_inner(', 'bool pipefs_close(')))
            (work / 'message.inc').write_text(message[message.index('namespace {'):message.index('static bool notify_pipe_write_handle_valid(')])
            binary = work / 'messages'
            subprocess.run(['clang++', '-std=c++17', '-Wall', '-Wextra', '-Werror', '-O1', '-g', '-pthread',
                            '-fsanitize=address,undefined', '-fno-omit-frame-pointer', '-I', str(work),
                            str(ROOT / 'tests/message_queue_harness.cpp'), '-o', str(binary)], check=True)
            subprocess.run([str(binary)], check=True, timeout=40,
                           env={**os.environ, 'ASAN_OPTIONS': 'detect_leaks=0:abort_on_error=1',
                                'UBSAN_OPTIONS': 'halt_on_error=1'})

    def test_all_gui_producers_share_queue_and_toast_lock_order(self):
        message = (ROOT / 'OpenXJ380/kernel/syscall/message.cpp').read_text()
        self.assertNotIn('vfs_write(', function(message, 'void do_message_unfiltered('))
        notification = (ROOT / 'graphics/animation/notification.cpp').read_text()
        self.assertIn('message_post_window(', notification)
        toast = (ROOT / 'graphics/toast.cpp').read_text()
        self.assertIn('message_post_notification(', function(toast, 'static void toast_dispatch_action('))
        self.assertIn('WindowLifetimeGuard lifetime;', function(toast, 'static bool toast_visible_desktop_ready('))
        for name in ('void toast_manager_flush(', 'bool toast_manager_handle_mouse_click(',
                     'static uint64_t toast_show_request('):
            body = function(toast, name)
            self.assertLess(body.index('toast_visible_desktop_ready()'), body.index('mutex_lock(&g_toast_lock)'))
            self.assertNotIn('toast_visible_desktop_ready()', body[body.index('mutex_lock(&g_toast_lock)'):])
        self.assertIn('sys_pipe2(pipefd, O_CLOEXEC', message)
        graphics = (ROOT / 'kmod/graphics/graphics.cpp').read_text()
        self.assertIn('sys_pipe2(pipefd, O_CLOEXEC', graphics)


if __name__ == '__main__':
    unittest.main()
