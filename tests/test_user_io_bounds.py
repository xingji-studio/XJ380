import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]


class UserIoBoundsTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.syscall = (ROOT / "kernel/syscall/sys.cpp").read_text(encoding="utf-8")
        cls.uaccess = (ROOT / "include/mm/uaccess.h").read_text(encoding="utf-8")

    def test_active_user_pagedir_uses_single_validated_memcpy(self) -> None:
        self.assertIn("static inline bool user_pagedir_is_active", self.uaccess)
        self.assertEqual(self.uaccess.count("!are_interrupts_enabled() && user_pagedir_is_active(pagedir)"), 2)
        for function in ("copy_from_user_pagedir", "copy_to_user_pagedir"):
            start = self.uaccess.index(function)
            body = self.uaccess[start:]
            self.assertLess(body.index("user_range_mapped"), body.index("memcpy"))

    def test_read_rejects_a_callback_result_larger_than_the_bounce_chunk(self) -> None:
        start = self.syscall.index("static int64_t read_to_user_buffer(")
        end = self.syscall.index("static int64_t pipe_read_to_user_buffer(", start)
        body = self.syscall[start:end]
        self.assertIn("if ((size_t)read_now > chunk)", body)
        self.assertLess(body.index("if ((size_t)read_now > chunk)"), body.index("copy_to_user_pagedir("))

    def test_pipe_read_rejects_a_callback_result_larger_than_the_bounce_buffer(self) -> None:
        start = self.syscall.index("static int64_t pipe_read_to_user_buffer(")
        end = self.syscall.index("static bool wait4_pid_matches(", start)
        body = self.syscall[start:end]
        self.assertIn("if (got > bounce_bytes)", body)
        self.assertLess(body.index("if (got > bounce_bytes)"), body.index("copy_to_user_pagedir("))

    def test_sendfile_copies_the_optional_offset_through_uaccess(self) -> None:
        start = self.syscall.index("sys_(sendfile,")
        body = self.syscall[start:]
        self.assertIn("copy_from_user_pagedir(pagedir, &current_offset, offset_ptr", body)
        self.assertIn("copy_to_user_pagedir(pagedir, offset_ptr, &current_offset", body)
        self.assertNotIn("= *offset_ptr", body)
        self.assertNotIn("*offset_ptr =", body)

    def test_sendfile_bounds_callback_results(self) -> None:
        start = self.syscall.index("sys_(sendfile,")
        body = self.syscall[start:]
        self.assertIn("if (bytes_read > bytes_to_read)", body)
        self.assertIn("if (bytes_written > bytes_read)", body)
        self.assertIn("if (bytes_written == 0) break;", body)


if __name__ == "__main__":
    unittest.main()
