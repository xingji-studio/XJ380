#include <proto.hpp>
#include <elf.h>
#include <errno.h>
#include <mm/hhdm.h>
#include <mm/page.h>
#include <mm/vma.h>
#include <task/pcb.h>
#include <user/vdso.h>

extern "C" const uint8_t _binary_vdso_so_start[];
extern "C" const uint8_t _binary_vdso_so_end[];

static bool vdso_range_valid(uint64_t offset, uint64_t size, uint64_t image_size)
{
    return offset <= image_size && size <= image_size - offset;
}

static bool vdso_copy_to_mapping(page_directory_t *pagedir, uint64_t address, const uint8_t *source, uint64_t size)
{
    while (size != 0)
    {
        uint64_t physical = translate_address(pagedir, address);
        if (physical == 0) return false;

        uint64_t page_remaining = PAGE_SIZE - (address & (PAGE_SIZE - 1));
        uint64_t chunk = size < page_remaining ? size : page_remaining;
        memcpy((void *)phys_to_virt(physical), source, chunk);
        address += chunk;
        source += chunk;
        size -= chunk;
    }
    return true;
}

static bool vdso_zero_mapping(page_directory_t *pagedir, uint64_t address, uint64_t size)
{
    while (size != 0)
    {
        uint64_t physical = translate_address(pagedir, address);
        if (physical == 0) return false;

        uint64_t page_remaining = PAGE_SIZE - (address & (PAGE_SIZE - 1));
        uint64_t chunk = size < page_remaining ? size : page_remaining;
        memset((void *)phys_to_virt(physical), 0, chunk);
        address += chunk;
        size -= chunk;
    }
    return true;
}

int map_linux_vdso(pcb_t process, uint64_t *ehdr_address)
{
    if (process == NULL || process->pagedir == NULL || ehdr_address == NULL) return -EINVAL;

    const uint8_t *image = _binary_vdso_so_start;
    uint64_t image_size = (uint64_t)(_binary_vdso_so_end - _binary_vdso_so_start);
    if (!vdso_range_valid(0, sizeof(Elf64_Ehdr), image_size)) return -ENOEXEC;

    const Elf64_Ehdr *ehdr = (const Elf64_Ehdr *)image;
    if (*(const uint32_t *)ehdr->e_ident != 0x464C457F || ehdr->e_ident[EI_CLASS] != ELFCLASS64 ||
        ehdr->e_ident[EI_DATA] != ELFDATA2LSB || ehdr->e_type != ET_DYN || ehdr->e_machine != EM_X86_64 ||
        ehdr->e_version != EV_CURRENT || ehdr->e_ehsize != sizeof(Elf64_Ehdr) ||
        ehdr->e_phentsize != sizeof(Elf64_Phdr) || ehdr->e_phnum == 0 ||
        !vdso_range_valid(ehdr->e_phoff, (uint64_t)ehdr->e_phnum * sizeof(Elf64_Phdr), image_size))
        return -ENOEXEC;

    const Elf64_Phdr *phdrs = (const Elf64_Phdr *)(image + ehdr->e_phoff);
    uint64_t map_end = 0;
    bool header_is_mapped = false;
    for (uint16_t i = 0; i < ehdr->e_phnum; i++)
    {
        const Elf64_Phdr *phdr = &phdrs[i];
        if (phdr->p_type != PT_LOAD) continue;
        if (phdr->p_filesz > phdr->p_memsz || !vdso_range_valid(phdr->p_offset, phdr->p_filesz, image_size) ||
            phdr->p_vaddr > (uint64_t)-1 - phdr->p_memsz)
            return -ENOEXEC;
        if (phdr->p_offset == 0 && phdr->p_vaddr == 0 && phdr->p_filesz >= sizeof(Elf64_Ehdr))
            header_is_mapped = true;
        uint64_t segment_end = phdr->p_vaddr + phdr->p_memsz;
        if (segment_end > map_end) map_end = segment_end;
    }
    if (!header_is_mapped || map_end == 0 || map_end > (uint64_t)-1 - (PAGE_SIZE - 1)) return -ENOEXEC;

    uint64_t map_size = (map_end + PAGE_SIZE - 1) & PAGE_MASK;
    uint64_t map_address = page_alloc_random(process->pagedir, map_size,
                                             PTE_PRESENT | PTE_WRITEABLE | PTE_USER | PTE_NO_EXECUTE);
    if (map_address == 0) return -ENOMEM;
    if (!vdso_zero_mapping(process->pagedir, map_address, map_size))
    {
        unmap_page_range(process->pagedir, map_address, map_size);
        return -EFAULT;
    }

    for (uint16_t i = 0; i < ehdr->e_phnum; i++)
    {
        const Elf64_Phdr *phdr = &phdrs[i];
        if (phdr->p_type != PT_LOAD || phdr->p_filesz == 0) continue;
        if (!vdso_copy_to_mapping(process->pagedir, map_address + phdr->p_vaddr,
                                  image + phdr->p_offset, phdr->p_filesz))
        {
            unmap_page_range(process->pagedir, map_address, map_size);
            return -EFAULT;
        }
    }

    for (uint64_t page = 0; page < map_size; page += PAGE_SIZE)
    {
        bool executable = false;
        bool writable = false;
        for (uint16_t i = 0; i < ehdr->e_phnum; i++)
        {
            const Elf64_Phdr *phdr = &phdrs[i];
            if (phdr->p_type != PT_LOAD || phdr->p_memsz == 0) continue;
            uint64_t segment_end = phdr->p_vaddr + phdr->p_memsz;
            if (page + PAGE_SIZE <= phdr->p_vaddr || page >= segment_end) continue;
            executable = executable || (phdr->p_flags & PF_X) != 0;
            writable = writable || (phdr->p_flags & PF_W) != 0;
        }

        uint64_t flags = PTE_PRESENT | PTE_USER;
        if (writable) flags |= PTE_WRITEABLE;
        if (!executable) flags |= PTE_NO_EXECUTE;
        if (!page_table_update_flags(process->pagedir, map_address + page, flags))
        {
            unmap_page_range(process->pagedir, map_address, map_size);
            return -EFAULT;
        }
    }

    vma_t *vma = vma_alloc();
    if (vma != NULL)
    {
        vma->vm_start = map_address;
        vma->vm_end = map_address + map_size;
        vma->vm_flags = VMA_READ | VMA_EXEC;
        vma->vm_type = VMA_TYPE_ANON;
        vma->vm_name = strdup("[vdso]");
        vma_insert(&process->vma_manager, vma);
    }

    *ehdr_address = map_address;
    return 0;
}
