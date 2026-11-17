// SPDX-License-Identifier: Apache-2.0
#include <array>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <installer/partition_table.h>
#include <map>
#include <memory>
#include <string>
#include <vector>

using namespace xjinstaller::partition;
struct Disk
{
    uint64_t                                     bytes = 512 * MiB;
    std::map<uint64_t, std::array<uint8_t, 512>> sectors;
    unsigned                                     requests = 0, fail = 0, after_failure = 0, writes = 0;
    bool                                         failed = false;
    bool                                         request()
    {
        if (failed)
        {
            ++after_failure;
            return false;
        }
        if (++requests == fail)
        {
            failed = true;
            return false;
        }
        return true;
    }
    static bool read(void *opaque, uint64_t offset, void *data, size_t count)
    {
        auto &d = *static_cast<Disk *>(opaque);
        if (!d.request()) return false;
        assert(offset % 512 == 0 && count % 512 == 0 && offset <= d.bytes && count <= d.bytes - offset);
        auto *p = static_cast<uint8_t *>(data);
        while (count)
        {
            auto i = d.sectors.find(offset / 512);
            if (i == d.sectors.end())
                std::memset(p, 0, 512);
            else
                std::memcpy(p, i->second.data(), 512);
            offset += 512;
            p      += 512;
            count  -= 512;
        }
        return true;
    }
    static bool write(void *opaque, uint64_t offset, const void *data, size_t count)
    {
        auto &d = *static_cast<Disk *>(opaque);
        if (!d.request()) return false;
        assert(offset % 512 == 0 && count % 512 == 0 && offset <= d.bytes && count <= d.bytes - offset);
        // Every editor write must stay outside ALL partition data regions.
        assert(offset + count <= MiB || offset >= d.bytes - MiB);
        ++d.writes;
        auto *p = static_cast<const uint8_t *>(data);
        while (count)
        {
            std::memcpy(d.sectors[offset / 512].data(), p, 512);
            offset += 512;
            p      += 512;
            count  -= 512;
        }
        return true;
    }
    static bool flush(void *opaque)
    {
        return static_cast<Disk *>(opaque)->request();
    }
    Device device()
    {
        return {this, bytes, read, write, flush};
    }
    void reset()
    {
        requests = after_failure = writes = fail = 0;
        failed                                   = false;
    }
};

int main(int argc, char **argv)
{
    auto    before = std::make_unique<Table>(), after = std::make_unique<Table>(), scratch = std::make_unique<Table>();
    uint8_t disk_guid[16] = {1}, root_guid[16] = {2}, esp_guid[16] = {3}, foreign_guid[16] = {4};
    Disk    d;
    assert(load(d.device(), *before) == 0 && before->scheme == Scheme::Empty);
    assert(initialize(d.bytes, disk_guid, *after) == 0);
    unsigned root = 0, foreign = 0, esp = 0;
    assert(create(*after, Alignment, 300 * Alignment, root_guid, Filesystem::Ext4, false, root) == 0 && root == 1);
    assert(create(*after, 320 * Alignment, 160 * Alignment, foreign_guid, Filesystem::Ntfs, false, foreign) == 0);
    auto foreign_entry = std::array<uint8_t, 128>{};
    std::memcpy(foreign_entry.data(), after->entries + 128, 128);
    assert(commit(d.device(), *before, *after, *scratch) == 0);
    assert(load(d.device(), *before) == 0 && same(*before, *after));
    *after = *before;
    assert(split_for_install(*after, root, esp_guid, esp) == 0 && esp == 3);
    Entry e;
    assert(entry(*after, esp, e) == 0 && e.esp && (e.last - e.first + 1) * 512 == DefaultEspBytes);
    assert(entry(*after, root, e) == 0 && e.first == 101 * Alignment);
    assert(std::memcmp(foreign_entry.data(), after->entries + 128, 128) == 0);
    Disk original = d;
    d.reset();
    assert(commit(d.device(), *before, *after, *scratch) == 0);
    unsigned total = d.requests;
    assert(total > 10 && !d.after_failure);
    // Fail every backend request, including both flushes and both GPT copies.
    for (unsigned fail = 1; fail <= total; ++fail)
    {
        Disk fault = original;
        fault.reset();
        fault.fail = fail;
        assert(commit(fault.device(), *before, *after, *scratch) != 0);
        assert(fault.failed && !fault.after_failure);
        auto i = fault.sectors.find(320 * Alignment);
        assert(i == fault.sectors.end());
    }
    Disk stale           = original;
    stale.sectors[0][1] ^= 0x80;
    stale.reset();
    assert(commit(stale.device(), *before, *after, *scratch) == -116 && !stale.writes);
    assert(load(d.device(), *before) == 0);
    *after     = *before;
    auto saved = *after;
    assert(create(*after, 320 * Alignment, Alignment, disk_guid, Filesystem::Ext4, false, root) != 0);
    assert(same(saved, *after));
    assert(set_filesystem(*after, esp, Filesystem::Ntfs) != 0 && same(saved, *after));
    assert(erase(*after, 2) == 0);
    assert(free_range(*after, 320 * Alignment, 480 * Alignment - 1));
    assert(commit(d.device(), *before, *after, *scratch) == 0);
    // A damaged backup CRC must refuse all mutation before its first write.
    Disk corrupt                            = d;
    corrupt.sectors[d.bytes / 512 - 1][16] ^= 1;
    corrupt.reset();
    assert(load(corrupt.device(), *scratch) != 0 && !corrupt.writes);
    uint8_t block[4096] = {};
    block[510]          = 0x55;
    block[511]          = 0xaa;
    std::memcpy(block + 3, "EXFAT   ", 8);
    assert(identify(block, sizeof(block)) == Filesystem::ExFat);
    std::memcpy(block + 3, "NTFS    ", 8);
    assert(identify(block, sizeof(block)) == Filesystem::Ntfs);
    std::memset(block, 0, sizeof(block));
    block[1080] = 0x53;
    block[1081] = 0xef;
    assert(identify(block, sizeof(block)) == Filesystem::Ext4);
    if (argc == 2)
    {
        std::ofstream image(argv[1], std::ios::binary);
        image.seekp(d.bytes - 1);
        image.put(0);
        for (const auto &[lba, data] : d.sectors)
        {
            image.seekp(lba * 512);
            image.write(reinterpret_cast<const char *>(data.data()), 512);
        }
    }
    std::printf("partition editor passed: %u injected failures; foreign entries and data preserved\n", total);
}
