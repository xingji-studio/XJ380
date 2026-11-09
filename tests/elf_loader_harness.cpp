// SPDX-License-Identifier: Apache-2.0
#include "native_elf_loader_adapter.h"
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
