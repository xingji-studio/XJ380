// SPDX-License-Identifier: Apache-2.0
// Real loader helper extraction; host substitutes only firmware/file services.
#define size_t BOOT_SIZE_T
#include <boot.h>
#undef size_t
#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

_Static_assert(BOOT_CONFIG_LEGACY_BYTES == 2176, "legacy BOOT_CONFIG prefix changed");
_Static_assert(__builtin_offsetof(BOOT_CONFIG, root_binding) == 2176, "root binding moved");
_Static_assert(sizeof(XJ_ROOT_BINDING) == 96, "disk binding ABI changed");
_Static_assert(BOOT_CONFIG_INSTALLER_HANDOFF_OFFSET == 2272, "handoff offset changed");
_Static_assert(sizeof(XJ_INSTALLER_HANDOFF) == 880, "version 1 handoff ABI changed");

static struct EFI_BOOT_SERVICES services;
static struct EFI_BOOT_SERVICES *BS = &services;
static struct EFI_LOADED_IMAGE_PROTOCOL loaded;
static struct EFI_LOADED_IMAGE_PROTOCOL *LIP = &loaded;
static EFI_HANDLE IM = (void *)1;
static EFI_STATUS open_boot_file(struct EFI_FILE_PROTOCOL *, CHAR16 *, struct EFI_FILE_PROTOCOL **);
static EFI_STATUS boot_file_size(struct EFI_FILE_PROTOCOL *, UINTN *);
#include "installer_loader_helpers.inc"

struct HostHandle
{
    UINT8 path[512];
    UINTN path_bytes;
    int pci, block;
    BOOT_INSTALLER_BLOCK_MEDIA media;
    BOOT_INSTALLER_BLOCK_IO block_io;
    BOOT_INSTALLER_PCI_IO pci_io;
};
static struct HostHandle handles[5];
static unsigned handle_count;
static unsigned pci_bad_location;
static UINT32 host_class = 0x010601;
static void store16(UINT8 *p, UINT16 value) { p[0] = value; p[1] = value >> 8; }
static void store32(UINT8 *p, UINT32 value) { for (unsigned i = 0; i < 4; ++i) p[i] = value >> (8 * i); }
static void store64(UINT8 *p, UINT64 value) { for (unsigned i = 0; i < 8; ++i) p[i] = value >> (8 * i); }
static UINTN add_node(UINT8 *p, UINTN at, UINT8 type, UINT8 subtype, UINT16 bytes)
{
    p[at] = type; p[at + 1] = subtype; store16(p + at + 2, bytes); return at + bytes;
}
static EFI_STATUS EFIAPI host_get_location(void *self, UINTN *segment, UINTN *bus, UINTN *device, UINTN *function)
{
    assert(self == &handles[0].pci_io);
    *segment = 0; *bus = 3; *device = pci_bad_location ? 6 : 5; *function = 2; return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI host_pci_read(void *self, UINT32 width, UINT32 offset, UINTN count, void *out)
{
    assert(self == &handles[0].pci_io && width == 2 && offset == 8 && count == 1);
    *(UINT32 *)out = host_class << 8; return EFI_SUCCESS;
}
static void prefix(struct HostHandle *handle, const UINT8 *path, UINTN bytes)
{
    memcpy(handle->path, path, bytes); add_node(handle->path, bytes, 127, 255, 4);
    handle->path_bytes = bytes + 4;
}
static void setup_source(int cd)
{
    memset(handles, 0, sizeof(handles)); pci_bad_location = 0; host_class = 0x010601;
    UINT8 path[512] = {0};
    UINTN at = add_node(path, 0, 2, 1, 12); store32(path + 4, 0x0a0341d0);
    at = add_node(path, at, 1, 1, 6); path[16] = 2; path[17] = 5;
    prefix(&handles[0], path, at); handles[0].pci = 1;
    handles[0].pci_io.get_location = host_get_location; handles[0].pci_io.read_config = host_pci_read;
    at = add_node(path, at, 3, 0x12, 10); store16(path + 22, 4); store16(path + 24, 0xffff);
    prefix(&handles[1], path, at); handles[1].block = 1;
    handles[1].media.present = 1; handles[1].media.read_only = cd;
    handles[1].media.block_size = cd ? 2048 : 512;
    handles[1].media.last_block = (512ULL << 20) / handles[1].media.block_size - 1;
    handles[1].block_io.media = &handles[1].media;
    UINTN media_at = at;
    if (cd) at = add_node(path, at, 4, 2, 24);
    else { at = add_node(path, at, 4, 1, 42); store32(path + media_at + 4, 1); path[media_at + 40] = path[media_at + 41] = 2; }
    store64(path + media_at + 8, cd ? 32 : 2048); store64(path + media_at + 16, cd ? 1024 : 4096);
    prefix(&handles[2], path, at); handles[2].block = 1;
    handles[2].media.present = handles[2].media.partition = 1;
    handles[2].media.block_size = handles[1].media.block_size;
    handles[2].media.last_block = (cd ? 1024 : 4096) - 1;
    handles[2].block_io.media = &handles[2].media;
    loaded.DeviceHandle = &handles[2]; handle_count = 3;
}
static int guid_equal(const EFI_GUID *a, const EFI_GUID *b) { return memcmp(a, b, sizeof(*a)) == 0; }
static EFI_STATUS EFIAPI host_open_protocol(EFI_HANDLE raw, EFI_GUID *guid, void **out,
                                           EFI_HANDLE agent, EFI_HANDLE controller, UINT32 attributes)
{
    (void)agent; (void)controller; (void)attributes;
    struct HostHandle *h = raw;
    assert(h >= handles && h < handles + handle_count);
    if (guid_equal(guid, &boot_installer_device_path_guid)) *out = h->path;
    else if (guid_equal(guid, &boot_installer_block_io_guid) && h->block) *out = &h->block_io;
    else if (guid_equal(guid, &boot_installer_pci_io_guid) && h->pci) *out = &h->pci_io;
    else return EFI_UNSUPPORTED;
    return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI host_locate(EFI_LOCATE_SEARCH_TYPE search, EFI_GUID *guid, void *key,
                                    UINTN *count, EFI_HANDLE **out)
{
    assert(search == ByProtocol && key == NULL);
    *count = 0; *out = malloc(handle_count * sizeof(EFI_HANDLE)); assert(*out);
    for (unsigned i = 0; i < handle_count; ++i)
        if ((guid_equal(guid, &boot_installer_pci_io_guid) && handles[i].pci) ||
            (guid_equal(guid, &boot_installer_block_io_guid) && handles[i].block)) (*out)[(*count)++] = &handles[i];
    return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI host_free_pool(void *buffer) { free(buffer); return EFI_SUCCESS; }

static struct EFI_FILE_PROTOCOL file;
static UINTN file_bytes = 4097;
static EFI_STATUS size_status, read_status, close_status, allocate_status;
static int short_read, bad_allocation;
static unsigned alloc_calls, free_calls, close_calls;
static void *allocation;
static UINTN allocation_bytes;
static EFI_STATUS EFIAPI host_allocate(enum EFI_ALLOCATE_TYPE type, enum EFI_MEMORY_TYPE memory,
                                      UINTN pages, EFI_PHYSICAL_ADDRESS *address)
{
    ++alloc_calls;
    assert(type == AllocateMaxAddress && memory == EfiLoaderData && *address == 0xffffffffULL);
    if (EFI_ERROR(allocate_status)) return allocate_status;
    if (bad_allocation) { *address = 0x100000000ULL; return EFI_SUCCESS; }
    allocation_bytes = pages * 4096;
    allocation = mmap(NULL, allocation_bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_32BIT, -1, 0);
    assert(allocation != MAP_FAILED); *address = (UINT64)allocation; memset(allocation, 0xa5, allocation_bytes);
    return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI host_free_pages(EFI_PHYSICAL_ADDRESS address, UINTN pages)
{
    ++free_calls;
    if (allocation) { assert(address == (UINT64)allocation && pages * 4096 == allocation_bytes); munmap(allocation, allocation_bytes); allocation = NULL; }
    return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI host_read(struct EFI_FILE_PROTOCOL *self, UINTN *bytes, void *buffer)
{
    assert(self == &file && *bytes == file_bytes && (UINT64)buffer == (UINT64)allocation);
    memset(buffer, 0x31, short_read ? --*bytes : *bytes); return read_status;
}
static EFI_STATUS EFIAPI host_close(struct EFI_FILE_PROTOCOL *self)
{
    assert(self == &file); ++close_calls; return close_status;
}
static EFI_STATUS open_boot_file(struct EFI_FILE_PROTOCOL *root, CHAR16 *path, struct EFI_FILE_PROTOCOL **out)
{
    assert(root == &file && path); *out = &file; return EFI_SUCCESS;
}
static EFI_STATUS boot_file_size(struct EFI_FILE_PROTOCOL *self, UINTN *bytes)
{
    assert(self == &file); *bytes = file_bytes; return size_status;
}
int main(int argc, char **argv)
{
    assert(argc == 2); const char *which = argv[1];
    services.OpenProtocol = host_open_protocol; services.LocateHandleBuffer = host_locate;
    services.FreePool = host_free_pool; services.AllocatePages = host_allocate; services.FreePages = host_free_pages;
    file.Read = host_read; file.Close = host_close;
    if (!strncmp(which, "source_", 7))
    {
        setup_source(!strcmp(which, "source_cd2048"));
        if (!strcmp(which, "source_duplicate")) { handles[3] = handles[1]; handle_count = 4; }
        if (!strcmp(which, "source_wrong_pci")) pci_bad_location = 1;
        if (!strcmp(which, "source_wrong_class")) host_class = 0x010400;
        if (!strcmp(which, "source_overflow")) handles[1].media.last_block = ~(UINT64)0;
        if (!strcmp(which, "source_volume_mismatch")) ++handles[2].media.last_block;
        if (!strcmp(which, "source_usb")) handles[2].path[19] = 5;
        if (!strcmp(which, "source_relative")) loaded.DeviceHandle = NULL;
        XJ_INSTALLER_SOURCE source;
        boot_installer_capture_source(&source);
        if (!strcmp(which, "source_hd") || !strcmp(which, "source_cd2048"))
        {
            assert(xj_installer_source_valid(&source));
            if (!strcmp(which, "source_cd2048")) assert(source.physical_block_size == 2048 && source.flags == 1);
            assert(source.pci[0].bus == 3 && source.pci[0].device == 5);
        }
        else
        {
            assert(source.status != XJ_INSTALLER_SOURCE_SUPPORTED);
            assert(xj_installer_bytes_zero((const UINT8 *)&source + 4, sizeof(source) - 4));
            if (!strcmp(which, "source_duplicate")) assert(source.status == XJ_INSTALLER_SOURCE_AMBIGUOUS);
        }
        return 0;
    }
    if (!strcmp(which, "magic"))
    {
        assert(boot_installer_package_magic("XJPAK10\0", 8) == XJ_INSTALLER_FORMAT_PAK1);
        assert(boot_installer_package_magic("XJPAK20\0", 8) == XJ_INSTALLER_FORMAT_PAK2);
        assert(!boot_installer_package_magic("XJPAK20\0", 7));
        assert(!boot_installer_package_magic("XJPAK30\0", 8)); return 0;
    }
    UINT64 already = 0;
    if (!strcmp(which, "empty")) file_bytes = 0;
    if (!strcmp(which, "per_package_budget")) file_bytes = XJ_INSTALLER_PACKAGE_MAX + 1;
    if (!strcmp(which, "total_budget")) already = XJ_INSTALLER_PACKAGES_MAX;
    if (!strcmp(which, "size_error")) size_status = EFI_DEVICE_ERROR;
    if (!strcmp(which, "read_error")) read_status = EFI_DEVICE_ERROR;
    if (!strcmp(which, "short_read")) short_read = 1;
    if (!strcmp(which, "close_error")) close_status = EFI_DEVICE_ERROR;
    if (!strcmp(which, "allocate_error")) allocate_status = EFI_OUT_OF_RESOURCES;
    if (!strcmp(which, "allocate_high")) bad_allocation = 1;
    XJ_INSTALLER_PACKAGE_SPAN span;
    void *buffer = (void *)1; UINTN bytes = 1;
    CHAR16 path[] = {'p', 0};
    EFI_STATUS result = read_boot_package(&file, path, &buffer, &bytes, &span, already);
    if (!strcmp(which, "pages"))
    {
        assert(result == EFI_SUCCESS && bytes == 4097 && span.bytes == bytes && span.pages == 2);
        assert(span.physical == (UINT64)buffer && !(span.physical & 4095));
        for (UINTN i = bytes; i < span.pages * 4096; ++i) assert(!((UINT8 *)buffer)[i]);
        assert(alloc_calls == 1 && free_calls == 0 && close_calls == 1);
        host_free_pages(span.physical, span.pages);
    }
    else
    {
        assert(EFI_ERROR(result) && !buffer && !bytes && xj_installer_bytes_zero(&span, sizeof(span)));
        assert(close_calls == 1);
        if (!strcmp(which, "read_error") || !strcmp(which, "short_read") || !strcmp(which, "close_error") ||
            !strcmp(which, "allocate_high")) assert(alloc_calls == 1 && free_calls == 1);
        if (!strcmp(which, "empty") || !strcmp(which, "per_package_budget") || !strcmp(which, "total_budget") ||
            !strcmp(which, "size_error")) assert(!alloc_calls && !free_calls);
    }
    assert(!allocation);
}
