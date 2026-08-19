#include <apic/apic.h>
#include <cpu/lock.h>
#include <apic/madt.h>
#include <cpu/msr.h>
#include <cpu/regio.h>
#include <proto.hpp>
#include <smp/smp.h>

APIC_INFO ApicInfo;
static volatile uint64_t ipi_smoke_hits[MAX_CPU_NUM];

/*
 * A single global mailbox cannot distinguish requests for two address spaces
 * when a CPU changes CR3 before it handles the IPI.  Keep requests per target
 * CPU instead.  The consumer always checks its actual CR3 before invalidating.
 */
#define TLB_SHOOTDOWN_QUEUE_SIZE 64
#define TLB_ACK_SPIN_LIMIT       100000
#define CR3_ROOT_MASK            0x000ffffffffff000ULL

struct tlb_shootdown_request
{
    uint64_t sequence;
    uint64_t directory_root;
    uint64_t address;
    bool     broadcast;
    bool     full_flush;
};

struct tlb_shootdown_queue
{
    spin_t                  lock;
    uint32_t                head;
    uint32_t                tail;
    uint64_t                next_sequence;
    volatile uint64_t       completed_sequence;
    bool                    force_full_flush;
    uint64_t                force_sequence;
    tlb_shootdown_request   requests[TLB_SHOOTDOWN_QUEUE_SIZE];
};

static tlb_shootdown_queue  tlb_queues[MAX_CPU_NUM];
static volatile bool        tlb_shootdown_enabled;

/**
 *
 * @brief 检测APIC是否存在
 *
 * @return 0=NotSupport 1=APIC 2=x2APIC
 *
 */
uint8_t check_apic()
{
    uint32_t cpuid_eax, cpuid_ebx, cpuid_ecx, cpuid_edx;
    asm_cpuid(1, 0, &cpuid_eax, &cpuid_ebx, &cpuid_ecx, &cpuid_edx);
    if (cpuid_ecx & CPUID_ECX_x2APIC)
    {
        // 支持x2APIC
        return 2;
    }
    else if (cpuid_edx & CPUID_EDX_APIC)
    {
        // 支持xAPIC
        return 1;
    }
    return 0;
}

static inline void mmio_write32(uint64_t addr, uint32_t data)
{
    asm volatile("movl %1, (%0)" : : "r"(addr), "ir"(data) : "memory");
}

static inline uint32_t mmio_read32(uint64_t addr)
{
    uint32_t ret;
    asm volatile("movl (%1), %0" : "=r"(ret) : "r"(addr) : "memory");
    return ret;
}

void lapic_write(uint32_t reg, uint64_t value)
{
    if (ApicInfo.x2Apic)
    {
        wrmsr(0x800 + (reg >> 4), value);
        return;
    }
    mmio_write32((uint64_t)ApicInfo.LocalApicAddr + reg, (uint32_t)value);
}

uint32_t lapic_read(uint32_t reg)
{
    if (ApicInfo.x2Apic) { return rdmsr(0x800 + (reg >> 4)); }
    return mmio_read32((uint64_t)ApicInfo.LocalApicAddr + reg);
}

uint64_t lapic_id()
{
    if (ApicInfo.x2Apic) { return lapic_read(LAPIC_REG_ID); }
    return (lapic_read(LAPIC_REG_ID) >> 24);
}

static bool lapic_wait_for_icr_idle()
{
    for (uint32_t tries = 0; tries < 1000000; tries++)
    {
        if ((lapic_read(LAPIC_REG_ICR0) & LAPIC_ICR_DELIVERY_STATUS) == 0) return true;
        asm volatile("pause" ::: "memory");
    }
    return false;
}

bool lapic_send_fixed_ipi(uint64_t target_lapic_id, uint8_t vector)
{
    if (!lapic_wait_for_icr_idle()) return false;

    asm volatile("" ::: "memory");
    if (ApicInfo.x2Apic)
    {
        lapic_write(LAPIC_REG_ICR0, (target_lapic_id << 32) | vector);
    }
    else
    {
        lapic_write(LAPIC_REG_ICR1, target_lapic_id << 24);
        lapic_write(LAPIC_REG_ICR0, vector);
    }

    return lapic_wait_for_icr_idle();
}

extern "C" void c_ipi_smoke_handler(void *, uint64_t)
{
    PROCESSOR_INFO *cpu = get_current_cpu();
    if (cpu != NULL)
    {
        for (size_t index = 0; index < get_cpu_num(); index++)
        {
            if (get_cpu(index) != cpu) continue;
            __atomic_fetch_add(&ipi_smoke_hits[index], 1, __ATOMIC_RELAXED);
            break;
        }
    }
    send_eoi();
}

static size_t current_cpu_index(PROCESSOR_INFO *current)
{
    if (current == NULL) return MAX_CPU_NUM;
    for (size_t index = 0; index < get_cpu_num() && index < MAX_CPU_NUM; index++)
    {
        if (get_cpu(index) == current) return index;
    }
    return MAX_CPU_NUM;
}

static void publish_tlb_completion(tlb_shootdown_queue *queue, uint64_t sequence)
{
    uint64_t completed = __atomic_load_n(&queue->completed_sequence, __ATOMIC_RELAXED);
    while (completed < sequence &&
           !__atomic_compare_exchange_n(&queue->completed_sequence, &completed, sequence, false,
                                        __ATOMIC_RELEASE, __ATOMIC_RELAXED))
    {
    }
}

/*
 * This runs directly from an interrupt gate.  The generic interrupt entry
 * preserves general-purpose registers only, so using XMM/MMX here would
 * corrupt the interrupted user thread's floating-point state.
 */
__attribute__((noinline, target("no-sse,no-sse2,no-mmx"))) static void process_tlb_queue(size_t index)
{
    if (index >= MAX_CPU_NUM) return;

    tlb_shootdown_queue *queue = &tlb_queues[index];
    for (;;)
    {
        tlb_shootdown_request request = {};
        bool                   have_request = false;
        bool                   force_full_flush = false;
        uint64_t               force_sequence = 0;

        spin_lock(&queue->lock);
        if (queue->force_full_flush)
        {
            /*
             * Handle an overflow before later queued requests can publish a
             * completion sequence beyond the dropped request.
             */
            force_full_flush = true;
            force_sequence = queue->force_sequence;
            queue->force_full_flush = false;
            queue->force_sequence = 0;
        }
        else if (queue->head != queue->tail)
        {
            request = queue->requests[queue->head];
            queue->head = (queue->head + 1) % TLB_SHOOTDOWN_QUEUE_SIZE;
            have_request = true;
        }
        spin_unlock(&queue->lock);

        if (!have_request && !force_full_flush) return;

        if (force_full_flush)
        {
            uint64_t current_root = get_cr3();
            __asm__ volatile("mov %0, %%cr3" : : "r"(current_root) : "memory");
            publish_tlb_completion(queue, force_sequence);
            continue;
        }

        uint64_t current_root = get_cr3() & CR3_ROOT_MASK;
        if (request.broadcast || request.directory_root == current_root)
        {
            if (request.full_flush)
            {
                uint64_t current_cr3 = get_cr3();
                __asm__ volatile("mov %0, %%cr3" : : "r"(current_cr3) : "memory");
            }
            else
            {
                flush_tlb(request.address);
            }
        }

        /* Publish only after INVLPG/CR3 reload completes. */
        publish_tlb_completion(queue, request.sequence);
    }
}

static uint64_t enqueue_tlb_request(size_t index, uint64_t directory_root, uint64_t address, bool broadcast,
                                    bool full_flush)
{
    tlb_shootdown_queue *queue = &tlb_queues[index];
    spin_lock(&queue->lock);

    uint64_t sequence = ++queue->next_sequence;
    uint32_t next_tail = (queue->tail + 1) % TLB_SHOOTDOWN_QUEUE_SIZE;
    if (next_tail == queue->head)
    {
        /* Never drop an invalidation: a full local CR3 reload covers the backlog. */
        queue->force_full_flush = true;
        if (sequence > queue->force_sequence) queue->force_sequence = sequence;
    }
    else
    {
        queue->requests[queue->tail] = {sequence, directory_root, address, broadcast, full_flush};
        queue->tail = next_tail;
    }

    spin_unlock(&queue->lock);
    return sequence;
}

extern "C" void c_ipi_tlb_shootdown_handler(void *, uint64_t)
{
    PROCESSOR_INFO *current = get_current_cpu();
    if (current != NULL)
    {
        uint64_t current_root = get_cr3() & CR3_ROOT_MASK;
        __atomic_store_n(&current->loaded_page_table_root, current_root, __ATOMIC_RELEASE);
    }
    process_tlb_queue(current_cpu_index(current));
    send_eoi();
}

uint64_t apic_tlb_switch_begin()
{
    uint64_t rflags = get_rflags();
    disable_intr();
    return rflags;
}

void apic_tlb_switch_end(uint64_t rflags)
{
    if (__atomic_load_n(&tlb_shootdown_enabled, __ATOMIC_ACQUIRE))
        process_tlb_queue(current_cpu_index(get_current_cpu()));
    if (rflags & (1ULL << 9)) enable_intr();
}

void apic_tlb_shootdown_enable()
{
    uint64_t current_root = get_cr3() & CR3_ROOT_MASK;
    for (size_t index = 0; index < get_cpu_num() && index < MAX_CPU_NUM; index++)
    {
        PROCESSOR_INFO *cpu = get_cpu(index);
        if (cpu != NULL) __atomic_store_n(&cpu->loaded_page_table_root, current_root, __ATOMIC_RELEASE);
    }
    __atomic_store_n(&tlb_shootdown_enabled, true, __ATOMIC_RELEASE);
}

void apic_tlb_note_cr3(uint64_t directory_root)
{
    if (!__atomic_load_n(&tlb_shootdown_enabled, __ATOMIC_ACQUIRE)) return;

    PROCESSOR_INFO *current = get_current_cpu();
    if (current == NULL) return;

    directory_root &= CR3_ROOT_MASK;
    __atomic_store_n(&current->loaded_page_table_root, directory_root, __ATOMIC_RELEASE);
}

static bool apic_tlb_shootdown_impl(uint64_t directory_root, uint64_t address, bool broadcast, bool full_flush)
{
    directory_root &= CR3_ROOT_MASK;
    address &= ~0xfffULL;
    __asm__ volatile("" ::: "memory");
    if (full_flush)
    {
        uint64_t current_root = get_cr3() & 0x000ffffffffff000ULL;
        if (broadcast || current_root == directory_root)
        {
            __asm__ volatile("mov %0, %%cr3" : : "r"(current_root) : "memory");
        }
    }
    else
    {
        flush_tlb(address);
    }

    if (!__atomic_load_n(&tlb_shootdown_enabled, __ATOMIC_ACQUIRE)) return true;

    PROCESSOR_INFO *current = get_current_cpu();
    size_t cpu_count = get_cpu_num();
    size_t current_index = current_cpu_index(current);
    if (current == NULL || current_index >= cpu_count || cpu_count <= 1) return true;

    bool     targets[MAX_CPU_NUM] = {};
    uint64_t sequences[MAX_CPU_NUM] = {};
    bool     has_remote_target = false;
    for (size_t index = 0; index < cpu_count && index < MAX_CPU_NUM; index++)
    {
        if (index == current_index) continue;
        PROCESSOR_INFO *target = get_cpu(index);
        if (target == NULL) continue;

        uint64_t loaded_root = __atomic_load_n(&target->loaded_page_table_root, __ATOMIC_ACQUIRE);
        if (!broadcast && loaded_root != directory_root) continue;

        targets[index] = true;
        has_remote_target = true;
    }
    if (!has_remote_target) return true;

    for (size_t index = 0; index < cpu_count && index < MAX_CPU_NUM; index++)
    {
        if (!targets[index]) continue;
        PROCESSOR_INFO *target = get_cpu(index);
        if (target == NULL) continue;

        sequences[index] = enqueue_tlb_request(index, directory_root, address, broadcast, full_flush);

        if (!lapic_send_fixed_ipi(target->lapic_id, LAPIC_TLB_SHOOTDOWN_VECTOR))
        {
            return false;
        }
    }
    bool all_acknowledged = true;
    for (size_t index = 0; index < cpu_count && index < MAX_CPU_NUM; index++)
    {
        if (!targets[index]) continue;
        tlb_shootdown_queue *queue = &tlb_queues[index];
        uint64_t spins = 0;
        while (__atomic_load_n(&queue->completed_sequence, __ATOMIC_ACQUIRE) < sequences[index] &&
               spins++ < TLB_ACK_SPIN_LIMIT)
        {
            /* Let a pair of CPUs waiting on each other make local progress. */
            process_tlb_queue(current_index);
            cpu_relax();
        }
        if (__atomic_load_n(&queue->completed_sequence, __ATOMIC_ACQUIRE) < sequences[index])
            all_acknowledged = false;
    }
    return all_acknowledged;
}

bool apic_tlb_shootdown(uint64_t directory_root, uint64_t address, bool broadcast)
{
    return apic_tlb_shootdown_impl(directory_root, address, broadcast, false);
}

bool apic_tlb_shootdown_all(uint64_t directory_root)
{
    return apic_tlb_shootdown_impl(directory_root, 0, false, true);
}

void apic_ipi_smoke_test()
{
    PROCESSOR_INFO *self = get_current_cpu();
    size_t cpu_count = get_cpu_num();
    if (self == NULL || cpu_count <= 1)
    {
        write_serial_string("IPI smoke: skipped (single CPU).\n");
        return;
    }

    for (size_t index = 0; index < cpu_count; index++)
    {
        __atomic_store_n(&ipi_smoke_hits[index], 0, __ATOMIC_RELAXED);
    }

    size_t failures = 0;
    for (size_t index = 0; index < cpu_count; index++)
    {
        PROCESSOR_INFO *cpu = get_cpu(index);
        if (cpu == NULL || cpu == self) continue;
        if (!lapic_send_fixed_ipi(cpu->lapic_id, LAPIC_IPI_SMOKE_VECTOR)) failures++;
    }

    for (size_t index = 0; index < cpu_count; index++)
    {
        PROCESSOR_INFO *cpu = get_cpu(index);
        if (cpu == NULL || cpu == self) continue;

        for (uint32_t tries = 0; tries < 1000000; tries++)
        {
            if (__atomic_load_n(&ipi_smoke_hits[index], __ATOMIC_ACQUIRE) != 0) break;
            asm volatile("pause" ::: "memory");
        }
        if (__atomic_load_n(&ipi_smoke_hits[index], __ATOMIC_ACQUIRE) != 1) failures++;
    }

    if (failures == 0)
    {
        write_serial_string("IPI smoke: passed.\n");
    }
    else
    {
        write_serial_fmt("IPI smoke: failed on %d target(s).\n", (int)failures);
    }
}

static void ioapic_write(uint32_t reg, uint32_t value)
{
    mmio_write32(ApicInfo.ioApicAddr, reg);
    mmio_write32(ApicInfo.ioApicAddr + 0x10, value);
}

static uint32_t ioapic_read(uint32_t reg)
{
    mmio_write32(ApicInfo.ioApicAddr, reg);
    return mmio_read32(ApicInfo.ioApicAddr + 0x10);
}

void ioapic_disable(uint8_t vector)
{
    uint64_t index  = 0x10 + ((vector - 32) * 2);
    uint64_t value  = (uint64_t)ioapic_read(index + 1) << 32 | (uint64_t)ioapic_read(index);
    value          |= (0x10000UL);
    ioapic_write(index, (uint32_t)(value & 0xFFFFFFFF));
    ioapic_write(index + 1, (uint32_t)(value >> 32));
}

uint32_t ioapic_gsi_count()
{
    return ((ioapic_read(1) & 0xff0000) >> 16) + 1;
}

void ioapic_mask_all()
{
    uint32_t gsi_count = ioapic_gsi_count();
    for (uint32_t j = 0; j < gsi_count; j++)
    {
        uint64_t ioredtbl = j * 2 + 16;
        switch ((ioapic_read(ioredtbl) >> 8) & 0b111)
        {
        case 0b000: // Fixed
        case 0b001: // Lowest Priority
            break;
        default: continue;
        }

        ioapic_write(ioredtbl, (1 << 16)); // mask
        ioapic_write(ioredtbl + 1, 0);
    }
}

void ioapic_add(uint8_t vector, uint32_t irq)
{
    uint32_t ioredtbl  = (uint32_t)(0x10 + (uint32_t)(irq * 2));
    uint64_t redirect  = (uint64_t)vector;
    redirect          |= lapic_id() << 56;
    ioapic_write(ioredtbl, (uint32_t)redirect);
    ioapic_write(ioredtbl + 1, (uint32_t)(redirect >> 32));
}

void init_IOApic()
{
    write_serial_string("Initializing IOAPIC...\n");

    ioapic_add((uint8_t)32, 0);
    ioapic_add((uint8_t)33, 1);
    ioapic_add((uint8_t)34, 12);
    ioapic_add((uint8_t)40, 5);

    write_serial_string("Setup I/O apic.\n");

    write_serial_string("IOAPIC Address: ");
    write_serial_hex(ApicInfo.ioApicAddr);
    write_serial_string("\n");
    write_serial_string("IOAPIC Initialize Success.\n");
}

/**
 *
 * @brief 初始化(Local) x2APIC
 *
 * @param MADT MADT表地址
 *
 */
void init_lApic()
{
    lapic_write(LAPIC_REG_SPURIOUS, 0xff | 1 << 8);
    lapic_write(LAPIC_REG_TIMER, 32); // 32为 ioapic 时钟中断向量
    lapic_write(LAPIC_REG_TIMER_DIV, 11);
    lapic_write(LAPIC_REG_TIMER_INITCNT, ~((uint32_t)0));
    uint64_t b = nanoTime();
    uint64_t guard = 0;
    for (;;)
    {
        if (nanoTime() - b >= 1000000) break;
        if (++guard >= 50000000ULL)
        {
            write_serial_string("APIC timer calibration timeout, using fallback value.\n");
            lapic_write(LAPIC_REG_TIMER, lapic_read(LAPIC_REG_TIMER) | 1 << 17);
            lapic_write(LAPIC_REG_TIMER_INITCNT, 0x100000);
            return;
        }
    }
    uint64_t lapic_timer              = (~(uint32_t)0) - lapic_read(LAPIC_REG_TIMER_CURCNT);
    uint64_t calibrated_timer_initial = (uint64_t)((uint64_t)(lapic_timer * 1000) / 250);
    if (calibrated_timer_initial == 0)
    {
        write_serial_string("APIC timer calibration produced zero, using fallback value.\n");
        calibrated_timer_initial = 0x100000;
    }
    lapic_write(LAPIC_REG_TIMER, lapic_read(LAPIC_REG_TIMER) | 1 << 17);
    lapic_write(LAPIC_REG_TIMER_INITCNT, calibrated_timer_initial);
}

/**
 *
 * @brief 初始化Local APIC
 *
 * @param MADT MADT表地址
 *
 */
void init_apic(uint64_t MADT0)
{
    write_serial_string("Initializing APIC...\n");
    __asm__ volatile("cli" ::: "memory");

    // 屏蔽8259A
    disable_8259A();
    write_serial_string("Mask 8259A Success.\n");
    io_mfence();

    switch (check_apic())
    {
    case 2:
        write_serial_string("Your PC support x2APIC.\n");
        ApicInfo.x2Apic = true;
        break;
    case 1:
        write_serial_string("Your PC support xAPIC.\n");
        ApicInfo.x2Apic = false;
        break;
    default:
        while (1)
            ;
        break; // 虽然这里理论上永远都不会执行...
    }

    uint64_t ia32_apic_base  = rdmsr(0x1b);
    ia32_apic_base          |= 1 << 11;
    if (ApicInfo.x2Apic) { ia32_apic_base |= 1 << 10; }
    wrmsr(0x1b, ia32_apic_base);

    MADT *madt             = (MADT *)MADT0;
    ApicInfo.LocalApicAddr = (uint64_t)madt->local_apic_address + 0xffff800000000000;
    uint64_t current       = 0;
    for (;;)
    {
        if (current + ((uint32_t)sizeof(MADT) - 1) >= madt->h.Length) { break; }
        MadtHeader *header = (MadtHeader *)((uint64_t)(&madt->entries) + current);
        if (header->entry_type == MADT_APIC_IO)
        {
            MadtIOApic *ioapic  = (MadtIOApic *)((uint64_t)(&madt->entries) + current);
            ApicInfo.ioApicAddr = (uint64_t)ioapic->address + 0xffff800000000000;
            break;
        }
        current += (uint64_t)header->length;
    }

    init_lApic();
    init_IOApic();

    // ioapic_mask_all();   // 我是傻逼

    write_serial_string("APIC Initialize Success.\n");
}

void send_eoi()
{
    lapic_write(0xb0, 0);
}
