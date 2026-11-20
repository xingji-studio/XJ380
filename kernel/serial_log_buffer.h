#pragma once

#include <stdint.h>

namespace serial_log {
using size_t = __SIZE_TYPE__;
constexpr size_t queue_bytes = 512 * 1024;
constexpr size_t capture_chunk_bytes = 128;

// A producer can interrupt the consumer, another producer, or a formatter.
// Contention drops the incoming chunk instead of spinning on its interrupted
// owner. Preserve queued boot data when full; the consumer reports every loss.
struct Buffer
{
    char     bytes[queue_bytes]{};
    size_t   head{}, used{};
    unsigned busy{};
    uint64_t dropped{};

    void append(const char *data, size_t length)
    {
        while (length)
        {
            const size_t count = length < capture_chunk_bytes ? length : capture_chunk_bytes;
            if (__atomic_exchange_n(&busy, 1U, __ATOMIC_ACQUIRE))
                __atomic_fetch_add(&dropped, uint64_t(count), __ATOMIC_RELAXED);
            else
            {
                const size_t room = queue_bytes - used;
                const size_t accepted = count < room ? count : room;
                for (size_t i = 0; i < accepted; ++i) bytes[(head + used + i) % queue_bytes] = data[i];
                used += accepted;
                __atomic_fetch_add(&dropped, uint64_t(count - accepted), __ATOMIC_RELAXED);
                __atomic_store_n(&busy, 0U, __ATOMIC_RELEASE);
            }
            data += count;
            length -= count;
        }
    }

    size_t take(char *data, size_t capacity)
    {
        if (__atomic_exchange_n(&busy, 1U, __ATOMIC_ACQUIRE)) return 0;
        const size_t count = used < capacity ? used : capacity;
        for (size_t i = 0; i < count; ++i) data[i] = bytes[(head + i) % queue_bytes];
        head = (head + count) % queue_bytes;
        used -= count;
        __atomic_store_n(&busy, 0U, __ATOMIC_RELEASE);
        return count;
    }
};
} // namespace serial_log
