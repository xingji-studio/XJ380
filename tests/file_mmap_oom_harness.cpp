// SPDX-License-Identifier: Apache-2.0
#include <array>
#include <cassert>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <sys/mman.h>
#include <sys/types.h>

#define UNUSED(x) (void)(x)
constexpr uint64_t PAGE_SIZE = 4096, PTE_PRESENT = 1, PTE_WRITEABLE = 2, PTE_USER = 4;
constexpr uint64_t PTE_FRAME_ALLOCATED = 1ULL << 62, PTE_NO_EXECUTE = 1ULL << 63;
constexpr uint64_t start = 0x400000000000, length = 2 * PAGE_SIZE;
using vfs_read_t = size_t (*)(void *, void *, size_t, size_t);
using pcb_t = void *;
[[maybe_unused]] static auto *get_current_task()
{
    static struct { pcb_t parent_group; } task{};
    return &task;
}
struct PageDirectory { std::array<uint64_t, 2> pages{}; } directory;
using page_directory_t = PageDirectory;
static int frame_budget, map_budget, frames, reads, read_error, mm_scope;
static uint64_t next_frame;
static unsigned char ram[3][PAGE_SIZE];

struct MmOperationScope
{
    MmOperationScope() { ++mm_scope; }
    ~MmOperationScope() { --mm_scope; }
};

static PageDirectory *get_current_directory() { return &directory; }
[[maybe_unused]] static bool check_user_overflow(uint64_t address, uint64_t size)
{ return address >= (1ULL << 47) || size > (1ULL << 47) - address; }

static uint64_t alloc_frames(size_t count)
{
    assert(count == 1);
    if (!frame_budget) return 0;
    --frame_budget;
    ++frames;
    return ++next_frame * PAGE_SIZE;
}
static void *phys_to_virt(uint64_t frame) { return ram[frame / PAGE_SIZE - 1]; }
[[maybe_unused]] static void free_frames(uint64_t frame, size_t count)
{
    assert(frame && count == 1 && frames);
    --frames;
}
static bool page_map_new_user_page(PageDirectory *target, uint64_t address, uint64_t frame, uint64_t flags)
{
    assert((flags & (PTE_USER | PTE_FRAME_ALLOCATED)) == (PTE_USER | PTE_FRAME_ALLOCATED));
    if (!map_budget) return false;
    --map_budget;
    auto &slot = target->pages.at((address - start) / PAGE_SIZE);
    if (slot) return false;
    slot = frame;
    return true;
}
[[maybe_unused]] static void unmap_page_range(PageDirectory *target, uint64_t address, uint64_t size)
{
    assert(mm_scope > 0);
    for (uint64_t i = 0; i < size; i += PAGE_SIZE)
    {
        auto &slot = target->pages.at((address + i - start) / PAGE_SIZE);
        free_frames(slot, 1);
        slot = 0;
    }
}

// Reproduce the old best-effort contract if general_map still uses it.
[[maybe_unused]] static void page_map_range_to_random(PageDirectory *target, uint64_t address, uint64_t size, uint64_t flags)
{
    for (uint64_t i = 0; i < size; i += PAGE_SIZE)
        if (uint64_t frame = alloc_frames(1))
        {
            memset(phys_to_virt(frame), 0, PAGE_SIZE);
            page_map_new_user_page(target, address + i, frame, flags | PTE_FRAME_ALLOCATED);
        }
}

static size_t read_file(void *, void *dst, size_t offset, size_t bytes)
{
    ++reads;
    assert(reinterpret_cast<uint64_t>(dst) == start && !offset && bytes == length);
    assert(directory.pages[0] && directory.pages[1]);
    assert(ram[0][0] == 0 && ram[1][PAGE_SIZE - 1] == 0);
    return read_error ? size_t(-read_error) : bytes - 1;
}

#include "production.inc"

static void reset(int data, int tables, int error = 0)
{
    directory = {};
    frame_budget = data; map_budget = tables; frames = 0; reads = 0; next_frame = 0; read_error = error;
    memset(ram, 0xab, sizeof(ram));
}

static intptr_t map_file()
{ return reinterpret_cast<intptr_t>(general_map(read_file, nullptr, start, length, PROT_READ, MAP_PRIVATE, 0)); }

int main()
{
    reset(0, 2);
    assert(map_file() == -ENOMEM && !reads && !frames);
    reset(1, 2);
    assert(map_file() == -ENOMEM && !reads && !frames && !directory.pages[0]);
    reset(2, 1);
    assert(map_file() == -ENOMEM && !reads && !frames && !directory.pages[0]);
    reset(2, 2);
    directory.pages[1] = 9 * PAGE_SIZE; // Owned by a different mapping, not rollback.
    assert(map_file() == -ENOMEM && !reads && !frames && !directory.pages[0] && directory.pages[1] == 9 * PAGE_SIZE);
    reset(2, 2, EIO);
    assert(map_file() == -EIO && reads == 1 && !frames && !directory.pages[1]);
    reset(2, 2);
    assert(map_file() == intptr_t(start) && reads == 1 && frames == 2);
}
