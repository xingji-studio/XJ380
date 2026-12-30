// SPDX-License-Identifier: Apache-2.0
// Run the real boot-code publisher on two disjoint emulated disk regions.
#include "../OpenXJ380/kernel/installer/bios_code.h"
#include <array>
#include <cassert>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <fs/mbr.h>
#include <installer/disk_layout.h>
#include <installer/partition_install.h>

using namespace xjinstaller;
struct BootConfig
{
    uint64_t boot_flags;
};
static BootConfig config{}, *EFI_BC = &config;
static void       write_serial_fmt(const char *, ...) {}

struct FactoryContext
{
    struct
    {
        PartitionInstall *partition;
        unsigned          filesystem;
        uint64_t          esp_bytes;
    } options;
    struct Window
    {
        uint64_t offset, bytes;
    } esp_reader, root_reader;
    DiskLayout           layout{};
    DiskLayoutWorkspace *gpt, *readback;
    uint8_t              source_buffer[XJ_BIOS_STAGE_BYTES];
    uint8_t              sector[512], stage[XJ_BIOS_STAGE_BYTES];
    unsigned             requests, fault, corrupt;
    bool                 step()
    {
        assert(!fault || requests < fault);
        return ++requests != fault;
    }
    uint8_t *window(uint64_t offset, size_t count)
    {
        if (!offset)
        {
            assert(count == 512);
            return sector;
        }
        assert(offset == root_reader.offset - partition::MiB && count == sizeof(stage));
        return stage;
    }
};
static bool read(FactoryContext *c, uint64_t offset, void *out, size_t bytes)
{
    if (!c->step()) return false;
    std::memcpy(out, c->window(offset, bytes), bytes);
    if (c->requests == c->corrupt) static_cast<uint8_t *>(out)[0] ^= 1;
    return true;
}
static bool write(FactoryContext *c, uint64_t offset, const void *in, size_t bytes)
{
    if (!c->step()) return false;
    std::memcpy(c->window(offset, bytes), in, bytes);
    return true;
}
static bool flush(FactoryContext *c)
{
    return c->step();
}
#include "../OpenXJ380/kernel/installer/bios_publish.inc"

int main()
{
    using namespace partition;
    assert(!bios_firmware());
    config.boot_flags = BOOT_FLAG_BIOS;
    assert(bios_firmware());
    PartitionInstall plan{};
    const uint8_t    identity[16] = {0xab, 0xcd, 0xef, 0x47};
    assert(!initialize_mbr(2048 * MiB, identity, plan.before));
    assert(!create(plan.before, Alignment, 1024 * Alignment, nullptr, Filesystem::Ext4, false, plan.root_number));
    plan.after = plan.before;
    assert(!split_for_install(plan.after, plan.root_number, nullptr, plan.esp_number));
    DiskIdentities ids{};
    mbr_identity(plan, ids);
    assert(!std::memcmp(ids.disk, identity, 16));
    assert(ids.root[0] == 1 && ids.root[12] == 0x83 && xjmbr::read32(ids.root + 4) == 101 * Alignment);
    assert(ids.esp[0] == 2 && ids.esp[12] == 0xef && xjmbr::read32(ids.esp + 8) == 100 * Alignment);
    DiskLayoutWorkspace work{}, back{};
    FactoryContext      c{};
    c.gpt                   = &work;
    c.readback              = &back;
    c.options               = {&plan, 2, DefaultEspBytes};
    c.layout.esp_first_lba  = Alignment;
    c.layout.esp_last_lba   = 101 * Alignment - 1;
    c.layout.root_first_lba = 101 * Alignment;
    c.layout.root_last_lba  = 1025 * Alignment - 1;
    c.esp_reader            = {MiB, 99 * MiB};
    c.root_reader           = {101 * MiB, 924 * MiB};
    assert(new_bios_volume(&c));
    plan.reuse_esp = true;
    assert(!new_bios_volume(&c));
    plan.reuse_esp     = false;
    plan.separate_disk = true;
    assert(!new_bios_volume(&c));
    plan.separate_disk = false;
    ++c.layout.root_last_lba;
    assert(!new_bios_volume(&c));
    --c.layout.root_last_lba;
    std::memcpy(plan.before.mbr + 2, "XJBIOS01", 8);
    assert(!new_bios_volume(&c));
    std::memset(plan.before.mbr + 2, 0, 8);
    std::memcpy(c.sector, plan.after.mbr, 512);
    for (unsigned i = 1; i <= 7; ++i)
    {
        auto fault  = c;
        fault.fault = i;
        assert(!bios_stage(&fault) || publish_bios_code(&fault) != 0);
        assert(fault.requests == i);
    }
    for (unsigned i : {3U, 4U, 7U})
    {
        auto corrupt    = c;
        corrupt.corrupt = i;
        assert(!bios_stage(&corrupt) || publish_bios_code(&corrupt) != 0);
        assert(corrupt.requests == i);
    }
    auto stale         = c;
    stale.sector[440] ^= 0x80;
    assert(publish_bios_code(&stale) == -ESTALE && stale.requests == 1);
    assert(bios_stage(&c));
    assert(!std::memcmp(c.sector, plan.after.mbr, 512));
    assert(!std::memcmp(c.stage, _binary_out_dual_stage_bin_start, sizeof(c.stage)));
    assert(!publish_bios_code(&c) && c.requests == 7);
    assert(!std::memcmp(c.sector + 440, plan.after.mbr + 440, 72));
    assert(bios_code_available(c.sector));
    auto *header = reinterpret_cast<const XJ_BIOS_HEADER *>(c.sector);
    assert(header->stage_lba == 100 * Alignment && header->esp_lba == Alignment &&
           header->esp_blocks == 100 * Alignment);
    uint16_t sum = 0;
    for (unsigned i = 0; i < sizeof(c.stage); i += 2)
        sum += c.stage[i] + 256 * c.stage[i + 1];
    assert(header->stage_sum == sum);
    c.sector[100] ^= 1;
    assert(!bios_code_available(c.sector));
}
