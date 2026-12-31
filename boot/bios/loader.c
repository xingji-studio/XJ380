// XJ380 BIOS stage two. Only the EDD thunk crosses back into real mode.
// The boot structures, direct map and kernel entry ABI match bootx64.c.
#include "../../include/efi/bios_boot.h"
#include "../../kernel/build_settings.h"
#include <boot.h>
#include <elf.h>
#include <fbc.h>

#define MiB          (1ULL << 20)
#define DIRECT       0xffff800000000000ULL
#define KERNEL       0xffffffff80000000ULL
#define IMAGE        (132 * MiB)
#define IMAGE_MAX    (64 * MiB)
#define PACKAGES     (IMAGE + IMAGE_MAX)
#define STACK_END    (132 * MiB)
#define MAX_RAM      (64ULL << 30)
#define HEADER       ((const XJ_BIOS_HEADER *)0x7c00)
#define CONFIG       ((BOOT_CONFIG *)0x100000)
#define FB           ((struct FrameBufferConfig *)0x110000)
#define EMPTY_SYSTEM ((struct EFI_SYSTEM_TABLE *)0x111000)
#define MAP          ((EfiMemoryDesc *)0x120000)
#define BOUNCE       ((UINT8 *)0x20000)
#define SECTOR       ((UINT8 *)0x130000)
#define FAT          ((UINT8 *)0x140000)

_Static_assert(sizeof(XJ_BIOS_HEADER) == 86, "BIOS bootstrap layout");
_Static_assert(MAX_CPU_NUM *STACK_SIZE <= 64 * MiB, "AP stack reservation");
extern int  bios_read(UINT64 lba, unsigned blocks);
extern void enter_kernel(void *, void *, void *, UINT64, UINT64) __attribute__((noreturn));

static void port(UINT16 address, UINT8 value)
{
    __asm__ volatile("outb %0,%1" : : "a"(value), "Nd"(address));
}

static void log_line(const char *message)
{
    for (; *message; ++message)
    {
        UINT8 ready;
        for (unsigned i = 0; i < 100000; ++i)
        {
            __asm__ volatile("inb %1,%0" : "=a"(ready) : "Nd"((UINT16)0x3fd));
            if (ready & 32) break;
        }
        port(0x3f8, *message);
    }
    port(0x3f8, '\n');
}

static int video_ready;

__attribute__((noreturn)) static void stop(const char *message)
{
    log_line(message);
    // Give a local operator a visible error even without a serial port.
    if (video_ready)
    {
        volatile UINT32 *p = (volatile UINT32 *)FB->frame_buffer;
        for (unsigned i = 0; i < FB->horizontal_resolution * 8; ++i)
            p[i] = 0x00ff2020;
    }
    for (;;)
        __asm__ volatile("cli; hlt");
}

static int equal(const void *a, const void *b, unsigned bytes)
{
    for (unsigned i = 0; i < bytes; ++i)
        if (((const UINT8 *)a)[i] != ((const UINT8 *)b)[i]) return 0;
    return 1;
}

static UINT16 le16(const UINT8 *p)
{
    return (UINT16)(p[0] | p[1] << 8);
}

static UINT32 le32(const UINT8 *p)
{
    return xj_root_binding_le32(p);
}

static void read_disk(UINT64 lba, void *buffer, UINT32 bytes)
{
    UINT8   *p     = buffer;
    unsigned block = HEADER->block_bytes;
    while (bytes)
    {
        unsigned n     = min(bytes, 0xf000U);
        unsigned count = (n + block - 1) / block;
        if (bios_read(lba, count)) stop("BIOS: EDD read failed");
        const UINT8 *src    = BOUNCE;
        UINT64       length = n;
        __asm__ volatile("rep movsb" : "+D"(p), "+S"(src), "+c"(length) : : "memory");
        bytes -= n;
        lba   += count;
    }
}

static void video(void)
{
    const UINT8 *v      = (const UINT8 *)0x2200;
    int          linear = le16((const UINT8 *)0x2004) >= 0x300 && le16(v + 50);
    const UINT8 *mask   = v + (linear ? 54 : 31);
    unsigned     pitch  = le16(v + (linear ? 50 : 16));
    unsigned     width = le16(v + 18), height = le16(v + 20);
    if (!le32(v + 40) || pitch < width * 4 || pitch % 4 || mask[0] != 8 || mask[2] != 8 || mask[4] != 8 ||
        mask[3] != 8 || !((mask[1] == 0 && mask[5] == 16) || (mask[1] == 16 && mask[5] == 0)))
        stop("BIOS: unsupported VBE framebuffer");
    *FB =
        (struct FrameBufferConfig){(UINT8 *)(DIRECT + le32(v + 40)), pitch / 4, width, height, mask[1] ? kBGRR : kRGBR};
}

typedef struct __attribute__((packed))
{
    UINT64 start, bytes;
    UINT32 type, attributes;
} E820;

static void region(unsigned type, UINT64 start, UINT64 end)
{
    if (start >= end) return;
    MEMORY_MAP    *map    = &CONFIG->MemoryMap;
    EfiMemoryDesc *entry  = (EfiMemoryDesc *)((UINT8 *)MAP + map->MapSize);
    entry->Type           = type;
    entry->PhysicalStart  = start;
    entry->NumberOfPages  = (end - start) >> 12;
    map->MapSize         += sizeof(*entry);
}

// A BIOS may put 64-bit PCI BARs far above installed RAM, including in a
// different PML4 slot. Existing drivers access MMIO via phys_to_virt().
// Keep the first 64 GiB on 2 MiB leaves, just like the bootstrap. Allocate
// any additional page directories above the live packages, never in the heap.
static void cpuid_ext(UINT32 leaf, UINT32 *a, UINT32 *d)
{
    UINT32 b, c;
    __asm__ volatile("cpuid" : "=a"(*a), "=b"(b), "=c"(c), "=d"(*d) : "a"(leaf), "c"(0));
}

static void high_devices(UINT64 storage, unsigned gib, int huge)
{
    UINT64 *pml4 = (UINT64 *)0x30000, *pdp = (UINT64 *)0x31000;
    for (unsigned i = MAX_RAM >> 30; i < gib; ++i)
    {
        if (!(i % 512))
        {
            pdp                  = (UINT64 *)storage;
            storage             += 4096;
            pml4[256 + i / 512]  = (UINT64)pdp | 3;
        }
        if (huge)
            pdp[i % 512] = ((UINT64)i << 30) | 0x83;
        else
        {
            UINT64 *pd  = (UINT64 *)storage;
            storage    += 4096;
            for (unsigned j = 0; j < 512; ++j)
                pd[j] = ((UINT64)i << 30) | ((UINT64)j << 21) | 0x83;
            pdp[i % 512] = (UINT64)pd | 3;
        }
    }
}

// Never offer a firmware hole, the bootstrap or a live package to init_frame.
// E820 may be unsorted. Reject overlapping usable ranges or a reserved hole
// inside the fixed staging area before copying anything above 1 MiB.
static void memory(UINT64 needed)
{
    UINT32 limit, a, d;
    cpuid_ext(0x80000000, &limit, &d);
    cpuid_ext(0x80000001, &a, &d);
    int huge = (d >> 26) & 1;
    a        = 36;
    if (limit >= 0x80000008) cpuid_ext(0x80000008, &a, &d);
    unsigned width = a & 255;
    if (width < 36 || width > 52) stop("BIOS: invalid physical address width");
    unsigned gib       = 1U << (min(width, huge ? 44U : 41U) - 30);
    unsigned tables    = (gib - 1) / 512 + (huge ? 0 : gib - (MAX_RAM >> 30));
    UINT64   storage   = needed;
    needed            += (UINT64)tables * 4096;
    const E820 *map    = (const E820 *)0x1000;
    unsigned    count  = (*(volatile UINT16 *)0x1c00 - 0x1000) / sizeof(E820);
    int         low = 0, high = 0;
    for (unsigned i = 0; i < count; ++i)
    {
        if (!map[i].bytes) continue;
        UINT64 start = map[i].start, end = start + map[i].bytes;
        if (end <= start) stop("BIOS: invalid E820");
        if (map[i].type != 1)
        {
            if (start < needed && end > MiB) stop("BIOS: reserved bootstrap memory");
            continue;
        }
        if (start <= 0x8000 && end >= 0x80000) low = 1;
        if (start <= MiB && end >= needed) high = 1;
        for (unsigned j = 0; j < count; ++j)
            if (i != j && map[j].bytes && start < map[j].start + map[j].bytes && map[j].start < end)
                stop("BIOS: overlapping E820");
    }
    if (!low || !high) stop("BIOS: insufficient contiguous low RAM");
    xmemset(CONFIG, 0, MiB);
    CONFIG->MemoryMap.Buffer            = MAP;
    CONFIG->MemoryMap.DescriptorSize    = sizeof(*MAP);
    CONFIG->MemoryMap.DescriptorVersion = 1;
    region(2, 0x8000, 0x80000);
    region(2, MiB, IMAGE);
    // The file staging buffer is dead when the kernel starts allocating.
    region(7, IMAGE, PACKAGES);
    region(2, PACKAGES, needed);
    for (unsigned i = 0; i < count; ++i)
    {
        if (map[i].type != 1 || map[i].start >= MAX_RAM) continue;
        UINT64 first = max(needed, (map[i].start + 4095) & ~4095ULL);
        UINT64 end   = min(MAX_RAM, map[i].start + map[i].bytes) & ~4095ULL;
        region(7, first, end);
    }
    // Extend the bootstrap direct map with 2 MiB supervisor pages.
    UINT64 *pdp = (UINT64 *)0x31000;
    for (unsigned i = 4; i < MAX_RAM >> 30; ++i)
    {
        UINT64 *pd = (UINT64 *)(0x34000ULL + i * 4096);
        for (unsigned j = 0; j < 512; ++j)
            pd[j] = ((UINT64)i << 30) | ((UINT64)j << 21) | 0x83;
        pdp[i] = (UINT64)pd | 3;
    }
    high_devices(storage, gib, huge);
    CONFIG->saved_mtrrs = (void *)0x150000;
    for (unsigned i = 0; i < MAX_CPU_NUM; ++i)
        CONFIG->temp_stack[i] = (void *)(DIRECT + 66 * MiB + i * STACK_SIZE);
}

static int checksum(const UINT8 *p, unsigned bytes)
{
    UINT8 sum = 0;
    while (bytes--)
        sum += *p++;
    return !sum;
}

static const UINT8 *rsdp(UINT64 start, UINT64 end)
{
    for (UINT64 address = start; address + 20 <= end; address += 16)
    {
        const UINT8 *p = (const UINT8 *)address;
        if (equal(p, "RSD PTR ", 8) && checksum(p, 20) && (p[15] < 2 || (le32(p + 20) == 36 && checksum(p, 36))))
            return p;
    }
    return 0;
}

static int table_ok(const UINT8 *p)
{
    if (!(UINT64)p || (UINT64)p > MAX_RAM - 36) return 0;
    unsigned bytes = le32(p + 4);
    return bytes >= 36 && bytes <= MiB && (UINT64)p <= MAX_RAM - bytes && checksum(p, bytes);
}

static void acpi(void)
{
    UINT64       ebda = (UINT64) * (volatile UINT16 *)0x40e << 4;
    const UINT8 *r    = ebda >= 0x80000 && ebda <= 0x9fc00 ? rsdp(ebda, ebda + 1024) : 0;
    if (!r) r = rsdp(0xe0000, 0x100000);
    if (!r) stop("BIOS: ACPI RSDP missing");
    CONFIG->acpi_rsdp    = (UINT64)r;
    CONFIG->boot_flags  |= BOOT_FLAG_ACPI_ROOT;
    CONFIG->is_qemu      = equal(r + 9, "BOCHS", 5);
    UINT64       xsdt    = r[15] >= 2 ? xj_root_binding_le64(r + 24) : 0;
    const UINT8 *root    = (const UINT8 *)(xsdt ? xsdt : le32(r + 16));
    unsigned     stride  = xsdt ? 8 : 4;
    if (!table_ok(root) || !equal(root, xsdt ? "XSDT" : "RSDT", 4) || (le32(root + 4) - 36) % stride)
        stop("BIOS: ACPI directory invalid");
    for (unsigned i = 36; i < le32(root + 4); i += stride)
    {
        UINT64       address = xsdt ? xj_root_binding_le64(root + i) : le32(root + i);
        const UINT8 *t       = (const UINT8 *)address;
        if (!table_ok(t)) continue;
        if (equal(t, "FACP", 4)) CONFIG->FADT = address;
        if (equal(t, "HPET", 4) && le32(t + 4) >= 56) CONFIG->HPET = address;
        if (equal(t, "APIC", 4) && le32(t + 4) >= 44) CONFIG->MADT = address;
        if (equal(t, "MCFG", 4)) CONFIG->MCFG = address;
    }
    if (!CONFIG->MADT || !CONFIG->HPET) stop("BIOS: APIC and HPET required");
}

// Installed media use the same vendor files as EFI. Follow bounded FAT32
// chains, including fragmented kernels, without trusting a cached file LBA.
typedef struct
{
    UINT32 fat, data, count, cluster_sectors, cached;
} Volume;

static UINT32 next(Volume *v, UINT32 cluster)
{
    UINT32 sector = v->fat + cluster / 128;
    if (v->cached != sector)
    {
        read_disk(HEADER->esp_lba + sector, FAT, 512);
        v->cached = sector;
    }
    return le32(FAT + cluster % 128 * 4) & 0xfffffff;
}

static UINT64 cluster_lba(const Volume *v, UINT32 cluster)
{
    if (cluster < 2 || cluster - 2 >= v->count) stop("BIOS: invalid FAT cluster");
    return HEADER->esp_lba + v->data + (cluster - 2) * v->cluster_sectors;
}

static UINT32 lookup(Volume *v, UINT32 dir, const char *name, UINT32 *bytes)
{
    for (unsigned hop = 0; hop < min(v->count, 1024U) && dir < 0xffffff8; ++hop)
    {
        UINT64 lba = cluster_lba(v, dir);
        for (unsigned i = 0; i < v->cluster_sectors; ++i)
        {
            read_disk(lba + i, SECTOR, 512);
            for (const UINT8 *p = SECTOR; p < SECTOR + 512; p += 32)
            {
                if (!*p) return 0;
                if (*p == 0xe5 || (p[11] & 8) || !!(p[11] & 16) != !bytes || !equal(p, name, 11)) continue;
                if (bytes) *bytes = le32(p + 28);
                return ((UINT32)le16(p + 20) << 16) | le16(p + 26);
            }
        }
        dir = next(v, dir);
    }
    return 0;
}

static void file(Volume *v, UINT32 cluster, void *output, UINT32 bytes)
{
    UINT8 *p = output;
    while (bytes)
    {
        UINT64   lba = cluster_lba(v, cluster);
        unsigned run = 0;
        do
        {
            run             += v->cluster_sectors * 512;
            UINT32 previous  = cluster;
            cluster          = next(v, cluster);
            if (cluster != previous + 1) break;
            if (cluster - 2 >= v->count) stop("BIOS: FAT run overflow");
        } while (run < bytes && run < 0xf000);
        run = min(run, bytes);
        read_disk(lba, p, run);
        p     += run;
        bytes -= run;
    }
    if (cluster < 0xffffff8) stop("BIOS: incorrect FAT chain length");
}

// The MBR chooses a physical FAT volume. Match its identity here before
// trusting its kernel. The kernel revalidates all GPT copies and root UUID.
static int bound_esp(const XJ_ROOT_BINDING *binding)
{
    if (xj_root_binding_is_mbr(binding))
    {
        read_disk(0, SECTOR, 512);
        return xj_root_binding_matches_mbr(binding, SECTOR) && HEADER->esp_lba == le32(binding->bytes + 52) &&
               HEADER->esp_blocks == le32(binding->bytes + 56);
    }
    read_disk(1, SECTOR, 512);
    UINT64 start = xj_root_binding_le64(SECTOR + 72);
    UINT32 count = le32(SECTOR + 80);
    if (!equal(SECTOR, "EFI PART", 8) || !equal(SECTOR + 56, binding->bytes + 16, 16) || start < 2 ||
        start > (1ULL << 48) - 32 || !count || count > 128 || le32(SECTOR + 84) != 128)
        return 0;
    for (unsigned i = 0; i < count; ++i)
    {
        if (!(i % 4)) read_disk(start + i / 4, SECTOR, 512);
        const UINT8 *slot = SECTOR + (i % 4) * 128;
        if (equal(slot + 16, binding->bytes + 48, 16))
            return xj_root_binding_le64(slot + 32) == HEADER->esp_lba &&
                   xj_root_binding_le64(slot + 40) == HEADER->esp_lba + HEADER->esp_blocks - 1;
    }
    return 0;
}

static UINT32 installed(void)
{
    if (HEADER->block_bytes != 512 || HEADER->esp_lba > (1ULL << 48)) stop("BIOS: invalid ESP bounds");
    read_disk(HEADER->esp_lba, SECTOR, 512);
    UINT32 total = le32(SECTOR + 32), fat_bytes = le32(SECTOR + 36), dir = le32(SECTOR + 44);
    Volume v = {.fat = le16(SECTOR + 14), .cluster_sectors = SECTOR[13]};
    if (le16(SECTOR + 510) != 0xaa55 || le16(SECTOR + 11) != 512 || !v.cluster_sectors || v.cluster_sectors > 128 ||
        (v.cluster_sectors & (v.cluster_sectors - 1)) || !v.fat || !fat_bytes || SECTOR[16] != 2 ||
        total > HEADER->esp_blocks || HEADER->stage_lba != HEADER->esp_lba + total ||
        HEADER->esp_blocks - total < XJ_BIOS_STAGE_BYTES / 512 || v.fat + 2ULL * fat_bytes >= total)
        stop("BIOS: bad FAT32 boot volume");
    v.data  = v.fat + 2 * fat_bytes;
    v.count = (total - v.data) / v.cluster_sectors;
    if (v.count < 65525 || v.count >= 0xffffff0 || v.count + 2 > 128ULL * fat_bytes)
        stop("BIOS: invalid FAT32 geometry");
    UINT32           efi     = lookup(&v, dir, "EFI        ", 0);
    UINT32           vendor  = lookup(&v, efi, "XJ380      ", 0);
    UINT32           bytes   = 0;
    UINT32           cluster = lookup(&v, vendor, "ROOT    BIN", &bytes);
    XJ_ROOT_BINDING *binding = &CONFIG->root_binding;
    if (bytes != sizeof(*binding)) stop("BIOS: missing root.bin");
    file(&v, cluster, binding, bytes);
    if (!xj_root_binding_valid(binding) || !bound_esp(binding)) stop("BIOS: bad root.bin or ESP");
    cluster = lookup(&v, vendor, "KERNEL  KRL", &bytes);
    if (cluster)
        CONFIG->boot_flags |= BOOT_FLAG_ESP_KERNEL_VERIFIED;
    else
    {
        UINT32 system = lookup(&v, dir, "SYSTEM     ", 0);
        cluster       = lookup(&v, system, "KERNEL  KRL", &bytes);
    }
    if (!cluster || !bytes || bytes > IMAGE_MAX) stop("BIOS: kernel missing or too large");
    file(&v, cluster, (void *)IMAGE, bytes);
    if (!xj_root_binding_kernel_matches(binding, (void *)IMAGE, bytes)) stop("BIOS: kernel checksum mismatch");
    CONFIG->boot_flags |= BOOT_FLAG_BOUND_ROOT;
    log_line("BIOS: root binding and kernel verified");
    return bytes;
}

static void iso_file(unsigned index, UINT64 dest)
{
    XJ_BIOS_FILE f = HEADER->files[index];
    if (f.block < 16 || !f.bytes) stop("BIOS: missing ISO file");
    read_disk((UINT64)f.block * (2048 / HEADER->block_bytes), (void *)dest, f.bytes);
    // IEEE CRC32 for mastering errors. Native package/ESP checks still run.
    UINT32  crc   = ~0U;
    UINT32 *table = (UINT32 *)FAT;
    for (unsigned i = 0; i < 256; ++i)
    {
        UINT32 v = i;
        for (unsigned j = 0; j < 8; ++j)
            v = (v >> 1) ^ ((v & 1) ? 0xedb88320U : 0);
        table[i] = v;
    }
    for (unsigned i = 0; i < f.bytes; ++i)
        crc = (crc >> 8) ^ table[(crc ^ ((UINT8 *)dest)[i]) & 255];
    if (~crc != f.crc) stop("BIOS: ISO file checksum mismatch");
}

static UINT32 installer(UINT64 index)
{
    BOOT_CONFIG          *c  = CONFIG;
    XJ_INSTALLER_HANDOFF *h  = &c->installer_handoff;
    c->boot_flags           |= BOOT_FLAG_INSTALLER | BOOT_FLAG_INSTALLER_HANDOFF | BOOT_FLAG_SHOW_PROGRESS |
                     BOOT_FLAG_DISABLE_KMOD | BOOT_FLAG_SAFE_STORAGE_IO;
    h->magic                 = XJ_INSTALLER_HANDOFF_MAGIC;
    h->version               = XJ_INSTALLER_HANDOFF_VERSION;
    h->bytes                 = sizeof(*h);
    h->loader_image_physical = 0x8000;
    h->loader_image_bytes    = XJ_BIOS_STAGE_BYTES;
    h->root_format           = XJ_INSTALLER_FORMAT_PAK1;
    h->system_profile        = XJ_INSTALLER_PROFILE_STREAM_INDEX;
    h->source.status         = XJ_INSTALLER_SOURCE_UNSUPPORTED; // Native drivers resolve the BIOS medium.
    c->installer_root_pak = h->root.physical = PACKAGES;
    c->installer_root_pak_size = h->root.bytes = HEADER->files[1].bytes;
    h->root.pages                              = (h->root.bytes + 4095) / 4096;
    c->system_payload_pak = h->system.physical = index;
    c->system_payload_pak_size = h->system.bytes = HEADER->files[2].bytes;
    h->system.pages                              = (h->system.bytes + 4095) / 4096;
    if (!xj_installer_handoff_valid(h) || HEADER->files[0].bytes > IMAGE_MAX) stop("BIOS: installer handoff invalid");
    xmemcpy((UINT8 *)c + XJ_BIOS_BOOT_OFFSET(BOOT_CONFIG), HEADER, sizeof(*HEADER));
    log_line("BIOS: loading installer kernel");
    iso_file(0, IMAGE);
    log_line("BIOS: loading installer root");
    iso_file(1, PACKAGES);
    iso_file(2, index);
    return HEADER->files[0].bytes;
}

static UINT64 load_elf(UINT32 bytes)
{
    const Elf64_Ehdr *e = (const Elf64_Ehdr *)IMAGE;
    if (bytes < sizeof(*e) || !equal(e->e_ident, "\177ELF\2\1\1", 7) || e->e_type != 2 || e->e_machine != 62 ||
        e->e_phentsize != sizeof(Elf64_Phdr) || e->e_phoff > bytes ||
        e->e_phnum > (bytes - e->e_phoff) / sizeof(Elf64_Phdr))
        stop("BIOS: invalid kernel ELF");
    const Elf64_Phdr *ph    = (const Elf64_Phdr *)(IMAGE + e->e_phoff);
    int               entry = 0;
    for (unsigned i = 0; i < e->e_phnum; ++i)
    {
        const Elf64_Phdr *p = ph + i;
        if (p->p_type != PT_LOAD) continue;
        if (p->p_offset > bytes || p->p_filesz > bytes - p->p_offset || p->p_memsz < p->p_filesz ||
            p->p_vaddr < KERNEL || p->p_vaddr >= KERNEL + IMAGE_MAX || p->p_memsz > KERNEL + IMAGE_MAX - p->p_vaddr)
            stop("BIOS: invalid kernel segment");
        xmemcpy((void *)p->p_vaddr, (void *)(IMAGE + p->p_offset), p->p_filesz);
        xmemset((void *)(p->p_vaddr + p->p_filesz), 0, p->p_memsz - p->p_filesz);
        if (e->e_entry >= p->p_vaddr && e->e_entry - p->p_vaddr < p->p_filesz) entry = 1;
    }
    if (!entry) stop("BIOS: kernel entry missing");
    return e->e_entry;
}

void loader_main(void)
{
    port(0x3f9, 0);
    port(0x3fb, 0x80);
    port(0x3f8, 1);
    port(0x3f9, 0);
    port(0x3fb, 3);
    log_line("XJ380 BIOS x86_64");
    UINT64 index = PACKAGES + ((HEADER->files[1].bytes + 4095ULL) & ~4095ULL);
    UINT64 end   = index + ((HEADER->files[2].bytes + 4095ULL) & ~4095ULL);
    if (end > 2ULL << 30) stop("BIOS: bootstrap too large");
    memory(end);
    video();
    video_ready = 1;
    acpi();
    CONFIG->boot_flags |= BOOT_FLAG_BIOS;
    UINT32 bytes        = HEADER->esp_lba ? installed() : installer(index);
    UINT64 entry        = load_elf(bytes);
    log_line("BIOS: entering KernelMain");
    // A zeroed compatibility object advertises no EFI services or SMBIOS.
    // The kernel's existing power driver then uses ACPI fallback.
    enter_kernel((void *)(DIRECT + (UINT64)FB), EMPTY_SYSTEM, (void *)(DIRECT + (UINT64)CONFIG), entry,
                 DIRECT + STACK_END);
}
