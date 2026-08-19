import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]


class SignalReturnTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.signal = (ROOT / "kernel/syscall/signal.cpp").read_text(encoding="utf-8")

    def test_sigreturn_validates_control_state_before_restoring_registers(self) -> None:
        start = self.signal.index("uint64_t signal_return(")
        body = self.signal[start:]
        validate = body.index("signal_validate_ucontext(&ucontext)")
        restore = body.index("signal_restore_regs(regs, &ucontext)")
        self.assertLess(validate, restore)

    def test_sigreturn_accepts_only_canonical_user_control_addresses(self) -> None:
        self.assertIn("static bool signal_user_range(", self.signal)
        self.assertIn("signal_user_range(gregs[X64_REG_RIP], 1)", self.signal)
        self.assertIn("signal_user_range(gregs[X64_REG_RSP], 1)", self.signal)

    def test_sigreturn_requires_the_native_user_selectors(self) -> None:
        self.assertIn("(csgsfs & 0xffff) != SELECTOR_USER_CS", self.signal)
        self.assertIn("((csgsfs >> 48) & 0xffff) != SELECTOR_USER_DS", self.signal)
        self.assertIn("regs->cs     = SELECTOR_USER_CS;", self.signal)
        self.assertIn("regs->ss     = SELECTOR_USER_DS;", self.signal)

    def test_sigreturn_masks_privileged_flags_and_mxcsr(self) -> None:
        self.assertIn("USER_RFLAGS_MASK", self.signal)
        self.assertIn("gregs[X64_REG_EFL] & USER_RFLAGS_MASK", self.signal)
        self.assertIn("SAFE_MXCSR_MASK", self.signal)
        self.assertIn("signal_sanitize_fpstate(&restored_fpu);", self.signal)


if __name__ == "__main__":
    unittest.main()
