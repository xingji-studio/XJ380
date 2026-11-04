"""Animation completion shares the kernel's ordered, nonblocking message queue."""
import os
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


class AnimationNotificationTests(unittest.TestCase):
    def test_channel_identity_and_completion_queue_boundary(self):
        source = (ROOT / 'graphics/animation/notification.cpp').read_text()
        source = '\n'.join(line for line in source.splitlines() if not line.startswith('#include'))
        harness = r'''
#include <cassert>
#include <cerrno>
#include <cstdint>
using MsgPrcor = void (*)(uint64_t, uint64_t, uint64_t);
struct Task {};
using tcb_t = Task *;
struct WINDOWLS { MsgPrcor WinMPf; tcb_t w_task; };
struct MessageInfoFormat { MsgPrcor WinMpf; uint64_t msg_type, lData, hData; };
constexpr uint64_t MSG_ANIMATION = 0x44;
static bool channel_valid;
static int post_error;
static unsigned posts;
static tcb_t expected_task;
static MessageInfoFormat last;
static uint64_t expected_inode;
static bool message_window_channel_valid(tcb_t task, uint64_t *inode)
{
    assert(task == expected_task);
    if (channel_valid) *inode = 41;
    return channel_valid;
}
static int message_post_window(tcb_t task, const MessageInfoFormat &message, uint64_t inode)
{
    assert(task == expected_task && inode == expected_inode);
    ++posts;
    last = message;
    return post_error;
}
static void callback(uint64_t, uint64_t, uint64_t) {}
''' + source + r'''
int main()
{
    Task task;
    expected_task = &task;
    WINDOWLS window{callback, &task};
    uint64_t inode = 17;
    assert(!animation_notification_channel(nullptr, &inode));
    assert(!animation_notification_channel(&window, nullptr));
    assert(!animation_notification_channel(&window, &inode) && inode == 17);
    channel_valid = true;
    assert(animation_notification_channel(&window, &inode) && inode == 41);
    expected_inode = 41;
    assert(animation_try_notify(&window, 0x123456789ULL, 0x987654321ULL, inode));
    assert(posts == 1 && last.WinMpf == callback && last.msg_type == MSG_ANIMATION);
    assert(last.hData == 0x123456789ULL && last.lData == 0x987654321ULL);
    // Capacity failure leaves the completion pending for a later tick; stale
    // channel failure never changes the saved original pipe identity.
    for (int error : {-EAGAIN, -ENOBUFS, -EBADF, -EPIPE})
    {
        post_error = error;
        assert(!animation_try_notify(&window, 5, 6, inode));
    }
    window.WinMPf = nullptr;
    unsigned before = posts;
    assert(!animation_try_notify(&window, 1, 2, inode) && posts == before);
}
'''
        with tempfile.TemporaryDirectory(prefix='xj380-animation-notify-') as directory:
            path = Path(directory)
            (path / 'test.cpp').write_text(harness.replace('#include <cstdint>', '#include <cstdint>\n#include <initializer_list>'))
            binary = path / 'test'
            subprocess.run(['clang++', '-std=c++17', '-Wall', '-Wextra', '-Werror',
                            '-fsanitize=address,undefined', str(path / 'test.cpp'), '-o', str(binary)], check=True)
            subprocess.run([str(binary)], check=True, timeout=10,
                           env={**os.environ, 'ASAN_OPTIONS': 'detect_leaks=0:abort_on_error=1',
                                'UBSAN_OPTIONS': 'halt_on_error=1'})


if __name__ == '__main__':
    unittest.main()
