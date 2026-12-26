#pragma once

#include <stdint.h>

namespace xj380_mouse
{
constexpr uint16_t ev_syn = 0, ev_key = 1, ev_rel = 2;
constexpr uint16_t syn_report = 0, syn_dropped = 3;
constexpr uint16_t rel_x = 0, rel_y = 1, rel_wheel = 8;
constexpr uint16_t btn_left = 0x110;

struct Event
{
    int64_t seconds, microseconds;
    uint16_t type, code;
    int32_t value;
};
static_assert(sizeof(Event) == 24, "Linux x86-64 input_event ABI");

// Call under the adapter's IRQ-safe lock. Readers independently replay
// complete reports; a slow reader cannot consume another reader's events.
class Stream
{
    struct Change
    {
        uint16_t type, code;
        int32_t value;
    };
    struct Packet
    {
        uint64_t monotonic, realtime;
        Change changes[7];
        unsigned count;
    };
    static constexpr unsigned capacity = 64;
    Packet packets_[capacity]{};
    uint64_t next_{}, start_{}, epoch_{};
    uint8_t physical_[2]{}, suppressed_{}, visible_{};
    bool active_{};

    static Event event(uint64_t ns, uint16_t type, uint16_t code, int32_t value)
    {
        return {int64_t(ns / 1'000'000'000), int64_t((ns / 1'000) % 1'000'000), type, code, value};
    }

public:
    struct Reader
    {
        uint64_t epoch, next;
        unsigned offset;
        bool monotonic;
    };
    Reader open() const { return {epoch_, next_, 0, false}; }
    uint8_t buttons() const { return visible_; }

    void set_active(bool active)
    {
        if (active_ == active) return;
        active_ = active;
        start_ = next_;
        ++epoch_;
        visible_ = 0;
        // Never forward the release of a button held during the native login.
        suppressed_ = physical_[0] | physical_[1];
    }

    bool report(int dx, int dy, uint8_t buttons, int wheel, uint8_t source, uint64_t monotonic, uint64_t realtime)
    {
        if (source >= 2) return false;
        physical_[source] = buttons & 7;
        if (!active_) return false;
        const uint8_t combined = physical_[0] | physical_[1];
        suppressed_ &= combined;
        const uint8_t levels = combined & ~suppressed_;
        auto &packet = packets_[next_ % capacity];
        unsigned count = 0;
        if (dx) packet.changes[count++] = {ev_rel, rel_x, dx};
        if (dy) packet.changes[count++] = {ev_rel, rel_y, dy};
        if (wheel) packet.changes[count++] = {ev_rel, rel_wheel, wheel};
        for (unsigned bit = 0; bit < 3; ++bit)
            if ((levels ^ visible_) & (1U << bit))
                packet.changes[count++] = {ev_key, uint16_t(btn_left + bit), (levels >> bit) & 1};
        visible_ = levels;
        if (!count) return false;
        packet.changes[count++] = {ev_syn, syn_report, 0};
        packet.count = count;
        packet.monotonic = monotonic;
        packet.realtime = realtime;
        ++next_;
        return true;
    }

    bool readable(const Reader &reader) const
    {
        return active_ && (reader.epoch == epoch_ ? reader.next : start_) != next_;
    }

    unsigned read(Reader &reader, Event *out, unsigned limit)
    {
        if (!limit || !active_) return 0;
        if (reader.epoch != epoch_)
        {
            reader.epoch = epoch_;
            reader.next = start_;
            reader.offset = 0;
        }
        unsigned count = 0;
        if (next_ - reader.next > capacity)
        {
            // The consumer refreshes button state with EVIOCGKEY after the
            // next SYN_REPORT. Never replay an incomplete overwritten packet.
            reader.next = next_ - capacity;
            reader.offset = 0;
            const auto &packet = packets_[reader.next % capacity];
            out[count++] = event(reader.monotonic ? packet.monotonic : packet.realtime, ev_syn, syn_dropped, 0);
        }
        while (count < limit && reader.next != next_)
        {
            const auto &packet = packets_[reader.next % capacity];
            const auto &change = packet.changes[reader.offset++];
            out[count++] = event(reader.monotonic ? packet.monotonic : packet.realtime, change.type,
                                 change.code, change.value);
            if (reader.offset == packet.count)
            {
                reader.offset = 0;
                ++reader.next;
            }
        }
        return count;
    }
};
} // namespace xj380_mouse
