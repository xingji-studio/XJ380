// SPDX-License-Identifier: Apache-2.0
#include <cassert>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <vector>

namespace xjext4 { struct Inode { uint32_t number = 0; uint64_t size = 0; }; }
struct Vnode { uint64_t size = 0; };
struct Node
{
    xjext4::Inode inode;
    Node *next = nullptr;
    Vnode *node = nullptr;
    bool deleted = false, unlinked = false;
};
struct Volume
{
    std::vector<uint32_t> reads;
    uint32_t absent = 0, corrupt = 0;
    int read_inode(uint32_t number, xjext4::Inode &out)
    {
        reads.push_back(number);
        if (number == absent) return -ENOENT;
        if (number == corrupt) return -EUCLEAN;
        out.number = number;
        out.size = uint64_t(number) * 111;
        return 0;
    }
};
struct Mount { Node *handles = nullptr; bool io_failed = false; Volume volume; };
static Volume &view(Mount *mount) { return mount->volume; }
static unsigned metadata_updates;
static int metadata(Node *entry, Vnode *node)
{
    ++metadata_updates;
    node->size = entry->inode.size;
    return 0;
}
#include "ext4_cache_refresh_production.inc"

int main()
{
    constexpr unsigned total = 10000;
    std::vector<Node> nodes(total + 2);
    std::vector<Vnode> vnodes(nodes.size());
    Mount mount;
    mount.handles = nodes.data();
    for (unsigned i = 0; i < nodes.size(); ++i)
    {
        nodes[i].inode.number = i < total ? i + 1 : 17;
        nodes[i].node = &vnodes[i];
        nodes[i].next = i + 1 < nodes.size() ? &nodes[i + 1] : nullptr;
    }
    assert(refresh(&mount, 17, 18, 17, 0) == 0 && !mount.io_failed);
    assert((mount.volume.reads == std::vector<uint32_t>{17, 18}) && metadata_updates == 4);
    assert(vnodes[16].size == 17 * 111 && vnodes[17].size == 18 * 111 && vnodes[18].size == 0);
    assert(vnodes[total].size == 17 * 111 && vnodes[total + 1].size == 17 * 111);

    mount.volume.reads.clear();
    mount.volume.absent = 17;
    nodes[16].unlinked = nodes[total].unlinked = nodes[total + 1].unlinked = true;
    assert(refresh(&mount, 17) == 0 && !mount.io_failed && mount.volume.reads.size() == 1);
    assert(nodes[16].deleted && nodes[total].deleted && nodes[total + 1].deleted);
    assert(refresh(&mount, 17) == 0 && mount.volume.reads.size() == 1);
    assert(refresh(&mount, 10001) == 0 && mount.volume.reads.size() == 1);
    assert(refresh(&mount, 0) == -EINVAL && !mount.io_failed);
    mount.volume.corrupt = 18;
    assert(refresh(&mount, 18) == -EUCLEAN && mount.io_failed);
    puts("Ext4 cache: bounded inode reads, all hard-link aliases, orphan retirement and corruption passed");
}
