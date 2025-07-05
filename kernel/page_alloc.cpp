#include "./alloc/page.h"
#include "../include/include.h"

// 这个page alloc专门用来dma，task的page table等
PageAlloc PAGE_ALLOC;

PageAlloc::PageAlloc() :bitmap(nullptr) {}

void PageAlloc::init(bitmap_t *bitmap) {
    this->bitmap = bitmap;
}

// 这里还是一个bit一个bit的操作，我知道这样很没有效率
// 我没有找到一个合适的代码用来移植，另外就是这里这样做的效率还可以接受
// 要我自己写的话，也同样不太行
// 如果你相信自己的能力，你来改进一下这个函数
// 一次操作64个bit可以让这个代码的效率提高64倍
// 但是同样的复杂度也放在那了
static long bit_find_clear_range(bitmap_t *bitmap, size_t bit_count) {
    long prev = -1;
    size_t count = 0;
    uint8_t *bitmap_data = (uint8_t *)(bitmap + 1);
    for(size_t i = 0; i < bitmap->bit_count; ++i) {
        if(bit_test(bitmap_data, i)) {
            prev = i; count = 0;
        } else if(++count == bit_count) return prev + 1;
    }
    return -1;
}

uint64_t PageAlloc::alloc_pages(size_t page_count) {
    bitmap_t *bitmap = this->bitmap;
    for(bitmap_t *bitmap = this->bitmap; bitmap; bitmap = bitmap->prev) {
        long start = bit_find_clear_range(bitmap, page_count);
        if(start == -1) continue;
        bit_nset((uint8_t *)(bitmap + 1), start, start + page_count - 1);
        //return (uint8_t *)bitmap + start * PAGE_SIZE;
        // 虽然可以直接返回虚拟地址，但是调用的地方太多了
        // 要把调用的地方全改一遍还是算了，这里就再把虚拟地址转回物理地址返回吧
        // 为了兼容旧代码
        void *virt_addr = (uint8_t *)bitmap + start * PAGE_SIZE;
        return convert_virtual_to_physical((uint64_t)virt_addr);
    }
    return 0;
}

void PageAlloc::free_pages(uint64_t addr, size_t page_count) {
    for(size_t i = 0; i < page_count; ++i) {
        this->free_page(addr + i * PAGE_SIZE);
    }
}

void PageAlloc::free_page(uint64_t addr) {
    void *page = (void *)convert_physical_to_virtual(addr);
    for(bitmap_t *bitmap = this->bitmap; bitmap; bitmap = bitmap->prev) {
        if(page < bitmap) continue;
        if((uint8_t *)bitmap + bitmap->bit_count * PAGE_SIZE <= page) continue;
        long bit = ((uint64_t)page - (uint64_t)bitmap) / PAGE_SIZE;
        uint8_t *bitmap_data = (uint8_t *)(bitmap + 1);
        if(!bit_test(bitmap_data, bit)) break;
        bit_clear(bitmap_data, bit);
        return;
    }
    // 1. 找不到管理page的位图（地址不在任何管理区域）
    // 2. 检测到双重释放（页面已是空闲状态）
    while(1) asm volatile("hlt");
}
