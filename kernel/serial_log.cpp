#include "serial_log_buffer.h"
#include <errno.h>
#include <fs/vfs/vfs.h>
#include <ioctl.h>
#include <proto.hpp>
#include <serial_log.h>
#include <task/scheduler.h>

namespace {
constexpr size_t file_limit = 16 * 1024 * 1024;
constexpr size_t tail_reserve = 256;
constexpr char current_path[] = "/var/log/xj380/serial-current.log";
constexpr char previous_path[] = "/var/log/xj380/serial-previous.log";
constexpr char fallback_path[] = "/tmp/xj380-serial.log";
serial_log::Buffer buffer;
unsigned started;
bool capped;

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
        size_t done = 0;
        while (done < read)
        {
            const size_t written = vfs_write(previous, chunk + done, offset + done, read - done);
            if (!written || written > read - done)
            {
                good = false;
                break;
            }
            done += written;
        }
        offset += read;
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
    if (!file)
    {
        write_serial_string("serial log: no writable log file; boot data retained in memory\n");
        return;
    }
    write_serial_fmt("serial log: capture file=%s\n", path);
    // Private pending bytes survive short writes and transient storage errors.
    // No filesystem operation runs while the producer gate is owned.
    char pending[4096];
    size_t count = 0, done = 0, offset = 0;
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
            if (offset + count > file_limit - tail_reserve)
            {
                __atomic_store_n(&capped, true, __ATOMIC_RELEASE);
                count = size_t(snprintf(pending, sizeof(pending),
                                       "\n[serial file: 16 MiB limit reached; capture stopped; dropped bytes=%llu]\n",
                                       (unsigned long long)__atomic_load_n(&buffer.dropped, __ATOMIC_RELAXED)));
            }
        }
        if (done < count)
        {
            const size_t written = vfs_write(file, pending + done, offset, count - done);
            if (written && written <= count - done)
            {
                done += written;
                offset += written;
                if (done == count)
                {
                    sync_file(file);
                    if (__atomic_load_n(&capped, __ATOMIC_ACQUIRE)) break;
                }
            }
            else
            {
                // Retry the same bytes without consuming any newer boot data.
                scheduler_sleep_ns(1000000000ULL);
                continue;
            }
        }
        scheduler_sleep_ns(count ? 1000000ULL : 250000000ULL);
    }
    vfs_close(file);
}
} // namespace

void serial_log_append(const char *data, size_t length)
{
    if (!data || !length || __atomic_load_n(&capped, __ATOMIC_ACQUIRE)) return;
    buffer.append(data, length);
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
