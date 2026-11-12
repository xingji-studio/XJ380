// SPDX-License-Identifier: Apache-2.0
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>

constexpr uint64_t PAGE_SIZE = 4096, ENTRY_MASK = 511;
constexpr uint64_t PTE_PRESENT = 1, PTE_WRITEABLE = 2, PTE_USER = 4, PTE_HUGE = 128;
constexpr uint64_t PTE_NO_EXECUTE = 1ULL << 63, PTE_FRAME_ALLOCATED = 1ULL << 62;
constexpr uint64_t PTE_ADDR_MASK = 0x000ffffffffff000ULL;
struct page_table_entry_t { uint64_t value; };
struct page_table_t { page_table_entry_t entries[512]; };
struct page_directory_t { page_table_t *table; };
static std::map<uint64_t, uint64_t> frames;
static int fail_after = -1;
static unsigned tlb_flushes;

static bool check_user_overflow(uint64_t address, uint64_t size)
{
    return address >= (1ULL << 47) || size > (1ULL << 47) - address;
}

static uint64_t alloc_frames(uint64_t count)
{
    if (fail_after == 0) return 0;
    if (fail_after > 0) --fail_after;
    auto physical = reinterpret_cast<uint64_t>(std::aligned_alloc(PAGE_SIZE, count * PAGE_SIZE));
    assert(physical && !(physical & ~PTE_ADDR_MASK));
    std::memset(reinterpret_cast<void *>(physical), 0xa5, count * PAGE_SIZE);
    frames[physical] = count;
    return physical;
}

static void free_frames(uint64_t physical, uint64_t count)
{
    assert(frames.at(physical) == count && frames.erase(physical) == 1);
    std::free(reinterpret_cast<void *>(physical));
}

static void *phys_to_virt(uint64_t physical)
{
    return reinterpret_cast<void *>(physical);
}

static void flush_tlb(uint64_t)
{
    ++tlb_flushes;
}

#include "production.inc"

static void release(page_table_t *table, unsigned level)
{
    for (auto entry : table->entries)
    {
        if (!(entry.value & PTE_PRESENT)) continue;
        assert(!(entry.value & PTE_HUGE));
        uint64_t physical = entry.value & PTE_ADDR_MASK;
        if (level > 1) release(static_cast<page_table_t *>(phys_to_virt(physical)), level - 1);
        else if (entry.value & PTE_FRAME_ALLOCATED) free_frames(physical, 1);
    }
    free_frames(reinterpret_cast<uint64_t>(table), 1);
}

int main()
{
    constexpr uint64_t address = 0x401000;
    constexpr uint64_t flags = PTE_PRESENT | PTE_USER | PTE_WRITEABLE | PTE_NO_EXECUTE | PTE_FRAME_ALLOCATED;
    // Failure at each of the three table levels must undo its partial path,
    // retaining both the original root and the caller-owned data frame.
    for (int failure = 0; failure < 3; ++failure)
    {
        auto *table = static_cast<page_table_t *>(phys_to_virt(alloc_frames(1)));
        page_table_clear(table);
        page_directory_t directory{table};
        uint64_t data = alloc_frames(1);
        auto before = frames;
        fail_after = failure;
        assert(!page_map_new_user_page(&directory, address, data, flags));
        fail_after = -1;
        for (auto entry : table->entries) assert(entry.value == 0);
        assert(frames == before);
        free_frames(data, 1);
        release(table, 4);
    }

    auto *table = static_cast<page_table_t *>(phys_to_virt(alloc_frames(1)));
    page_table_clear(table);
    page_directory_t directory{table};
    uint64_t data = alloc_frames(1), observed = 0;
    assert(page_map_new_user_page(&directory, address, data, flags));
    assert(page_table_get_flags(&directory, address, &observed) && observed == flags);
    assert(page_table_update_flags(&directory, address, PTE_PRESENT | PTE_USER | PTE_NO_EXECUTE));
    assert(page_table_get_flags(&directory, address, &observed));
    assert(observed == (PTE_PRESENT | PTE_USER | PTE_NO_EXECUTE | PTE_FRAME_ALLOCATED));
    assert(page_table_update_flags(&directory, address, PTE_PRESENT | PTE_USER));
    assert(page_table_get_flags(&directory, address, &observed));
    assert(observed == (PTE_PRESENT | PTE_USER | PTE_FRAME_ALLOCATED));

    auto before = frames;
    assert(!page_map_new_user_page(&directory, address, data, flags));
    assert(frames == before);
    assert(!page_map_new_user_page(&directory, 0, data, flags));
    assert(!page_map_new_user_page(&directory, address + 1, data, flags));
    assert(!page_map_new_user_page(&directory, 1ULL << 47, data, flags));
    assert(!page_map_new_user_page(&directory, address + PAGE_SIZE, 0, flags));
    assert(!page_map_new_user_page(&directory, address + PAGE_SIZE, data + 1, flags));
    assert(!page_map_new_user_page(&directory, address + PAGE_SIZE, data, PTE_PRESENT));

    for (uint64_t forbidden : {PTE_HUGE, PTE_NO_EXECUTE})
    {
        table->entries[0].value |= forbidden;
        assert(!page_map_new_user_page(&directory, address + PAGE_SIZE, data, flags));
        table->entries[0].value &= ~forbidden;
    }
    table->entries[0].value &= ~PTE_USER;
    assert(!page_map_new_user_page(&directory, address + PAGE_SIZE, data, flags));
    table->entries[0].value |= PTE_USER;
    assert(frames == before);
    release(table, 4);
    assert(frames.empty() && tlb_flushes == 3);
    puts("EPF checked mapping: intermediate OOM rollback, collisions, NX and frame ownership passed");
}
