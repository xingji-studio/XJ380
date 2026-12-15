// SPDX-License-Identifier: Apache-2.0
// Actual Guard/mutex bodies with observable I/O, cleanup and scheduler boundaries.
#include <mutex.h>
#include "../OpenXJ380/include/efi/root_binding.h"
#include "../OpenXJ380/include/block_access.h"
#include "../OpenXJ380/driver/fs/ext4/format.h"
#include "../OpenXJ380/driver/fs/ext4/io_cache.h"
#include <atomic>
#include <cassert>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <mutex>
#include <new>
#include <thread>

static thread_local tcb_t current;
static thread_local unsigned spin_depth;
static std::mutex metadata_lock;
static std::atomic<unsigned> yields{0}, sleeps{0};
static bool scheduler_enabled = true, interrupts_enabled = true;
static bool scheduler_is_enabled() { return scheduler_enabled; }
static uint64_t get_rflags() { return interrupts_enabled ? 1ULL << 9 : 0; }
static void scheduler_sleep_ns(uint64_t ns)
{
    assert(ns == 100000 && !spin_depth && scheduler_enabled && interrupts_enabled);
    assert(yields.load() > 0);
    ++sleeps;
    std::this_thread::yield();
}
static std::atomic<bool> watch_recovery{false};
static mutex_t operation_lock;
tcb_t get_current_task() { return current; }
bool scheduler_task_referenced(tcb_t task) { return task->referenced.load(std::memory_order_acquire); }
void scheduler_yield() { assert(!spin_depth); ++yields; std::this_thread::yield(); }
void test_relax() { std::this_thread::yield(); }

struct vfs_node { size_t size = 4096; bool is_mount = false; void *child = nullptr; unsigned refcount = 0; };
using vfs_node_t = vfs_node *;
#include "ext4_format_context.inc"
static FormatContext *format_contexts;
static vfs_node root, device, destination;
static vfs_node_t rootdir = &root;
struct Writer
{
    bool recover = true;
    unsigned closes = 0, reclaims = 0;
    int close_result = 0;
    bool failed() const { return false; }
    int close() { ++closes; if (!close_result) recover = false; return close_result; }
    int shutdown() { return close(); }
    int reclaim_orphan(uint32_t) { ++reclaims; return 0; }
};
struct Node;
struct Mount
{
    vfs_node_t device;
    Node *handles[16] = {};
    bool io_failed = false, writable = true, writer_open = true;
    Writer *writer;
    void *workspace;
    BlockAccessToken lease = 0;
    Mount *quarantined_next = nullptr;
    bool quarantined = false;
    struct { void *data = nullptr; } storage = {}; // Current production mount workspace backing.
    xjext4::MountReadCache *read_cache = nullptr;
    struct SharedFile *shared_files = nullptr;
};
struct Node
{
    Mount *mount;
    struct { uint32_t number = 12; } inode;
    Node *next = nullptr;
    vfs_node_t node = nullptr;
    bool unlinked = true;
};
static Mount *mounts[16];
static Mount *quarantined_mounts;
void block_access_poison(BlockAccessToken) { assert(!spin_depth); }
int block_access_release(BlockAccessToken) { assert(!spin_depth); return 0; }
static constexpr unsigned page_size = xjext4::MountReadCache::kBytes;
static uint8_t disk[2 * page_size];
static bool short_write;
static unsigned reads, writes, flushes, closes, frees, releases, mount_past_gate;
static thread_local int last_error;
constexpr size_t IOBLKSYNC = 7;
static int failure(int error) { if (error < 0) last_error = -error; return error; }
static size_t vfs_read(vfs_node_t node, void *output, uint64_t offset, size_t size)
{
    assert(!spin_depth && node == &device && offset <= sizeof(disk) && size <= sizeof(disk) - offset);
    ++reads;
    std::memcpy(output, disk + offset, size);
    return size;
}

static size_t vfs_write(vfs_node_t node, void *input, uint64_t offset, size_t size)
{
    assert(!spin_depth && node == &device && offset <= sizeof(disk) && size <= sizeof(disk) - offset);
    ++writes;
    if (short_write && size) --size;
    std::memcpy(disk + offset, input, size);
    return size;
}

static int vfs_ioctl(vfs_node_t, size_t, void *) { assert(!spin_depth); ++flushes; return 0; }
static int vfs_close(vfs_node_t) { assert(!spin_depth); ++closes; return 0; }
static bool is_virtual_fs(const char *) { return false; }
static void release(Node *node)
{
    assert(!spin_depth);
    Node *&head = node->mount->handles[node->inode.number % 16];
    assert(head == node);
    head = node->next;
    ++releases;
}
static bool inode_is_open(Mount *, uint32_t) { return false; }
static int prune_shared_files(Mount *mount) { assert(!mount->shared_files); return 0; }
static bool shared_mount_busy(Mount *mount) { return mount->shared_files != nullptr; }
static int refresh(Mount *, uint32_t) { return 0; }
static int mutation_result(Mount *, int error) { return failure(error); }
static void vfs_child_lock() { ++spin_depth; }
static void vfs_child_unlock() { assert(spin_depth); --spin_depth; }
static void observe_free(void *) { assert(!spin_depth); ++frees; }

#include "ext4_guard_production.inc"
#include "ext4_guard_io.inc"
#include "ext4_guard_mutable.inc"
#define free observe_free
#include "ext4_guard_destroy.inc"
#undef free
#include "ext4_guard_finalize.inc"
#include "ext4_guard_prepare_unmount.inc"
#include "ext4_guard_unmount.inc"
#include "ext4_guard_mount_gate.inc"
#include "ext4_guard_exit.inc"
#include "ext4_guard_finish.inc"

void spin_lock(spin_t *) { metadata_lock.lock(); ++spin_depth; }
void spin_unlock(spin_t *)
{
    assert(spin_depth == 1);
    // A recoverer may never expose UNLOCKED to another waiter before its
    // Guard receives the recovery notification and poisons the old state.
    if (watch_recovery && operation_lock.state == MUTEX_UNLOCKED && !operation_lock.owner)
        assert(operation_has_failed());
    --spin_depth;
    metadata_lock.unlock();
}

static thread_control_block owner, first, second, reaper;
static Writer writer;
static uint8_t workspace[128];
static Mount mount{&device, {}, false, true, true, &writer, workspace};
static xjext4::MountReadCache pages;

static void reset()
{
    assert(!spin_depth && !operation_depth && !operation_lock.owner);
    watch_recovery = false;
    mutex_create(&operation_lock, true);
    operation_initialized = true;
    operation_poisoned = false;
    operations_finished = false;
    finish_result = 0;
    quarantined_mounts = nullptr;
    format_contexts = nullptr;
    operation_owner = nullptr;
    operation_depth = 0;
    mount = {&device, {}, false, true, true, &writer, workspace};
    device.size = sizeof(disk);
    std::memset(disk, 0x5a, sizeof(disk));
    short_write = false;
    writer = {};
    for (auto &entry : mounts) entry = nullptr;
    mounts[0] = &mount;
    for (tcb_t task : {&owner, &first, &second, &reaper})
    {
        task->status = RUNNING;
        task->referenced = false;
        task->ime_storage_depth = 0;
    }
    current = &owner;
    reads = writes = flushes = closes = frees = releases = mount_past_gate = 0;
    yields = 0;
    sleeps = 0;
}

static void discard_abandoned(Guard *guard) { ::operator delete(guard); }

static void warm_mount_cache()
{
    assert(operation_lock.owner == current && !reads);
    pages.reset();
    mount.read_cache = &pages;
    static xjext4::ReadCache transaction;
    uint8_t page[page_size];
    for (unsigned attempt = 0; attempt < 2; ++attempt)
    {
        // Evict the upper cache so the second lookup must hit the mount copy.
        transaction.reset();
        assert(transaction.read(read_device, &mount, device.size, page_size, 0, page, sizeof(page)));
        assert(reads == 1 && !std::memcmp(page, disk, sizeof(page)));
        std::memset(page, 0, sizeof(page));
    }
}

static void cached_write_failure()
{
    reset();
    Guard guard;
    warm_mount_cache();
    uint8_t page[page_size];
    const uint8_t patch[] = {0x11, 0x22};
    assert(write_device(&mount, 13, patch, sizeof(patch)));
    assert(read_device(&mount, 0, page, sizeof(page)) && reads == 2 && page[13] == 0x11 && page[14] == 0x22);
    assert(read_device(&mount, page_size, page, sizeof(page)) && reads == 3);

    // The device can accept a prefix and still fail. Its page must be
    // invalidated, and even an unrelated clean hit must now fail closed.
    short_write = true;
    assert(!write_device(&mount, 0, patch, sizeof(patch)) && mount.io_failed && !operation_has_failed());
    assert(writes == 2 && disk[0] == 0x11 && disk[1] == 0x5a);
    auto unavailable = [](void *, uint64_t, void *, size_t) { return false; };
    assert(!pages.read(unavailable, nullptr, 0, page, sizeof(page)));
    assert(pages.read(unavailable, nullptr, page_size, page, sizeof(page)));
    assert(!read_device(&mount, page_size, page, sizeof(page)) && reads == 3);
    assert(!write_device(&mount, 0, patch, sizeof(patch)) && !flush_device(&mount) && writes == 2 && !flushes);
    destroy(&mount);
    assert(mount.quarantined && mount.read_cache == &pages && !frees && !closes && !writer.closes);
}

static void test_wait_policy(bool scheduler, bool interrupts)
{
    reset();
    scheduler_enabled = scheduler;
    interrupts_enabled = interrupts;
    std::atomic<bool> acquired{false};
    std::thread waiter;
    {
        Guard owner_guard;
        assert(!yields && !sleeps);
        waiter = std::thread([&] {
            current = &first;
            Guard guard;
            assert(operation_owner == &first && !operation_has_failed());
            acquired = true;
        });
        while (yields.load() + sleeps.load() < 20) std::this_thread::yield();
        assert(!acquired);
        if (scheduler && interrupts)
            assert(yields == 1 && sleeps > 0);
        else
            assert(yields >= 20 && !sleeps);
    }
    waiter.join();
    assert(acquired && !operation_owner && !operation_lock.owner && !first.ime_storage_depth);
    scheduler_enabled = interrupts_enabled = true;
}

int main()
{
    operation_initialized = false;
    assert(ext4fs_finish_all() == 0);
    ext4fs_quiescent_exit();
    assert(!operation_has_failed());
    test_wait_policy(true, true);
    test_wait_policy(false, true);
    test_wait_policy(true, false);
    reset();
    {
        Guard outer;
        assert(operation_depth == 1 && owner.ime_storage_depth == 1);
        {
            Guard nested;
            assert(operation_depth == 2 && operation_lock.rcc == 2 && owner.ime_storage_depth == 2);
            char bytes[8] = {};
            assert(read_device(&mount, 0, bytes, sizeof(bytes)) && write_device(&mount, 0, bytes, sizeof(bytes)) &&
                   flush_device(&mount));
        }
        assert(operation_depth == 1 && operation_lock.rcc == 1);
    }
    assert(!operation_has_failed() && !operation_owner && !operation_lock.owner && !owner.ime_storage_depth);
    writer.close_result = -EBUSY;
    Node handle = {};
    handle.mount = &mount;
    assert(prepare_unmount(&handle) == -EBUSY && mount.writer_open && !mount.io_failed && writer.recover);
    writer.close_result = 0;
    Node orphan = {};
    orphan.mount = &mount;
    orphan.inode.number = 15;
    vfs_node live;
    live.refcount = 1;
    orphan.node = &live;
    mount.handles[12] = &handle;
    mount.handles[15] = &orphan;
    assert(prepare_unmount(&handle) == -EBUSY && writer.closes == 1 && mount.writer_open);
    live.refcount = 0;
    assert(!prepare_unmount(&handle) && writer.closes == 2 && !mount.writer_open);
    destroy(&mount);
    assert(releases == 2 && !mount.handles[12] && !mount.handles[15]);

    cached_write_failure();
    reset();
    Guard *abandoned = new Guard;
    warm_mount_cache();
    __atomic_store_n(&owner.status, DEATH, __ATOMIC_RELEASE);
    owner.referenced = true; // Selected/retired CPU references prevent stealing.
    std::atomic<bool> entered{false};
    std::thread waiter([&]
    {
        current = &first;
        Guard guard;
        assert(operation_has_failed() && mount.io_failed);
        uint8_t page[page_size] = {};
        assert(!read_device(&mount, 0, page, sizeof(page)) && !page[0] && reads == 1);
        entered = true;
    });
    while (sleeps.load() + yields.load() < 20) std::this_thread::yield();
    assert(yields == 1 && !entered && !operation_has_failed());
    owner.referenced = false;
    waiter.join();
    assert(entered && !operation_owner && !operation_lock.owner && !first.ime_storage_depth);
    discard_abandoned(abandoned);

    reset();
    abandoned = new Guard;
    __atomic_store_n(&owner.status, OUT, __ATOMIC_RELEASE);
    // Model the tiny window after mutex acquisition and before Guard publishes
    // its tripwire. Atomic ownership transfer must still notify the winner.
    operation_owner = nullptr;
    operation_depth = 0;
    watch_recovery = true;
    std::atomic<bool> start{false};
    std::atomic<unsigned> observed{0};
    auto contend = [&](tcb_t task)
    {
        current = task;
        while (!start.load()) std::this_thread::yield();
        Guard guard;
        assert(operation_has_failed() && mount.io_failed);
        ++observed;
    };
    std::thread first_waiter(contend, &first), second_waiter(contend, &second);
    start = true;
    first_waiter.join();
    second_waiter.join();
    watch_recovery = false;
    assert(observed == 2 && !operation_depth && !operation_owner && !operation_lock.owner);
    discard_abandoned(abandoned);

    reset();
    process_control_block departed;
    owner.parent_group = &departed;
    abandoned = new Guard;
    owner.status = DEATH;
    assert(mutex_abort_for_process(&operation_lock, &departed));
    current = &first;
    {
        Guard notification_lost;
        assert(operation_has_failed() && mount.io_failed && operation_lock.rcc == 1);
    }
    assert(!operation_owner && !operation_depth && !operation_lock.owner);
    discard_abandoned(abandoned);

    reset();
    alignas(thread_control_block) unsigned char storage[sizeof(thread_control_block)];
    tcb_t victim = new (storage) thread_control_block;
    current = victim;
    Guard *outer = new Guard, *inner = new Guard;
    victim->status = DEATH;
    victim->referenced = false;
    current = &reaper;
    ext4fs_quiescent_exit();
    assert(operation_has_failed() && mount.io_failed && !operation_owner && !operation_depth && !operation_lock.owner);
    victim->~thread_control_block();
    victim = new (storage) thread_control_block; // TCB address reuse cannot retain a stale mutex owner.
    current = victim;
    {
        Guard reused;
        assert(operation_lock.owner == victim && operation_lock.rcc == 1 && operation_depth == 1);
    }
    assert(!operation_lock.owner && !operation_owner);
    victim->~thread_control_block();
    current = &reaper;
    discard_abandoned(inner);
    discard_abandoned(outer);
    char bytes[8] = {};
    unsigned backend = reads + writes + flushes;
    assert(!read_device(&mount, 0, bytes, sizeof(bytes)) && !write_device(&mount, 0, bytes, sizeof(bytes)) &&
           !flush_device(&mount) && reads + writes + flushes == backend);
    assert(mount_volume("/block", &destination, true) == -EIO && !mount_past_gate);
    handle.mount = &mount;
    mount.handles[12] = &handle;
    assert(finalize_node(&handle, nullptr) == -EIO && !releases && !writer.reclaims);
    assert(unmount_checked(&handle) == -EIO && mounts[0] == &mount && !frees && !closes);
    destroy(&mount);
    assert(!writer.closes && writer.recover && mount.writer_open && !frees && !closes &&
           mount.workspace == workspace && mount.handles[12] == &handle);
    Mount unpublished{&device, {}, false, true, true, &writer, workspace};
    destroy(&unpublished);
    assert(unpublished.io_failed && !frees && !closes && writer.recover);

    reset();
    {
        Guard fill;
        warm_mount_cache();
    }
    assert(mutex_destroy(&operation_lock) == 0);
    {
        Guard failed;
        assert(operation_has_failed() && !mount.io_failed && !operation_lock.owner && !operation_depth);
    }
    // Failed acquisition sets only the atomic latch, never unlocks a mutex it
    // did not acquire, and leaves publication until a successful owner exists.
    assert(operation_lock.state == MUTEX_DESTROYED);
    // The global latch alone must prevent a warmed hit, even before the
    // failure has been published on the individual mount.
    uint8_t page[page_size] = {};
    assert(!read_device(&mount, 0, page, sizeof(page)) && mount.io_failed && !page[0] && reads == 1);
    mount.io_failed = false;
    assert(mutable_mount(&mount) == -EIO && mount.io_failed);
    mount.io_failed = false;
    handle.mount = &mount;
    assert(prepare_unmount(&handle) == -EIO && mount.io_failed && !writer.closes && mount.writer_open);
    backend = reads + writes + flushes;
    assert(!read_device(&mount, 0, bytes, sizeof(bytes)) && !write_device(&mount, 0, bytes, sizeof(bytes)) &&
           !flush_device(&mount) && reads + writes + flushes == backend && mount.io_failed);
    assert(mount_volume("/block", &destination, true) == -EIO && !mount_past_gate);
    destroy(&mount);
    assert(!writer.closes && writer.recover && !frees && !closes);
    assert(ext4fs_finish_all() == -EIO && !operations_finished && !writer.closes);

    reset();
    assert(ext4fs_finish_all() == 0 && operations_finished && !mount.writer_open && mount.io_failed);
    assert(writer.closes == 1 && !writer.recover && !frees && !closes && mount.workspace == workspace);
    assert(ext4fs_finish_all() == 0 && writer.closes == 1);
    assert(mount_volume("/block", &destination, true) == -EIO && !mount_past_gate);
    backend = reads + writes + flushes;
    assert(!read_device(&mount, 0, bytes, sizeof(bytes)) && !write_device(&mount, 0, bytes, sizeof(bytes)) &&
           !flush_device(&mount) && reads + writes + flushes == backend);

    reset();
    writer.close_result = -EIO;
    assert(ext4fs_finish_all() == -EIO && operations_finished && mount.writer_open && mount.io_failed);
    assert(writer.closes == 1 && writer.recover && !frees && !closes);
    assert(ext4fs_finish_all() == -EIO && writer.closes == 1);

    reset();
    mount.writable = false;
    assert(ext4fs_finish_all() == 0 && mount.io_failed && !writer.closes);
    return 0;
}
