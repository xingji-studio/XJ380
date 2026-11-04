// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <cassert>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <elf.h>
#include <map>
#include <string>
#include <vector>

using std::min;
using std::max;
#define PAGE_SIZE uint64_t(4096)
#define PAGE_MASK (~(PAGE_SIZE - 1))
#define PADDING_DOWN(value, size) ((value) & ~((size) - 1))
#define PADDING_UP(value, size) (((value) + (size) - 1) & ~((size) - 1))
static constexpr uint64_t PTE_PRESENT = 1, PTE_WRITEABLE = 2, PTE_USER = 4;
static constexpr uint64_t USER_DYN_MAIN_BASE = 0x40000000, USER_INTERP_BASE = 0x60000000;
static constexpr unsigned VMA_READ = 1, VMA_WRITE = 2, VMA_EXEC = 4, VMA_TYPE_ANON = 1;
static constexpr int EOK = 0;
struct Mapping { uint64_t physical, flags; };
struct page_directory_t { std::map<uint64_t, Mapping> pages; };
struct vma_t
{
    uint64_t vm_start = 0, vm_end = 0;
    unsigned vm_flags = 0, vm_type = 0;
    char *vm_name = nullptr;
};
struct process_control_block
{
    page_directory_t *pagedir;
    char name[32] = "test-image";
    std::vector<vma_t *> vma_manager;
    bool linux_abi = false;
    uint64_t load_start = 0, aux_phdr = 0, aux_phent = 0, aux_phnum = 0, aux_base = 0;
    uint64_t aux_entry = 0, aux_execfn = 0, elf_size = 0;
    void *elf_file = nullptr;
    explicit process_control_block(page_directory_t *directory) : pagedir(directory) {}
};
using pcb_t = process_control_block *;
struct task { pcb_t parent_group; };
using tcb_t = task *;
struct File { std::vector<uint8_t> bytes; uint64_t size; };
using vfs_node_t = File *;
static page_directory_t parent, unrelated;
static process_control_block caller{&parent};
static task loader{&caller};
static page_directory_t *active = &parent;
static bool interrupts_enabled = true;
static unsigned scheduler_depth, preemptions, lazy_faults;
static int missing_page = -1;
static std::map<std::string, File> files;
static std::map<uint64_t, uint64_t> owned_frames;
static tcb_t get_current_task() { return &loader; }
static bool check_user_overflow(uint64_t address, uint64_t size)
{ return address >= (uint64_t(1) << 47) || size > (uint64_t(1) << 47) - address; }
static void preempt()
{
    assert(interrupts_enabled && scheduler_depth == 0 && active == caller.pagedir);
    active = &unrelated;
    // A timer resumes this loader's own TCB and therefore its parent CR3.
    active = loader.parent_group->pagedir;
    ++preemptions;
}
static uint64_t alloc_frames(uint64_t pages)
{
    preempt();
    uint64_t physical = reinterpret_cast<uintptr_t>(std::aligned_alloc(PAGE_SIZE, pages * PAGE_SIZE));
    if (physical) owned_frames[physical] = pages;
    return physical;
}
static void free_frames(uint64_t physical, uint64_t pages)
{
    preempt();
    assert(owned_frames.at(physical) == pages && owned_frames.erase(physical) == 1);
    std::free(reinterpret_cast<void *>(physical));
}
static uint64_t virt_to_phys(uint64_t address) { return address; }
static void *phys_to_virt(uint64_t physical) { return reinterpret_cast<void *>(physical); }
static uint64_t translate_address(page_directory_t *directory, uint64_t address)
{
    preempt();
    auto found = directory->pages.find(address & PAGE_MASK);
    return found == directory->pages.end() ? 0 : found->second.physical + (address & (PAGE_SIZE - 1));
}
static bool page_table_get_flags(page_directory_t *directory, uint64_t address, uint64_t *flags)
{
    auto found = directory->pages.find(address & PAGE_MASK);
    if (found == directory->pages.end()) return false;
    *flags = found->second.flags;
    return true;
}
static int lazy_tryalloc(pcb_t, uint64_t) { ++lazy_faults; return -ENOMEM; }
#include <mm/uaccess.h>

static void page_map_range_to_random(page_directory_t *directory, uint64_t address, uint64_t length, uint64_t flags)
{
    assert(directory != &parent && directory != &unrelated);
    for (uint64_t offset = 0; offset < length; offset += PAGE_SIZE)
    {
        preempt();
        if (int(offset / PAGE_SIZE) == missing_page) continue;
        auto old = directory->pages.find(address + offset);
        if (old != directory->pages.end()) free_frames(old->second.physical, 1);
        uint64_t physical = alloc_frames(1);
        assert(physical);
        // Poison pages so the production zeroing path, including segment gaps
        // and unaligned BSS, is verified rather than supplied by this mock.
        std::memset(phys_to_virt(physical), 0xa5, PAGE_SIZE);
        directory->pages[address + offset] = {physical, flags};
    }
}
static vma_t *vma_alloc() { preempt(); return new vma_t; }
static void vma_insert(std::vector<vma_t *> *manager, vma_t *vma) { preempt(); manager->push_back(vma); }
static File *vfs_open(const char *path)
{ preempt(); auto found = files.find(path); return found == files.end() ? nullptr : &found->second; }
static void vfs_close(File *) { preempt(); }
static size_t vfs_read(File *file, uint8_t *out, size_t offset, size_t length)
{ preempt(); assert(offset + length <= file->size); std::memcpy(out, file->bytes.data() + offset, length); return length; }
static void write_serial_fmt(const char *, ...) { preempt(); }
static void pr_warn(const char *) { preempt(); }
#include "production.inc"

static File executable(bool dynamic = false, const char *interpreter = nullptr)
{
    File file{std::vector<uint8_t>(3 * PAGE_SIZE), 3 * PAGE_SIZE};
    auto *header = reinterpret_cast<Elf64_Ehdr *>(file.bytes.data());
    std::memcpy(header->e_ident, ELFMAG, SELFMAG);
    header->e_type = dynamic ? ET_DYN : ET_EXEC;
    header->e_phoff = sizeof(*header);
    header->e_phentsize = sizeof(Elf64_Phdr);
    header->e_phnum = interpreter ? 2 : 1;
    uint64_t address = dynamic ? 0x13 : 0x400013;
    header->e_entry = address + 32;
    auto *program = reinterpret_cast<Elf64_Phdr *>(file.bytes.data() + header->e_phoff);
    program[0].p_type = PT_LOAD;
    program[0].p_flags = PF_R | PF_W | PF_X;
    program[0].p_offset = PAGE_SIZE;
    program[0].p_vaddr = address;
    program[0].p_filesz = PAGE_SIZE + 137;
    program[0].p_memsz = 3 * PAGE_SIZE + 29;
    for (uint64_t i = 0; i < program[0].p_filesz; ++i) file.bytes[PAGE_SIZE + i] = uint8_t(i * 7 + 3);
    if (interpreter)
    {
        program[1].p_type = PT_INTERP;
        program[1].p_offset = 512;
        program[1].p_filesz = std::strlen(interpreter) + 1;
        std::memcpy(file.bytes.data() + 512, interpreter, program[1].p_filesz);
    }
    return file;
}
static void release(process_control_block &process)
{
    for (auto &mapping : process.pagedir->pages) free_frames(mapping.second.physical, 1);
    process.pagedir->pages.clear();
    for (auto *vma : process.vma_manager) { std::free(vma->vm_name); delete vma; }
    process.vma_manager.clear();
}
static void check_image(process_control_block &process, uint64_t bias, const File &file)
{
    auto *header = reinterpret_cast<const Elf64_Ehdr *>(file.bytes.data());
    auto *program = reinterpret_cast<const Elf64_Phdr *>(file.bytes.data() + header->e_phoff);
    uint64_t start = bias + program[0].p_vaddr;
    uint64_t page_start = start & PAGE_MASK;
    uint64_t page_end = PADDING_UP(start + program[0].p_memsz, PAGE_SIZE);
    for (uint64_t address = page_start; address < page_end; ++address)
    {
        auto page = process.pagedir->pages.at(address & PAGE_MASK);
        uint8_t actual = static_cast<uint8_t *>(phys_to_virt(page.physical))[address & (PAGE_SIZE - 1)];
        uint8_t expected = address >= start && address < start + program[0].p_filesz ?
                           file.bytes[program[0].p_offset + address - start] : 0;
        assert(actual == expected);
    }
}
int main()
{
    // Identical parent virtual addresses must remain untouched, even while
    // every mapping/translation/allocation simulates a timer task switch.
    uint64_t parent_page = alloc_frames(1);
    std::memset(phys_to_virt(parent_page), 0x5a, PAGE_SIZE);
    parent.pages[0x400000] = {parent_page, PTE_PRESENT | PTE_USER | PTE_WRITEABLE};
    files["/main"] = executable();
    page_directory_t image;
    process_control_block process{&image};
    char path[] = "/main";
    assert(parse_elf_file(path, &process) == 0x400033);
    assert(process.aux_entry == 0x400033 && process.aux_phnum == 1 && process.load_start == 0x400000);
    check_image(process, 0, files.at(path));
    assert(std::all_of(static_cast<uint8_t *>(phys_to_virt(parent_page)),
                       static_cast<uint8_t *>(phys_to_virt(parent_page)) + PAGE_SIZE,
                       [](uint8_t byte) { return byte == 0x5a; }));
    release(process);

    files["/main"] = executable(true, "/ld.so");
    files["/ld.so"] = executable(true);
    assert(parse_elf_file(path, &process) == USER_INTERP_BASE + 0x33);
    assert(process.linux_abi && process.aux_base == USER_INTERP_BASE &&
           process.aux_entry == USER_DYN_MAIN_BASE + 0x33 && process.aux_phnum == 2);
    check_image(process, USER_DYN_MAIN_BASE, files.at(path));
    check_image(process, USER_INTERP_BASE, files.at("/ld.so"));
    release(process);

    files["/main"] = executable();
    missing_page = 1;
    assert(int64_t(parse_elf_file(path, &process)) == -ENOMEM);
    assert(lazy_faults == 0); // Missing child mappings cannot fault into the parent image.
    release(process);
    missing_page = -1;
    auto *header = reinterpret_cast<Elf64_Ehdr *>(files.at(path).bytes.data());
    auto *program = reinterpret_cast<Elf64_Phdr *>(files.at(path).bytes.data() + header->e_phoff);
    program[0].p_filesz = program[0].p_memsz + 1;
    assert(int64_t(parse_elf_file(path, &process)) == -ENOEXEC && image.pages.empty());
    assert(active == &parent && interrupts_enabled && scheduler_depth == 0 && preemptions > 50);
    release(caller);
    assert(owned_frames.empty());
    puts("ELF explicit target pages, simulated CR3 restore, BSS, interpreter and failed-map cleanup passed");
}
