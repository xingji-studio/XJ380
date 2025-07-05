#include "../include/include.h"
#include "./build_settings.h"
#include "./alloc/page.h"

#if BUILD_VERSION == DEBUG_VERSION
extern bool MemoryWasInit;
#endif

extern "C" void memory_init(void *ptr, size_t size);
extern spinlock_t malloc_lock;

void memory_test(const FrameBufferConfig &fbc)
{
    /*
    void *ptr1 = malloc(16);
    void *ptr2 = malloc(16);
    void *ptr3 = malloc(16);
    WriteString(fbc, 440, 132, "MemoryManagerTest:", WHITE);
    WriteHex(fbc, 440, 148, (size_t)ptr1, WHITE);
    WriteHex(fbc, 440, 164, (size_t)ptr2, WHITE);
    WriteHex(fbc, 440, 180, (size_t)ptr3, WHITE);
    free(ptr2);
    void *ptr4 = malloc(16);
    WriteHex(fbc, 440, 196, (size_t)ptr4, WHITE);
    free(ptr3);
    free(ptr4);
    void *ptr5 = malloc(8192);
    WriteHex(fbc, 440, 212, (size_t)ptr5, WHITE);
    free(ptr1);
    free(ptr5);
    */
}

// 检查 CPU 是否支持 SSE2 (x86_64 必备)
bool supports_sse2() {
    uint32_t eax, ebx, ecx, edx;
    // 获取 CPU 特征信息
    asm volatile("cpuid"
                 : "=a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx)
                 : "a"(1));
    return edx & (1 << 26);  // SSE2 位于 EDX 第 26 位
}

// 检查 CPU 是否支持 AVX
bool supports_avx() {
    uint32_t eax, ebx, ecx, edx;
    asm volatile("cpuid"
                 : "=a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx)
                 : "a"(1), "c"(0));
    return ecx & (1 << 28);  // AVX 位于 ECX 第 28 位
}

void set_bitmap(void* bitmap, size_t size) {
    // 检测 AVX2 支持 (可选)
    if (supports_avx()) {
        asm volatile(
            "call set_bitmap_avx2"
            : 
            : "D"(bitmap), "S"(size)
            : "rax", "rcx", "ymm0", "memory"
        );
    } else {
        // 默认使用 SSE2 (x86_64 必须支持)
        asm volatile(
            "call set_bitmap_sse"
            : 
            : "D"(bitmap), "S"(size)
            : "rax", "rcx", "xmm0", "memory"
        );
    }
}

// 启用ACPI之后，EfiACPIReclaimMemory 区域的内存也可以自由使用
// 另外，不知道EfiRuntimeServicesCode和EfiRuntimeServicesData是什么情况
// 这里就先不动他俩了
static bool is_os_available_memory(UINT32 type) {
    switch(type) {
        case EfiLoaderCode:
        // case EfiLoaderData: // EfiMemoryDesc数据就在这个区域，要用这个区域也不好办，这里就简单的忽略掉这个区域吧
        case EfiBootServicesCode:
        // case EfiBootServicesData: // 同样有EfiMemoryDesc的数据
        case EfiConventionalMemory:
            return true;
    }
    return false;
}

void init_MemoryManager(const FrameBufferConfig &fbc, BOOT_CONFIG *BootConfig)
{
    write_serial_string("Initializing Memory Manager...\n");

    size_t efi_memory_count = BootConfig->MemoryMap.MapSize / BootConfig->MemoryMap.DescriptorSize;
    EfiMemoryDesc *efi_memory = (EfiMemoryDesc *)convert_physical_to_virtual((uint64_t)(BootConfig->MemoryMap.Buffer));

    uint64_t total_pages = 0;
    bitmap_t *prev = nullptr;
    for(size_t i = 0; i < efi_memory_count; ++i) {
        if(!is_os_available_memory(efi_memory[i].Type)) continue;
        if(efi_memory[i].NumberOfPages <= 1) continue;

        bitmap_t *bitmap = (bitmap_t *)convert_physical_to_virtual(efi_memory[i].PhysicalStart);
        uint8_t *bitmap_data = (uint8_t *)(bitmap + 1);

        xmemset(bitmap_data, 0, bitstr_size(efi_memory[i].NumberOfPages));

        size_t bitmap_page_count = byte_page_size(sizeof(bitmap_t) + bitstr_size(efi_memory[i].NumberOfPages));
        bit_nset(bitmap_data, 0, bitmap_page_count - 1);

        bitmap->bit_count = efi_memory[i].NumberOfPages;
        bitmap->prev = prev;
        prev = bitmap;

        total_pages += efi_memory[i].NumberOfPages - bitmap_page_count;
    }

    PAGE_ALLOC.init(prev);

    write_serial_string("Total pages: ");
    write_serial_hex(total_pages);
    write_serial_string("\n");

    /*
    {
        uint64_t a = PAGE_ALLOC.alloc_pages(18);
        uint64_t b = PAGE_ALLOC.alloc_pages(1);
        uint64_t c = PAGE_ALLOC.alloc_pages(1);
        PAGE_ALLOC.free_pages(a, 18);
        PAGE_ALLOC.free_pages(b, 1);
        PAGE_ALLOC.free_pages(c, 1);
    }
    */

    //while(1) __asm("hlt");

    // Setup heap
    uint64_t cr3;
    __asm__ __volatile__("movq  %%cr3,  %0" : "=r"(cr3));
    KERNEL_MAPPER mapper((uint64_t *)convert_physical_to_virtual(cr3));

#define KHEAP_START_VADDR 0xFFFFFFFFC0000000
#define KHEAP_SIZE 64 * 1024 * 1024

    mapper.map_range(KHEAP_START_VADDR, 0, KHEAP_SIZE, 0x3);
    flush_tlb();

    memory_init((void *)KHEAP_START_VADDR, KHEAP_SIZE);

    spin_init(&malloc_lock);

#if BUILD_EDITION == DEBUG_VERSION
    MemoryWasInit = true;
#endif

    write_serial_string("Memory Manager Initialize Success.\n");
}

uint64_t mm_do_brk(uint64_t start, uint64_t size)
{
    KERNEL_MAPPER mapper((uint64_t *)convert_physical_to_virtual((uint64_t)current_task->mm->pgd));

    uint64_t i = 0;
    for (i = start; i < start + size; i += PAGE_SIZE)
    {
        mapper.map_page(i, 0, 0x7);
    }

    flush_tlb();

    return i;
}
