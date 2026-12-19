#pragma once

#include <stdint.h>

// Bounded metadata only. The caller serializes this tracker with the sheet
// manager lock. No allocation, clocks, task pointers or user memory live here.
namespace native_presentation
{
constexpr unsigned capacity = 256;

struct Result
{
    uint64_t nanoseconds, sequence;
    uint32_t status;
};

struct Area
{
    int32_t x, y;
    uint32_t width, height;
};

class Tracker
{
    struct Entry
    {
        uint64_t ticket, owner, generation, nanoseconds, sequence;
        int32_t x, y;
        uint32_t width, height, references, status;
        bool replaced;
    } entries[capacity]{};
    uint64_t next_ticket{};

    Entry *find(uint64_t ticket)
    {
        if (!ticket) return nullptr;
        for (auto &entry : entries)
            if (entry.ticket == ticket) return &entry;
        return nullptr;
    }

  public:
    uint64_t reserve(uint64_t owner)
    {
        if (next_ticket == 0x7fffffffffffffffULL) return 0;
        for (auto &entry : entries)
            if (!entry.ticket)
            {
                entry = {};
                entry.ticket = ++next_ticket;
                entry.owner = owner;
                return entry.ticket;
            }
        return 0;
    }

    void replace(uint64_t ticket)
    {
        Entry *entry = find(ticket);
        if (!entry) return;
        entry->replaced = true;
        if (!entry->references && !entry->status) entry->status = 2;
    }

    void publish(uint64_t ticket, uint64_t generation, int32_t x, int32_t y, uint32_t width, uint32_t height)
    {
        Entry *entry = find(ticket);
        if (!entry) return;
        entry->generation = generation;
        entry->x = x; entry->y = y;
        entry->width = width; entry->height = height;
        if (!width || !height) replace(ticket);
    }

    uint64_t capture(uint64_t ticket, uint64_t generation, int32_t x, int32_t y, uint32_t width, uint32_t height,
                     Area *area = nullptr)
    {
        Entry *entry = find(ticket);
        if (!entry || entry->status || entry->replaced) return 0;
        if (entry->generation != generation) { replace(ticket); return 0; }
        if (!width || !height || int64_t(x) >= int64_t(entry->x) + entry->width ||
            int64_t(y) >= int64_t(entry->y) + entry->height || int64_t(x) + width <= entry->x ||
            int64_t(y) + height <= entry->y) return 0;
        if (area)
        {
            const int64_t left = x > entry->x ? x : entry->x, top = y > entry->y ? y : entry->y;
            const int64_t right = int64_t(x) + width < int64_t(entry->x) + entry->width
                ? int64_t(x) + width : int64_t(entry->x) + entry->width;
            const int64_t bottom = int64_t(y) + height < int64_t(entry->y) + entry->height
                ? int64_t(y) + height : int64_t(entry->y) + entry->height;
            *area = {int32_t(left), int32_t(top), uint32_t(right - left), uint32_t(bottom - top)};
        }
        ++entry->references;
        return ticket;
    }

    // A capture reference survives replacement/deletion of the live window.
    // Only an observed display copy can turn that reference into 'presented'.
    void release(uint64_t ticket, bool displayed = false, uint64_t now = 0, uint64_t sequence = 0)
    {
        Entry *entry = find(ticket);
        if (!entry || !entry->references) return;
        if (displayed && !entry->status)
        {
            entry->status = 1;
            entry->nanoseconds = now;
            entry->sequence = sequence;
        }
        --entry->references;
        if (!entry->references && entry->replaced && !entry->status) entry->status = 2;
    }

    bool query(uint64_t owner, uint64_t ticket, Result &result)
    {
        Entry *entry = find(ticket);
        if (!entry || entry->owner != owner) return false;
        result = {entry->nanoseconds, entry->sequence, entry->status};
        return true;
    }

    bool cancel(uint64_t owner, uint64_t ticket)
    {
        Entry *entry = find(ticket);
        if (!entry || entry->owner != owner) return false;
        *entry = {};
        return true;
    }

    void cancel_owner(uint64_t owner)
    {
        for (auto &entry : entries)
            if (entry.ticket && entry.owner == owner) entry = {};
    }
};
} // namespace native_presentation
