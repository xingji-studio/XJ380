import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]


class SchedulerRescheduleTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.apic_header = (ROOT / "include/apic/apic.h").read_text(encoding="utf-8")
        cls.handler = (ROOT / "kernel/intr/handler.S").read_text(encoding="utf-8")
        cls.idt = (ROOT / "kernel/pctable/idt.cpp").read_text(encoding="utf-8")
        cls.scheduler = (ROOT / "kernel/task/scheduler.cpp").read_text(encoding="utf-8")

    def test_reschedule_vector_has_a_dedicated_interrupt_entry(self) -> None:
        self.assertIn("#define LAPIC_RESCHEDULE_VECTOR", self.apic_header)
        self.assertIn("ENTRY(ipi_reschedule_handler)", self.handler)
        self.assertIn("c_ipi_reschedule_handler", self.handler)
        self.assertIn(
            "init_idt_desc(LAPIC_RESCHEDULE_VECTOR, X86_64_INTR_GATE, "
            "ipi_reschedule_handler, RING0, NULL);",
            self.idt,
        )

    def test_preempting_remote_wakeup_sends_reschedule_ipi(self) -> None:
        start = self.scheduler.index("void scheduler_wake_task(")
        end = self.scheduler.index("EXPORT_SYMBOL(scheduler_wake_task);", start)
        body = self.scheduler[start:end]

        self.assertIn("bool should_reschedule", body)
        self.assertIn("target_cpu != get_current_cpu()", body)
        self.assertIn(
            "lapic_send_fixed_ipi(target_cpu->lapic_id, LAPIC_RESCHEDULE_VECTOR)",
            body,
        )
        self.assertLess(body.index("spin_unlock(&target_queue->lock);"), body.index("lapic_send_fixed_ipi("))

    def test_reschedule_ipi_does_not_run_timer_accounting(self) -> None:
        start = self.scheduler.index('extern "C" registers_t *c_ipi_reschedule_handler')
        body = self.scheduler[start:]
        self.assertIn("scheduler_interrupt_handle(reg, false)", body)


if __name__ == "__main__":
    unittest.main()
