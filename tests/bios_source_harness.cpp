// SPDX-License-Identifier: Apache-2.0
// Run the BIOS media resolver with real source/extent types and a private
// generation-bound registry. The callbacks also check the lock boundary.
#include <block_source.h>
#include <cassert>
#include <cerrno>
#include <cstring>
#include <efi/bios_boot.h>
#include <initializer_list>

namespace {
constexpr unsigned kSourceDevices = 4;
struct SourceRegistration
{
    BlockSourceHardware hardware;
    uint64_t            generation;
    bool                valid, disconnected;
} source_devices[kSourceDevices];
uint64_t source_revision;
bool     locked, writable, short_read, replug;
unsigned retained, reads;
struct SourceLock
{
    SourceLock()
    {
        assert(!locked);
        locked = true;
    }
    ~SourceLock()
    {
        locked = false;
    }
};
struct DevfsBlockReference
{
    unsigned node;
    uint64_t bytes;
    unsigned sector_size;
    bool     writable;
};
XJ_BIOS_HEADER media[kSourceDevices];

int devfs_retain_block(uint32_t device, uint64_t generation, DevfsBlockReference *ref)
{
    assert(!locked && !retained && device < kSourceDevices);
    const auto &entry = source_devices[device];
    if (entry.generation != generation) return -ESTALE;
    *ref = {device, entry.hardware.bytes, entry.hardware.block_size, writable};
    ++retained;
    return 0;
}

unsigned vfs_read(unsigned node, void *buffer, uint64_t offset, unsigned bytes)
{
    assert(!locked && retained == 1 && !offset && bytes == source_devices[node].hardware.block_size);
    ++reads;
    if (replug) ++source_revision;
    memset(buffer, 0, bytes);
    memcpy(buffer, &media[node], sizeof(XJ_BIOS_HEADER));
    return bytes - unsigned(short_read);
}

int vfs_close(unsigned)
{
    assert(!locked && retained == 1);
    --retained;
    return 0;
}
} // namespace

int block_access_resolve(uint32_t id, uint64_t generation, BlockExtent *whole)
{
    assert(!locked && id < kSourceDevices);
    const auto &entry = source_devices[id];
    if (!entry.valid || entry.generation != generation) return -ESTALE;
    *whole = {id, id, generation, generation, 0, entry.hardware.bytes};
    return 0;
}

#include "../OpenXJ380/driver/bios_source.inc"

static void check(unsigned transport)
{
    const bool     usb = transport == XJ_INSTALLER_SOURCE_USB;
    XJ_BIOS_HEADER hdr{};
    memcpy(hdr.magic, "XJBIOS01", 8);
    hdr.block_bytes = usb ? 512 : 2048;
    hdr.stage_lba   = usb ? 164 : 41;
    hdr.stage_sum   = 0x1234;
    hdr.files[2]    = {700, 2048, 0xabcdef};
    assert(bios_source_begin(&hdr) == -EINVAL);
    hdr.media_id[0] = 9;
    assert(!bios_source_begin(&hdr));
    hdr.block_bytes     = 512;
    hdr.stage_lba       = 164;
    media[2]            = hdr;
    auto &selected      = source_devices[2];
    auto &hardware      = selected.hardware;
    selected.valid      = true;
    selected.generation = 47;
    hardware.bytes      = 1ULL << 31;
    hardware.transport  = transport;
    hardware.block_size = usb ? 512 : 2048;
    XJ_INSTALLER_SOURCE source{};
    // Writable ATA disks and unguarded USB disks must never be probed.
    assert(bios_source_resolve(&source) == -ENODEV && !reads);
    hardware.usb_source_guard = usb;
    hardware.read_only        = !usb;
    writable                  = true;
    assert(bios_source_resolve(&source) == -ESTALE && !retained && !reads);
    writable   = false;
    short_read = true;
    assert(bios_source_resolve(&source) == -EIO && !retained);
    short_read = false;
    for (unsigned field : {2U, 10U, 12U, 20U, 56U, 68U, 84U})
    {
        reinterpret_cast<unsigned char *>(&media[2])[field] ^= 1;
        assert(bios_source_resolve(&source) == -ENODEV && !retained);
        media[2] = hdr;
    }
    source_devices[1] = selected;
    media[1]          = hdr;
    assert(bios_source_resolve(&source) == -EEXIST && !retained);
    media[1].media_id[0] ^= 1;
    replug                = true;
    assert(bios_source_resolve(&source) == -ESTALE && !retained);
    replug = false;
    assert(!bios_source_resolve(&source) && !retained);
    assert(source.physical_block_size == hardware.block_size && source.physical_bytes == hardware.bytes);
    BlockExtent whole{};
    assert(!bios_recheck(source, &whole) && whole.device == 2 && whole.generation == 47);
    auto altered = source;
    ++altered.volume_bytes;
    assert(bios_recheck(altered, &whole) == -ESTALE);
    selected.disconnected = true;
    assert(bios_recheck(source, &whole) == -ESTALE);
    selected.disconnected = false;
    ++selected.generation;
    assert(bios_recheck(source, &whole) == -ESTALE && !locked && !retained);
}

int main()
{
    for (unsigned bus : {XJ_INSTALLER_SOURCE_USB, XJ_INSTALLER_SOURCE_AHCI, XJ_INSTALLER_SOURCE_IDE})
    {
        for (auto &entry : source_devices)
            entry = {};
        bios_header   = {};
        bios_identity = {};
        bios_selected = false;
        reads         = 0;
        check(bus);
    }
}
