#include <algorithm>
#include <atomic>
#include <cassert>
#include <cerrno>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <string>
#include <thread>
#include <vector>
#include "../include/serial_log.h"
#include "../kernel/serial_log_buffer.h"

enum
{
    file_dir = 2, file_block = 4, file_stream = 8, file_symlink = 16,
    file_fbdev = 32, file_pipe = 256, file_socket = 512,
    IOBLKSYNC = 0x5461
};
struct Node
{
    unsigned type{};
    size_t size{};
    std::string path, data;
};
using vfs_node_t = Node *;
static std::map<std::string, std::unique_ptr<Node>> files;
static bool readonly_var, readonly_all, feed_limit, fail_thread, fail_rotation;
static size_t write_size = 4096, failures, sleeps, syncs, starts, fs_calls;
struct Stop {};
static void outside_capture();
static void (*sleep_hook)();
static bool syscall_writer;

#define SPIN_INIT 0
static constexpr int MUTEX_UNLOCKED = 0;
struct mutex_t
{
    int lock, state;
    void *owner, *wait_queue;
    size_t rcc;
    bool recursive;
};

static void *get_current_task()
{
    static char worker_task, user_task;
    return syscall_writer ? &user_task : &worker_task;
}

static int mutex_lock(mutex_t *mutex)
{
    outside_capture();
    assert(!mutex->owner);
    mutex->owner = get_current_task();
    return 0;
}

static int mutex_unlock(mutex_t *mutex)
{
    assert(mutex->owner == get_current_task());
    mutex->owner = nullptr;
    return 0;
}

static void *mutex_get_owner(mutex_t *mutex) { return mutex->owner; }
extern "C" bool serial_log_write_allowed(vfs_node_t node);

static Node *add(const std::string &path, unsigned type, const std::string &data = {})
{
    auto node = std::make_unique<Node>();
    *node = {type, data.size(), path, data};
    auto *result = node.get();
    files[path] = std::move(node);
    return result;
}

static vfs_node_t vfs_open_no_follow(const char *path)
{
    outside_capture();
    ++fs_calls;
    auto found = files.find(path);
    return found == files.end() ? nullptr : found->second.get();
}

static int vfs_mkdir_mode(const char *path, unsigned mode, unsigned uid, unsigned gid)
{
    outside_capture();
    assert(mode == 0755 && !uid && !gid);
    ++fs_calls;
    if (readonly_all || (readonly_var && !strncmp(path, "/var", 4))) return -EROFS;
    add(path, file_dir);
    return 0;
}

static int vfs_mkfile_mode(const char *path, unsigned mode, unsigned uid, unsigned gid)
{
    outside_capture();
    assert(mode == 0644 && !uid && !gid);
    ++fs_calls;
    if (readonly_all || (readonly_var && !strncmp(path, "/var", 4))) return -EROFS;
    if (files.count(path)) return -EEXIST;
    add(path, 0);
    return 0;
}

static int vfs_close(vfs_node_t node)
{
    outside_capture();
    assert(node);
    ++fs_calls;
    return 0;
}

static int vfs_resize(vfs_node_t node, size_t size)
{
    outside_capture();
    ++fs_calls;
    node->data.resize(size);
    // FAT keeps the directory/vnode size stale until its next synced write.
    return 0;
}

static size_t vfs_read(vfs_node_t node, void *output, size_t offset, size_t count)
{
    outside_capture();
    ++fs_calls;
    count = std::min(count, node->data.size() - offset);
    memcpy(output, node->data.data() + offset, count);
    return count;
}

static size_t vfs_write(vfs_node_t node, void *data, size_t offset, size_t length)
{
    outside_capture();
    ++fs_calls;
    if (syscall_writer) assert(serial_log_write_allowed(node));
    if (fail_rotation && node->path == "/var/log/xj380/serial-previous.log") return size_t(-1);
    if (failures)
    {
        --failures;
        return failures & 1 ? size_t(-1) : 0;
    }
    const size_t count = std::min(write_size, length);
    if (node->data.size() < offset + count) node->data.resize(offset + count);
    node->data.replace(offset, count, static_cast<const char *>(data), count);
    node->size = node->data.size();
    return count;
}

static int vfs_ioctl(vfs_node_t node, size_t request, void *)
{
    outside_capture();
    assert(node && request == IOBLKSYNC);
    if (syscall_writer) assert(serial_log_write_allowed(node));
    ++syncs;
    return 0;
}

static size_t create_kernel_thread(void *, void *, char *name, void *)
{
    outside_capture();
    assert(!strcmp(name, "serial-file"));
    ++starts;
    return fail_thread ? size_t(-1) : 123;
}

static void scheduler_sleep_ns(uint64_t duration)
{
    outside_capture();
    assert(duration == 1000000ULL || duration == 250000000ULL || duration == 1000000000ULL);
    if (sleep_hook)
    {
        const auto hook = sleep_hook;
        sleep_hook = nullptr;
        hook();
    }
    if (feed_limit)
    {
        const std::string more(4096, 'C');
        serial_log_append(more.data(), more.size());
    }
    if (++sleeps > (feed_limit ? 10000 : 2000)) throw Stop{};
}

static void write_serial_string(const char *value)
{
    serial_log_append(value, strlen(value));
}

static void write_serial_fmt(const char *format, ...)
{
    char output[256];
    va_list args;
    va_start(args, format);
    const int count = vsnprintf(output, sizeof(output), format, args);
    va_end(args);
    assert(count > 0 && size_t(count) < sizeof(output));
    serial_log_append(output, size_t(count));
}

#include "serial_log_production.inc"

static void outside_capture()
{
    assert(!__atomic_load_n(&buffer.busy, __ATOMIC_ACQUIRE));
}

static void run_worker()
{
    try { worker(nullptr); }
    catch (const Stop &) {}
}

static void queue_test()
{
    auto queue = std::make_unique<serial_log::Buffer>();
    const std::string input(serial_log::queue_bytes + 31, 'A');
    queue->append(input.data(), input.size());
    assert(queue->used == serial_log::queue_bytes && queue->dropped == 31);
    std::string output(serial_log::queue_bytes, '\0');
    assert(queue->take(output.data(), 8191) == 8191);
    queue->append("wrap", 4);
    const size_t rest = queue->take(output.data() + 8191, output.size() - 8191);
    assert(rest == serial_log::queue_bytes - 8191);
    char wrapped[4];
    assert(queue->take(wrapped, sizeof(wrapped)) == 4 && !memcmp(wrapped, "wrap", 4));
    assert(output == input.substr(0, output.size()));
    queue->busy = 1;
    queue->append("irq", 3);
    assert(queue->dropped == 34 && queue->take(wrapped, 4) == 0);
    queue->busy = 0;
    assert(!queue->used);

    auto concurrent = std::make_unique<serial_log::Buffer>();
    std::atomic<unsigned> finished{};
    std::vector<std::thread> writers;
    for (unsigned i = 0; i < 4; ++i)
        writers.emplace_back([&] {
            const std::string chunk(128, 'Q');
            for (unsigned j = 0; j < 10000; ++j) concurrent->append(chunk.data(), chunk.size());
            ++finished;
        });
    size_t read = 0;
    char chunk[4096];
    for (;;)
    {
        const size_t count = concurrent->take(chunk, sizeof(chunk));
        for (size_t i = 0; i < count; ++i) assert(chunk[i] == 'Q');
        read += count;
        if (finished == 4 && !count) break;
        std::this_thread::yield();
    }
    for (auto &thread : writers) thread.join();
    assert(read + concurrent->dropped == 4ULL * 10000 * 128);
}

int main(int argc, char **argv)
{
    assert(argc == 2);
    const std::string scenario = argv[1];
    if (scenario == "queue")
    {
        queue_test();
        return 0;
    }
    if (scenario == "start")
    {
        fail_thread = true;
        assert(!serial_log_start() && starts == 1);
        fail_thread = false;
        assert(serial_log_start() && starts == 2);
        assert(serial_log_start() && starts == 2);
        return 0;
    }
    add("/tmp", file_dir);
    if (scenario == "rotate" || scenario == "rotate-failure")
    {
        add(current_path, 0, "last boot");
        add(previous_path, 0, "older boot");
    }
    if (scenario == "rotate-failure") fail_rotation = true;
    if (scenario == "symlink") add(current_path, file_symlink, "keep");
    if (scenario == "readonly") readonly_var = true;
    if (scenario == "unavailable") readonly_all = true;
    if (scenario == "short") write_size = 7;
    if (scenario == "retry") failures = 3;
    if (scenario == "limit") feed_limit = true;
    if (scenario == "sync")
    {
        assert(!serial_log_write_now("no worker", 9));
        assert(serial_log_start());
        sleep_hook = [] {
            auto *file = files.at(current_path).get();
            auto *other = add("/other", 0);
            syscall_writer = true;
            assert(!serial_log_write_allowed(file) && !serial_log_write_allowed(other));
            serial_log_append("queued ordinary\n", 16);
            const auto queued = buffer.used;
            const auto previous_syncs = syncs;
            const char message[] = "[XAPI: OutputSerial] xapi\ttext\n";
            write_size = 7;
            assert(serial_log_write_now(message, sizeof(message) - 1));
            assert(buffer.used == queued && syncs == previous_syncs + 1);
            assert(file->data.find(message) == file->size - (sizeof(message) - 1));
            assert(file->data.find("queued ordinary") == std::string::npos);
            assert(!serial_log_write_allowed(file));
            syscall_writer = false;
        };
    }
    const std::string boot = "BOOT: before VFS\ngpu skylake: device start status=-2\n"
                             "gpu desktop: initialize vendor=8086 device=1916 status=-2\n";
    serial_log_append(nullptr, 5);
    serial_log_append(boot.data(), boot.size());
    if (scenario == "overflow")
    {
        const std::string extra(serial_log::queue_bytes, 'X');
        serial_log_append(extra.data(), extra.size());
    }
    assert(!fs_calls && starts == (scenario == "sync" ? 1 : 0));
    run_worker();
    if (scenario == "unavailable")
    {
        assert(buffer.used >= boot.size());
        return 0;
    }
    const char *path = scenario == "readonly" || scenario == "symlink" || scenario == "rotate-failure"
                           ? fallback_path
                           : current_path;
    const auto &output = files.at(path)->data;
    assert(output.find(boot) != std::string::npos && output.find(boot, output.find(boot) + 1) == std::string::npos);
    if (scenario == "sync")
    {
        const size_t queued = output.find("queued ordinary");
        assert(queued != std::string::npos && output.find("[XAPI: OutputSerial] xapi") < queued);
    }
    if (scenario == "overflow") assert(output.find("[serial file: dropped bytes=") != std::string::npos);
    assert(syncs);
    if (scenario != "overflow") assert(output.find(std::string("serial log: capture file=") + path) != std::string::npos);
    if (scenario == "rotate") assert(files.at(previous_path)->data == "last boot");
    if (scenario == "rotate-failure") assert(files.at(current_path)->data == "last boot");
    if (scenario == "symlink") assert(files.at(current_path)->data == "keep");
    if (scenario == "limit")
    {
        assert(capped && output.size() <= file_limit);
        assert(output.find("16 MiB limit reached; capture stopped") != std::string::npos);
        const auto used = buffer.used;
        serial_log_append("after cap", 9);
        assert(buffer.used == used);
    }
    puts("PASS serial capture, filesystem worker and boot-log preservation");
}
