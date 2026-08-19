import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]


class PollWakeupTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.poll = (ROOT / "kernel/task/poll.cpp").read_text(encoding="utf-8")
        cls.syscall = (ROOT / "kernel/syscall/sys.cpp").read_text(encoding="utf-8")
        cls.pipe = (ROOT / "driver/fs/vfs/pipefs.cpp").read_text(encoding="utf-8")

    def test_poll_waiters_are_compact_and_one_shot(self) -> None:
        self.assertIn("g_poll_waiter_count", self.poll)
        notify = self.poll[self.poll.index("void poll_notify_event(") : self.poll.index("void poll_waiter_arm(")]
        self.assertIn("wake_count = g_poll_waiter_count", notify)
        self.assertIn("g_poll_waiter_count = 0", notify)
        self.assertNotIn("sizeof(g_poll_waiters)", notify)

    def test_poll_scan_has_only_one_waiter_arm_path(self) -> None:
        start = self.syscall.index("static uint64_t poll_kernel_fds(")
        end = self.syscall.index("static epoll_file_t *epoll_from_fd", start)
        body = self.syscall[start:end]
        self.assertNotIn("poll_waiter_arm();", body)
        self.assertEqual(body.count("poll_wait_slice("), 1)

    def test_pipe_readiness_transitions_notify_poll(self) -> None:
        self.assertGreaterEqual(self.pipe.count("poll_notify_event();"), 3)
        self.assertIn("pipe_take_waiters", self.pipe)
        self.assertIn("pipe_wake_waiters", self.pipe)

    def test_epoll_ctl_serializes_watch_updates(self) -> None:
        start = self.syscall.index("sys_(epoll_ctl,")
        end = self.syscall.index("static uint64_t epoll_wait_common", start)
        body = self.syscall[start:end]
        self.assertIn("spin_lock(&ep->lock);", body)
        self.assertIn("queue_remove_node_locked", body)


if __name__ == "__main__":
    unittest.main()
