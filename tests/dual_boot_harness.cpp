// SPDX-License-Identifier: Apache-2.0
// In-memory MBR editor, installer identity, and boot selection checks.
#include <array>
#include <cassert>
#include <cstdint>
#include <cstring>
#include <efi/root_binding.h>
#include <fs/mbr.h>
#include <installer/partition_table.h>

using namespace xjinstaller::partition;

struct Disk
{
    uint64_t                 bytes = 1024 * MiB;
    std::array<uint8_t, 512> mbr{}, second{}, end{};
    unsigned                 calls = 0, fault = 0, writes = 0;
    bool                     corrupt = false;

    bool step()
    {
        assert(!fault || calls < fault); // No retry after the first ambiguous failure.
        return ++calls != fault;
    }

    static bool read(void *opaque, uint64_t offset, void *out, size_t bytes)
    {
        auto &d = *static_cast<Disk *>(opaque);
        assert(bytes == 512 && (offset == 0 || offset == 512 || offset == d.bytes - 512));
        if (!d.step()) return false;
        auto &sector = !offset ? d.mbr : offset == 512 ? d.second : d.end;
        std::memcpy(out, sector.data(), 512);
        return true;
    }

    static bool write(void *opaque, uint64_t offset, const void *in, size_t bytes)
    {
        auto &d = *static_cast<Disk *>(opaque);
        assert(!offset && bytes == 512 && !d.writes);
        if (!d.step()) return false;
        ++d.writes;
        std::memcpy(d.mbr.data(), in, 512);
        if (d.corrupt) d.mbr[440] ^= 1;
        return true;
    }

    static bool flush(void *opaque)
    {
        return static_cast<Disk *>(opaque)->step();
    }

    Device io()
    {
        return {this, bytes, read, write, flush};
    }
};

static void put(uint8_t *p, uint32_t value)
{
    for (unsigned i = 0; i < 4; ++i)
        p[i] = value >> (i * 8);
}

static XJ_ROOT_BINDING descriptor(const Table &t, unsigned root, unsigned esp)
{
    XJ_ROOT_BINDING b{};
    std::memcpy(b.bytes, "XJROOT01", 8);
    b.bytes[8]  = XJ_ROOT_BINDING_MBR_VERSION;
    b.bytes[12] = sizeof(b);
    std::memcpy(b.bytes + 16, t.mbr + 440, 4);
    for (auto n : {root, esp})
    {
        auto *dst  = b.bytes + (n == root ? 32 : 48);
        auto *slot = xjmbr::slot(t.mbr, n - 1);
        dst[0]     = n;
        std::memcpy(dst + 4, slot + 8, 8);
        dst[12] = slot[4];
    }
    b.bytes[64] = 0x13;
    b.bytes[80] = 1;
    put(b.bytes + 92, xj_root_binding_crc32c(b.bytes, 92));
    return b;
}

static void check_binding(const Table &t, unsigned root, unsigned esp)
{
    auto b = descriptor(t, root, esp);
    assert(xj_root_binding_valid(&b) && xj_root_binding_matches_mbr(&b, t.mbr));
    assert(xj_root_binding_filesystem(&b) == XJ_ROOT_FILESYSTEM_EXT4);
    for (unsigned i = 0; i < sizeof(b); ++i)
    {
        auto wrong      = b;
        wrong.bytes[i] ^= 1;
        assert(!xj_root_binding_valid(&wrong));
    }
    for (unsigned i : {16U, 32U, 36U, 40U, 44U, 48U, 52U, 56U, 60U, 64U, 80U})
    {
        auto wrong = b;
        put(wrong.bytes + i, 0);
        put(wrong.bytes + 92, xj_root_binding_crc32c(wrong.bytes, 92));
        assert(!xj_root_binding_valid(&wrong));
    }
    for (unsigned i : {20U, 32U, 36U, 40U, 48U, 52U, 56U})
    {
        auto wrong = b;
        put(wrong.bytes + i, 0xffffffffU);
        put(wrong.bytes + 92, xj_root_binding_crc32c(wrong.bytes, 92));
        assert(!xj_root_binding_valid(&wrong));
    }
    for (auto n : {root, esp})
        for (auto offset : {4U, 8U, 12U})
        {
            auto wrong                              = t;
            wrong.mbr[446 + 16 * (n - 1) + offset] ^= 1;
            assert(!xj_root_binding_matches_mbr(&b, wrong.mbr));
        }
    auto copy      = t;
    copy.mbr[440] ^= 1;
    assert(!xj_root_binding_matches_mbr(&b, copy.mbr));
}

int main()
{
    Disk  disk;
    Table blank{}, before{}, after{}, scratch{};
    assert(load(disk.io(), blank) == 0 && blank.scheme == Scheme::Empty);
    const uint8_t id[16] = {0x12, 0x34, 0x56, 0x78};
    assert(initialize_mbr(xjmbr::MaxSectors * 512 + 512, id, before));
    assert(!initialize_mbr(xjmbr::MaxSectors * 512, id, before));
    assert(!initialize_mbr(disk.bytes, id, before));
    unsigned keep, spare, root, boot = 0, slot = 0;
    auto     legacy = before;
    auto    *old    = legacy.mbr + 446;
    old[4]          = 7;
    put(old + 8, 63);
    put(old + 12, 800003);
    assert(!split_for_install(legacy, 1, nullptr, boot));
    Entry system{}, efi{};
    assert(!entry(legacy, 1, system) && !entry(legacy, boot, efi));
    assert(efi.first == Alignment && system.first == efi.last + 1 && system.last < 63 + 800003);
    assert((system.last + 1) % 8 == 0 && 63 + 800003 - system.last - 1 < 8);
    assert(xjmbr::slot(legacy.mbr, boot - 1)[0] == 0x80);
    assert(!create(before, Alignment, 32 * Alignment, nullptr, Filesystem::Ntfs, false, keep));
    assert(!create(before, 33 * Alignment, 8 * Alignment, nullptr, Filesystem::ExFat, false, spare));
    assert(!create(before, 41 * Alignment, 640 * Alignment, nullptr, Filesystem::Fat32, false, root));
    assert(keep == 1 && spare == 2 && root == 3);
    assert(!erase(before, spare));
    assert(!commit(disk.io(), blank, before, scratch));
    assert(same(before, scratch) && disk.writes == 1);
    disk.mbr[128]    = 0x37;
    disk.mbr[444]    = 0x5a;
    disk.mbr[446]    = 0x80;
    disk.second[128] = 0xab;
    disk.end[404]    = 0x89;
    assert(!load(disk.io(), before));
    disk.writes = disk.calls = 0;
    after                    = before;
    assert(!set_filesystem(after, root, Filesystem::Ext4));
    assert(!split_for_install(after, root, nullptr, boot) && boot == 2);
    assert(!std::memcmp(after.mbr, before.mbr, 462));
    assert(xjmbr::valid(after.mbr, disk.bytes / 512));
    assert(!xjmbr::slot(after.mbr, boot - 1)[0]);
    assert(!std::memcmp(after.primary, before.primary, 512) && !std::memcmp(after.backup, before.backup, 512));
    Entry r{}, e{};
    assert(!entry(after, root, r) && r.first == 141 * Alignment && r.last == 681 * Alignment - 1 && r.type[0] == 0x83);
    assert(!entry(after, boot, e) && e.esp && e.first == 41 * Alignment && e.last + 1 == r.first);
    assert(set_filesystem(after, boot, Filesystem::Ext4));
    assert(create(after, r.first, Alignment, nullptr, Filesystem::Ext4, false, slot));
    assert(create(after, 681 * Alignment + 1, Alignment, nullptr, Filesystem::Ext4, false, slot));
    assert(create(after, 681 * Alignment, UINT64_MAX, nullptr, Filesystem::Ext4, false, slot));
    assert(!create(after, 681 * Alignment, Alignment, nullptr, Filesystem::Ext4, false, slot) && slot == 4);
    auto full = after;
    assert(split_for_install(full, root, nullptr, slot) && same(full, after));
    assert(!erase(after, 4));
    check_binding(after, root, boot);

    Disk good = disk;
    assert(!commit(good.io(), before, after, scratch) && good.writes == 1);
    assert(good.calls == 9 && same(after, scratch));
    for (unsigned fail = 1; fail <= good.calls; ++fail)
    {
        Disk fault  = disk;
        fault.fault = fail;
        assert(commit(fault.io(), before, after, scratch) && fault.calls == fail);
    }
    Disk corrupt    = disk;
    corrupt.corrupt = true;
    assert(commit(corrupt.io(), before, after, scratch));
    for (unsigned i = 0; i < 3; ++i)
    {
        Disk stale                                                    = disk;
        (i == 0 ? stale.mbr : i == 1 ? stale.second : stale.end)[11] ^= 1;
        assert(commit(stale.io(), before, after, scratch) && !stale.writes);
    }
    for (unsigned type : {0x05U, 0x0fU, 0x85U, 0x42U, 0xeeU})
    {
        auto bad     = after;
        bad.mbr[450] = type;
        assert(!xjmbr::valid(bad.mbr, bad.bytes / 512));
        assert(commit(disk.io(), before, bad, scratch) && !disk.writes);
    }
    auto bad     = after;
    bad.mbr[462] = 0x80;
    assert(!xjmbr::valid(bad.mbr, bad.bytes / 512));
    bad = after;
    put(bad.mbr + 454, e.first);
    assert(!xjmbr::valid(bad.mbr, bad.bytes / 512));
    put(bad.mbr + 454, UINT32_MAX);
    assert(!xjmbr::valid(bad.mbr, xjmbr::MaxSectors));
    bad        = after;
    bad.mbr[0] = 0xeb;
    for (auto name : {"NTFS    ", "EXFAT   "})
    {
        std::memcpy(bad.mbr + 3, name, 8);
        assert(!xjmbr::valid(bad.mbr, bad.bytes / 512));
    }
    std::memset(bad.mbr + 3, 0, 8);
    bad.mbr[12] = 2;
    bad.mbr[13] = 8;
    bad.mbr[16] = 2;
    assert(!xjmbr::valid(bad.mbr, bad.bytes / 512));
}
