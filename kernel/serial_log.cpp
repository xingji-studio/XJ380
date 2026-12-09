#include "serial_log_buffer.h"
#include <errno.h>
#include <fs/vfs/vfs.h>
#include <ioctl.h>
#include <mutex.h>
#include <proto.hpp>
#include <serial_log.h>
#include <task/scheduler.h>

namespace {
constexpr size_t file_limit = 16 * 1024 * 1024;
constexpr size_t payload_limit = file_limit - 256;
constexpr char current_path[] = "/var/log/xj380/serial-current.log";
constexpr char previous_path[] = "/var/log/xj380/serial-previous.log";
constexpr char fallback_path[] = "/tmp/xj380-serial.log";
serial_log::Buffer buffer;
unsigned started;
bool capped, file_initialized;
// The worker and synchronous XAPI appends share the retained file and offset.
mutex_t file_lock = {SPIN_INIT, MUTEX_UNLOCKED, nullptr, nullptr, 0, false};
vfs_node_t log_file;
size_t log_offset;

bool regular(vfs_node_t node)
{
    return !(node->type & (file_dir | file_symlink | file_block | file_stream | file_fbdev | file_pipe | file_socket));
}

bool directory(const char *path)
{
    auto *node = vfs_open_no_follow(path);
    if (!node)
    {
        if (vfs_mkdir_mode(path, 0755, 0, 0)) return false;
        node = vfs_open_no_follow(path);
    }
    if (!node) return false;
    const bool valid = (node->type & file_dir) && !(node->type & file_symlink);
    vfs_close(node);
    return valid;
}

vfs_node_t create_file(const char *path)
{
    if (vfs_mkfile_mode(path, 0644, 0, 0)) return nullptr;
    auto *node = vfs_open_no_follow(path);
    if (node && (!regular(node) || node->size))
    {
        vfs_close(node);
        return nullptr;
    }
    return node;
}

bool sync_file(vfs_node_t file)
{
    // FAT syncs its writes itself. tmpfs has no durable storage. A failed
    // durability request never recurses into serial output.
    const int error = vfs_ioctl(file, IOBLKSYNC, nullptr);
    return error == 0 || error == -EOPNOTSUPP;
}

size_t write_bytes(vfs_node_t file, const char *data, size_t length, size_t &offset)
{
    size_t done = 0;
    while (done < length)
    {
        const size_t written = vfs_write(file, const_cast<char *>(data + done), offset, length - done);
        if (!written || written > length - done) break;
        done += written;
        offset += written;
    }
    return done;
}

bool truncate_file(vfs_node_t file)
{
    if (vfs_resize(file, 0)) return false;
    // FAT publishes a truncated FIL size to its directory entry on the next
    // synchronized write. An empty write flushes it without adding log bytes;
    // VFS then refreshes the vnode size so failure cannot look like success.
    char empty = 0;
    return vfs_write(file, &empty, 0, 0) == 0 && file->size == 0;
}

bool preserve_previous(vfs_node_t current)
{
    // FAT refuses renaming an open FIL, and VFS callers own retained nodes.
    // Copy the bounded previous boot before truncating current. On any error,
    // leave current intact and select the temporary fallback for this boot.
    if (current->size > file_limit) return false;
    auto *previous = vfs_open_no_follow(previous_path);
    if (!previous) previous = create_file(previous_path);
    if (!previous) return false;
    bool good = regular(previous) && truncate_file(previous);
    char chunk[4096];
    size_t offset = 0;
    while (good && offset < current->size)
    {
        const size_t remaining = current->size - offset;
        const size_t count = remaining < sizeof(chunk) ? remaining : sizeof(chunk);
        const size_t read = vfs_read(current, chunk, offset, count);
        if (!read || read > count)
        {
            good = false;
            break;
        }
        good = write_bytes(previous, chunk, read, offset) == read;
        scheduler_sleep_ns(1000000ULL);
    }
    if (good) good = sync_file(previous);
    if (vfs_close(previous)) good = false;
    return good;
}

vfs_node_t persistent_file()
{
    if (!directory("/var") || !directory("/var/log") || !directory("/var/log/xj380")) return nullptr;
    auto *current = vfs_open_no_follow(current_path);
    if (current)
    {
        if (!regular(current) || !preserve_previous(current))
        {
            vfs_close(current);
            return nullptr;
        }
        if (!truncate_file(current))
        {
            vfs_close(current);
            return nullptr;
        }
        return current;
    }
    return create_file(current_path);
}

void worker(void *)
{
    auto *file = persistent_file();
    const char *path = current_path;
    if (!file)
    {
        path = fallback_path;
        file = create_file(path);
    }
    __atomic_store_n(&log_file, file, __ATOMIC_RELAXED);
    __atomic_store_n(&file_initialized, true, __ATOMIC_RELEASE);
    if (!file)
    {
        write_serial_string("serial log: no writable log file; boot data retained in memory\n");
        return;
    }
    write_serial_fmt("serial log: capture file=%s\n", path);
    // Private pending bytes survive short writes and transient storage errors.
    // No filesystem operation runs while the producer gate is owned.
    char pending[4096];
    size_t count = 0, done = 0;
    bool writing_limit_notice = false;
    uint64_t reported_drops = 0;
    for (;;)
    {
        if (done == count)
        {
            count = done = 0;
            const uint64_t dropped = __atomic_load_n(&buffer.dropped, __ATOMIC_RELAXED);
            if (dropped != reported_drops)
            {
                count = size_t(snprintf(pending, sizeof(pending),
                                       "\n[serial file: dropped bytes=%llu total=%llu]\n",
                                       (unsigned long long)(dropped - reported_drops), (unsigned long long)dropped));
                reported_drops = dropped;
            }
            else
                count = buffer.take(pending, sizeof(pending));
        }
        if (!count)
        {
            scheduler_sleep_ns(250000000ULL);
            continue;
        }

        mutex_lock(&file_lock);
        if (!writing_limit_notice && count - done > payload_limit - log_offset)
        {
            writing_limit_notice = true;
            __atomic_store_n(&capped, true, __ATOMIC_RELEASE);
            count = size_t(snprintf(pending, sizeof(pending),
                                    "\n[serial file: 16 MiB limit reached; capture stopped; dropped bytes=%llu]\n",
                                    (unsigned long long)__atomic_load_n(&buffer.dropped, __ATOMIC_RELAXED)));
            done = 0;
        }
        done += write_bytes(file, pending + done, count - done, log_offset);
        const bool complete = done == count;
        if (complete) sync_file(file);
        if (complete && writing_limit_notice)
        {
            __atomic_store_n(&log_file, (vfs_node_t)nullptr, __ATOMIC_RELEASE);
            vfs_close(file);
            mutex_unlock(&file_lock);
            return;
        }
        mutex_unlock(&file_lock);
        // Keep pending bytes across errors, releasing the file during backoff.
        scheduler_sleep_ns(complete ? 1000000ULL : 1000000000ULL);
    }
}
} // namespace

void serial_log_append(const char *data, size_t length)
{
    if (!data || !length || __atomic_load_n(&capped, __ATOMIC_ACQUIRE)) return;
    buffer.append(data, length);
}

extern "C" bool serial_log_write_allowed(vfs_node_t node)
{
    // Grant the synchronous caller access only to the file opened by the
    // kernel worker and only while that caller owns the append transaction.
    const auto task = get_current_task();
    return task && node && node == __atomic_load_n(&log_file, __ATOMIC_ACQUIRE) &&
           task == mutex_get_owner(&file_lock);
}

bool serial_log_write_now(const char *data, size_t length)
{
    if (!data || !length || __atomic_load_n(&started, __ATOMIC_ACQUIRE) != 2) return false;
    while (!__atomic_load_n(&file_initialized, __ATOMIC_ACQUIRE)) scheduler_sleep_ns(1000000ULL);
    if (mutex_lock(&file_lock)) return false;
    bool written = false;
    auto *file = __atomic_load_n(&log_file, __ATOMIC_RELAXED);
    if (file && !__atomic_load_n(&capped, __ATOMIC_ACQUIRE) && length <= payload_limit - log_offset)
    {
        const size_t count = write_bytes(file, data, length, log_offset);
        if (count) written = sync_file(file) && count == length;
    }
    mutex_unlock(&file_lock);
    return written;
}

bool serial_log_start()
{
    unsigned expected = 0;
    if (!__atomic_compare_exchange_n(&started, &expected, 1U, false, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED))
        return expected == 2;
    const int64_t tid = int64_t(create_kernel_thread((void *)worker, nullptr, (char *)"serial-file", nullptr));
    __atomic_store_n(&started, tid < 0 ? 0U : 2U, __ATOMIC_RELEASE);
    return tid >= 0;
}
