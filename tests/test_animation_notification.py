"""Execute the real bounded GUI notification writer with instrumented locks."""

import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]


SUPPORT = r"""
#pragma once
#include <cassert>
#include <cstdint>
#include <cstdlib>
#include <cstring>

enum TaskStatus { RUNNING, WAIT, START, DEATH, OUT };
struct spin_t { bool held = false; };
extern int held_locks, wake_count, free_count;
void spin_lock(spin_t *lock);
void spin_unlock(spin_t *lock);

struct lock_node { void *data; lock_node *next; size_t index; };
struct lock_queue { lock_node *head; spin_t lock; };
struct Process { lock_queue *file_open; };
struct Task
{
    Process *parent_group;
    TaskStatus status;
    int message_pipe_read_fd, message_pipe_write_fd;
};
using tcb_t = Task *;
using MsgPrcor = void (*)(uint64_t, uint64_t, uint64_t);
struct WINDOWLS { MsgPrcor WinMPf; tcb_t w_task; };
struct VfsNode { uint16_t type; uint64_t inode, dev; void *handle; };
using vfs_node_t = VfsNode *;
struct fd_file_handle { vfs_node_t node; };
constexpr uint16_t file_pipe = 4;
constexpr unsigned PIPE_BUFF = 8192;
struct task_block_list_t { task_block_list_t *next; tcb_t thread; };
struct pipe_specific_t;
struct pipe_info_t
{
    uint32_t ptr;
    char *buf;
    int read_fds, write_fds;
    spin_t lock;
    task_block_list_t blocking_read;
    pipe_specific_t *read_spec, *write_spec;
};
struct pipe_specific_t { bool write; pipe_info_t *info; };
struct MessageInfoFormat { MsgPrcor WinMpf; uint64_t msg_type, lData, hData; };
void scheduler_wake_task(tcb_t task);
void notification_test_free(void *pointer);
bool animation_notification_channel(WINDOWLS *window, uint64_t *inode_out);
bool animation_try_notify(WINDOWLS *window, uint64_t id, uint64_t tag, uint64_t inode);
#define free notification_test_free
"""


HARNESS = r"""
#include "support.h"
#include <xanimation.h>
#undef free

int held_locks, wake_count, free_count;

void spin_lock(spin_t *lock)
{
    assert(!lock->held);
    lock->held = true;
    ++held_locks;
}

void spin_unlock(spin_t *lock)
{
    assert(lock->held && held_locks > 0);
    lock->held = false;
    --held_locks;
}

void scheduler_wake_task(tcb_t task)
{
    // The bounded scheduler state update retains pipefs's wake boundary.
    assert(held_locks == 2);
    ++wake_count;
    if (task && task->status == WAIT) task->status = START;
}

void notification_test_free(void *pointer)
{
    assert(held_locks == 0);
    ++free_count;
    std::free(pointer);
}

static void callback(uint64_t, uint64_t, uint64_t) {}

struct Fixture
{
    char buffer[PIPE_BUFF];
    pipe_info_t pipe{};
    pipe_specific_t read_spec{false, &pipe}, write_spec{true, &pipe};
    VfsNode read_node{file_pipe, 41, 8, &read_spec}, write_node{file_pipe, 41, 8, &write_spec};
    fd_file_handle read_handle{&read_node}, write_handle{&write_node};
    lock_node write_entry{&write_handle, nullptr, 6}, read_entry{&read_handle, &write_entry, 5};
    lock_queue files{&read_entry, {}};
    Process owner{&files};
    Task task{&owner, RUNNING, 5, 6}, reader{&owner, WAIT, -1, -1};
    WINDOWLS window{callback, &task};

    Fixture()
    {
        assert(held_locks == 0);
        wake_count = free_count = 0;
        std::memset(buffer, 0x37, sizeof(buffer));
        pipe.buf = buffer;
        pipe.read_fds = pipe.write_fds = 1;
        pipe.read_spec = &read_spec;
        pipe.write_spec = &write_spec;
    }

    ~Fixture()
    {
        assert(held_locks == 0);
        while (pipe.blocking_read.next)
        {
            task_block_list_t *next = pipe.blocking_read.next->next;
            std::free(pipe.blocking_read.next);
            pipe.blocking_read.next = next;
        }
    }

    void add_waiter()
    {
        auto *waiter = (task_block_list_t *)std::malloc(sizeof(task_block_list_t));
        assert(waiter);
        *waiter = {pipe.blocking_read.next, &reader};
        pipe.blocking_read.next = waiter;
    }
};

static void test_delivery()
{
    Fixture f;
    uint64_t channel = 0;
    assert(animation_notification_channel(&f.window, &channel) && channel == 41);
    f.pipe.ptr = 3;
    f.add_waiter();
    f.add_waiter();
    assert(animation_try_notify(&f.window, 0x123456789ULL, 0x987654321ULL, channel));
    assert(f.pipe.ptr == 3 + sizeof(MessageInfoFormat));
    assert(f.buffer[0] == 0x37 && f.buffer[2] == 0x37);
    assert(f.buffer[f.pipe.ptr] == 0x37);
    MessageInfoFormat record{};
    std::memcpy(&record, f.buffer + 3, sizeof(record));
    assert(record.WinMpf == callback && record.msg_type == MSG_ANIMATION);
    assert(record.hData == 0x123456789ULL && record.lData == 0x987654321ULL);
    assert(wake_count == 2 && free_count == 2 && f.reader.status == START);
    assert(!f.pipe.blocking_read.next && !held_locks);
}

static void test_full_pipe()
{
    Fixture f;
    f.pipe.ptr = PIPE_BUFF - sizeof(MessageInfoFormat) + 1;
    f.add_waiter();
    task_block_list_t *waiter = f.pipe.blocking_read.next;
    assert(!animation_try_notify(&f.window, 7, 8, 41));
    assert(f.pipe.ptr == PIPE_BUFF - sizeof(MessageInfoFormat) + 1);
    assert(f.pipe.blocking_read.next == waiter && f.reader.status == WAIT);
    assert(!wake_count && !free_count);
    for (char byte : f.buffer) assert(byte == 0x37);

    // A retry writes exactly one whole record, even at the end of the pipe.
    --f.pipe.ptr;
    assert(animation_try_notify(&f.window, 7, 8, 41));
    assert(f.pipe.ptr == PIPE_BUFF && wake_count == 1 && free_count == 1);
    assert(!animation_try_notify(&f.window, 9, 10, 41));
    assert(f.pipe.ptr == PIPE_BUFF);
}

static void test_recycled_channel()
{
    Fixture f;
    uint64_t original = 0;
    assert(animation_notification_channel(&f.window, &original));
    // Both fd numbers can be reused for a new, otherwise valid pipe.
    f.read_node.inode = f.write_node.inode = 99;
    assert(!animation_try_notify(&f.window, 7, 8, original));
    assert(f.pipe.ptr == 0);
    uint64_t replacement = 0;
    assert(animation_notification_channel(&f.window, &replacement) && replacement == 99);
    assert(animation_try_notify(&f.window, 7, 8, replacement));

    f.read_node.inode = f.write_node.inode = 0;
    uint64_t zero_inode = 123;
    assert(animation_notification_channel(&f.window, &zero_inode) && zero_inode == 0);
}

static void test_rejected_channels()
{
    // Invalid descriptors never cause a write, wake, allocation or free.
    for (int scenario = 0; scenario < 22; ++scenario)
    {
        Fixture f;
        pipe_info_t unrelated{};
        switch (scenario)
        {
        case 0: f.window.WinMPf = nullptr; break;
        case 1: f.window.w_task = nullptr; break;
        case 2: f.task.parent_group = nullptr; break;
        case 3: f.owner.file_open = nullptr; break;
        case 4: f.task.message_pipe_read_fd = -1; break;
        case 5: f.task.message_pipe_write_fd = -1; break;
        case 6: f.task.message_pipe_write_fd = f.task.message_pipe_read_fd; break;
        case 7: f.write_entry.data = nullptr; break;
        case 8: f.read_handle.node = nullptr; break;
        case 9: f.write_node.type = 0; break;
        case 10: ++f.read_node.inode; break;
        case 11: ++f.read_node.dev; break;
        case 12: f.write_node.handle = nullptr; break;
        case 13: f.read_spec.write = true; break;
        case 14: f.write_spec.write = false; break;
        case 15: f.read_spec.info = &unrelated; break;
        case 16: f.pipe.read_spec = nullptr; break;
        case 17: f.pipe.buf = nullptr; break;
        case 18: f.pipe.read_fds = 0; break;
        case 19: f.pipe.write_fds = 0; break;
        case 20: f.task.status = DEATH; break;
        case 21: f.task.status = OUT; break;
        }
        uint64_t channel = 123;
        assert(!animation_notification_channel(&f.window, &channel) && channel == 123);
        assert(!animation_try_notify(&f.window, 7, 8, 41));
        assert(f.pipe.ptr == 0 && !wake_count && !free_count && !held_locks);
    }

    Fixture f;
    assert(!animation_notification_channel(nullptr, nullptr));
    assert(!animation_notification_channel(&f.window, nullptr));
    assert(!animation_try_notify(nullptr, 1, 2, 0));
    f.pipe.ptr = PIPE_BUFF + 1;
    assert(!animation_try_notify(&f.window, 1, 2, 41));
}

int main()
{
    test_delivery();
    test_full_pipe();
    test_recycled_channel();
    test_rejected_channels();
}
"""


class AnimationNotificationTests(unittest.TestCase):
    def test_bounded_pipe_delivery_and_channel_lifetime(self):
        compiler = shutil.which("c++")
        if compiler is None:
            self.skipTest("A host C++ compiler is required")
        with tempfile.TemporaryDirectory(prefix="xj380-animation-notification-") as directory:
            tmp = Path(directory)
            (tmp / "support.h").write_text(SUPPORT, encoding="utf-8")
            for name in (
                "graphics/animation_notification.h", "fs/vfs/vfs.h", "pipe.h", "syscall/pxapi.h",
                "syscall/syscall.h"
            ):
                path = tmp / name
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_text('#include "support.h"\n', encoding="utf-8")
            (tmp / "xanimation.h").write_text((ROOT / "include/xanimation.h").read_text(), encoding="utf-8")
            harness = tmp / "harness.cpp"
            harness.write_text(HARNESS, encoding="utf-8")
            binary = tmp / "notification"
            subprocess.run(
                [compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror",
                 "-fsanitize=undefined", "-fno-sanitize-recover=all",
                 "-I", str(tmp),
                 str(ROOT / "graphics/animation/notification.cpp"), str(harness), "-o", str(binary)],
                check=True,
            )
            subprocess.run([str(binary)], check=True, timeout=20)


if __name__ == "__main__":
    unittest.main()
