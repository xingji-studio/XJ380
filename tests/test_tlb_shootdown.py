import re
import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]


class TlbShootdownTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.apic = (ROOT / "kernel/intr/apic.cpp").read_text(encoding="utf-8")
        cls.apic_header = (ROOT / "include/apic/apic.h").read_text(encoding="utf-8")
        cls.handler = (ROOT / "kernel/intr/handler.S").read_text(encoding="utf-8")
        cls.idt = (ROOT / "kernel/pctable/idt.cpp").read_text(encoding="utf-8")
        cls.page = (ROOT / "kernel/memory/page.cpp").read_text(encoding="utf-8")
        cls.lazy = (ROOT / "kernel/memory/lazyalloc.cpp").read_text(encoding="utf-8")
        cls.main = (ROOT / "kernel/main.cpp").read_text(encoding="utf-8")
        cls.smp_header = (ROOT / "include/smp/smp.h").read_text(encoding="utf-8")

    def test_shootdown_vector_is_wired_to_the_handler(self) -> None:
        self.assertIn("#define LAPIC_TLB_SHOOTDOWN_VECTOR 0xf2", self.apic_header)
        self.assertIn("ENTRY(ipi_tlb_shootdown_handler)", self.handler)
        self.assertIn("c_ipi_tlb_shootdown_handler", self.handler)
        self.assertIn(
            "init_idt_desc(LAPIC_TLB_SHOOTDOWN_VECTOR, X86_64_INTR_GATE, "
            "ipi_tlb_shootdown_handler, RING0, NULL);",
            self.idt,
        )

    def test_shootdown_preserves_canonical_virtual_addresses(self) -> None:
        self.assertIn("directory_root &= CR3_ROOT_MASK;", self.apic)
        self.assertIn("address &= ~0xfffULL;", self.apic)
        self.assertNotIn("address &= 0x000ffffffffff000ULL;", self.apic)

    def test_page_table_updates_use_cross_cpu_invalidation(self) -> None:
        self.assertEqual(self.page.count("update_page_mapping_flags(directory,"), 4)
        self.assertNotIn("flush_tlb(", self.page)

    def test_unmap_invalidates_before_releasing_the_frame(self) -> None:
        start = self.page.index("void unmap_page(")
        end = self.page.index("void unmap_page_range(", start)
        body = self.page[start:end]

        clear = body.index("l1_table->entries[l1_index].value = 0;")
        invalidate = body.index("flush_page_mapping(directory, vaddr, true);")
        release = body.index("free_frame(leaf & PTE_ADDR_MASK);")
        self.assertLess(clear, invalidate)
        self.assertLess(invalidate, release)
        self.assertIn("disable_intr();", body)
        self.assertIn("bool invalidated = flush_page_mapping(directory, vaddr, true);", body)
        self.assertIn("(leaf & PTE_FRAME_ALLOCATED) && invalidated", body)

    def test_requests_are_queued_per_target_cpu(self) -> None:
        self.assertIn("#define TLB_SHOOTDOWN_QUEUE_SIZE 64", self.apic)
        self.assertIn("struct tlb_shootdown_queue", self.apic)
        self.assertIn("static tlb_shootdown_queue  tlb_queues[MAX_CPU_NUM];", self.apic)
        self.assertIn("static uint64_t enqueue_tlb_request(", self.apic)
        self.assertNotIn("tlb_shootdown_mailbox", self.apic)
        self.assertNotIn("tlb_shootdown_lock", self.apic)

    def test_shootdown_starts_after_kernel_modules_are_loaded(self) -> None:
        self.assertLess(self.main.index("load_all_kernel_module();"), self.main.index("apic_tlb_shootdown_enable();"))

    def test_each_cpu_tracks_its_loaded_page_table_root(self) -> None:
        self.assertRegex(self.smp_header, r"volatile\s+uint64_t\s+loaded_page_table_root;")
        self.assertIn("void apic_tlb_note_cr3(uint64_t directory_root);", self.apic_header)
        self.assertIn("apic_tlb_note_cr3((uint64_t)physical_table);", self.page)

    def test_cr3_switch_tracks_the_root_then_processes_its_queue(self) -> None:
        start = self.page.index("void switch_page_directory(")
        end = self.page.index("uint64_t page_alloc_random(", start)
        body = self.page[start:end]
        begin = body.index("apic_tlb_switch_begin();")
        load = body.index("mov %0, %%cr3")
        publish = body.index("apic_tlb_note_cr3((uint64_t)physical_table);")
        end_switch = body.index("apic_tlb_switch_end(rflags);")
        self.assertLess(begin, load)
        self.assertLess(load, publish)
        self.assertLess(publish, end_switch)

        switch_end = self.apic.index("void apic_tlb_switch_end(")
        switch_body_end = self.apic.index("void apic_tlb_shootdown_enable()", switch_end)
        self.assertIn("process_tlb_queue(current_cpu_index(get_current_cpu()));", self.apic[switch_end:switch_body_end])

    def test_user_shootdown_targets_only_matching_roots(self) -> None:
        self.assertIn("loaded_page_table_root", self.apic)
        self.assertIn("if (!broadcast && loaded_root != directory_root) continue;", self.apic)
        self.assertIn("if (!has_remote_target)", self.apic)

        start = self.apic.index("static bool apic_tlb_shootdown_impl(")
        end = self.apic.index("void apic_ipi_smoke_test()", start)
        body = self.apic[start:end]
        self.assertLess(body.index("loaded_page_table_root"), body.index("enqueue_tlb_request("))

    def test_shootdown_wait_is_bounded_and_services_local_requests(self) -> None:
        self.assertIn("#define TLB_ACK_SPIN_LIMIT", self.apic)
        self.assertIn("spins++ < TLB_ACK_SPIN_LIMIT", self.apic)
        self.assertIn("process_tlb_queue(current_index);", self.apic)
        self.assertIn("publish_tlb_completion(queue, request.sequence);", self.apic)

    def test_queue_overflow_flushes_before_later_completions(self) -> None:
        start = self.apic.index("static void process_tlb_queue(")
        end = self.apic.index("static uint64_t enqueue_tlb_request(", start)
        body = self.apic[start:end]
        overflow = body.index("if (queue->force_full_flush)")
        dequeue = body.index("else if (queue->head != queue->tail)")
        complete = body.index("publish_tlb_completion(queue, force_sequence);")
        self.assertLess(overflow, dequeue)
        self.assertLess(dequeue, complete)

    def test_remote_page_invalidation_uses_the_requested_address_and_root(self) -> None:
        start = self.apic.index("static void process_tlb_queue(")
        end = self.apic.index('extern "C" void c_ipi_tlb_shootdown_handler', start)
        body = self.apic[start:end]
        self.assertIn("request.directory_root == current_root", body)
        self.assertIn("request.broadcast ||", body)
        self.assertIn("flush_tlb(request.address);", body)

    def test_ipi_consumer_is_built_without_simd_registers(self) -> None:
        self.assertIn('target("no-sse,no-sse2,no-mmx")', self.apic)

    def test_address_space_destruction_has_a_distinct_full_flush(self) -> None:
        self.assertIn("bool apic_tlb_shootdown_all(uint64_t directory_root);", self.apic_header)
        self.assertIn("apic_tlb_shootdown_all(root)", self.page)

    def test_lazy_fault_does_not_replace_a_present_mapping(self) -> None:
        present = self.lazy.index("translate_address(pcb->pagedir, page_addr) != 0")
        allocate = self.lazy.index("uint64_t phys = alloc_frames(1);")
        self.assertLess(present, allocate)
        self.assertIn("return -EALREADY;", self.lazy[present:allocate])

    def test_lazy_range_remains_locked_through_replacement(self) -> None:
        start = self.lazy.index("errno_t lazy_tryalloc(")
        end = self.lazy.index("void unmap_virtual_page(", start)
        body = self.lazy[start:end]
        lock = body.index("spin_lock(&pcb->virt_queue->lock);")
        self.assertIn("queue_enqueue_locked(pcb->virt_queue", body)
        self.assertNotIn("lock_queue_enqueue(pcb->virt_queue", body)
        remove = body.index("lazy_queue_remove_index_locked(pcb->virt_queue, virt_page->index);")
        unlock = body.index("spin_unlock(&pcb->virt_queue->lock);", remove)
        self.assertLess(lock, remove)
        self.assertLess(remove, unlock)


if __name__ == "__main__":
    unittest.main()
