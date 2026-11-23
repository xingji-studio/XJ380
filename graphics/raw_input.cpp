#include <graphics/raw_input.h>
#include <cpu/lock.h>

extern uint64_t nanoTime();

namespace
{
constexpr unsigned input_capacity = 1024;
constexpr unsigned critical_reserve = 64;

spin_t input_lock = SPIN_INIT;
GraphicsRawInput entries[input_capacity];
unsigned input_head, input_count;
uint8_t source_buttons[2];
uint64_t pointer_epoch, next_sequence;
GraphicsInputOverflow overflow;
GraphicsInputClock input_clock;

uint64_t input_now()
{
    const auto clock = __atomic_load_n(&input_clock, __ATOMIC_ACQUIRE);
    return clock ? clock() : 0;
}

struct InputLock
{
    InputLock() { spin_lock(&input_lock); }
    ~InputLock() { spin_unlock(&input_lock); }
    InputLock(const InputLock &) = delete;
    InputLock &operator=(const InputLock &) = delete;
};

void push(const GraphicsRawInput &event)
{
    entries[(input_head + input_count) % input_capacity] = event;
    ++input_count;
}

void snapshot_buttons(GraphicsRawInput &event)
{
    event.source_buttons[0] = source_buttons[0];
    event.source_buttons[1] = source_buttons[1];
}

void resynchronize(uint64_t sequence, uint64_t queued_ns, uint64_t timestamp_ns = 0)
{
    // A full critical queue cannot block an IRQ producer. Explicitly abandon
    // this incomplete gesture/input stream, including the triggering event.
    // The consumer cancels its gesture and adopts levels without fake edges.
    input_head = input_count = 0;
    ++pointer_epoch;
    GraphicsRawInput event {};
    event.kind = GraphicsRawInputKind::Resync;
    event.pointer_epoch = pointer_epoch;
    event.sequence = sequence;
    event.timestamp_ns = timestamp_ns;
    event.queued_ns = queued_ns;
    event.buttons = source_buttons[0] | source_buttons[1];
    snapshot_buttons(event);
    push(event);
}
}

void graphics_input_publish_key(const ImeRawKey &key)
{
    const uint64_t queued_ns = input_now();
    InputLock lock;
    const uint64_t sequence = ++next_sequence;
    if (input_count == input_capacity)
    {
        ++overflow.critical_overflows;
        resynchronize(sequence, queued_ns);
        return;
    }
    GraphicsRawInput event {};
    event.kind = GraphicsRawInputKind::Key;
    event.key = key;
    event.pointer_epoch = pointer_epoch;
    event.captured_sheet = key.sheet;
    event.sequence = sequence;
    event.queued_ns = queued_ns;
    snapshot_buttons(event);
    push(event);
}

static void publish_mouse(GraphicsRawInputKind kind, int dx, int dy, int absolute_x, int absolute_y, uint8_t buttons,
                          int wheel, uint8_t source, uint64_t captured_sheet)
{
    // Only these two product-owned sources contribute button levels.
    if (source > 1) return;
    // Sample capture time before taking the IRQ-saving queue lock.
    const uint64_t timestamp_ns = nanoTime();
    const uint64_t queued_ns = input_now();
    InputLock lock;
    const uint64_t sequence = ++next_sequence;
    buttons &= 0x07;
    const bool source_changed = buttons != source_buttons[source];
    const uint8_t previous_combined = source_buttons[0] | source_buttons[1];
    source_buttons[source] = buttons;
    if ((source_buttons[0] | source_buttons[1]) != previous_combined) ++pointer_epoch;

    // A per-source edge is critical even if the other device already holds
    // the same logical button: dropping it would corrupt a later release.
    if (!source_changed && wheel == 0 && input_count >= input_capacity - critical_reserve)
    {
        ++overflow.motion_dropped;
        return;
    }
    if (input_count == input_capacity)
    {
        ++overflow.critical_overflows;
        resynchronize(sequence, queued_ns, timestamp_ns);
        return;
    }
    GraphicsRawInput event {};
    event.kind = kind;
    event.dx = dx;
    event.dy = dy;
    event.absolute_x = absolute_x;
    event.absolute_y = absolute_y;
    event.wheel = wheel;
    event.buttons = buttons;
    event.source = source;
    event.pointer_epoch = pointer_epoch;
    event.captured_sheet = captured_sheet;
    event.sequence = sequence;
    event.timestamp_ns = timestamp_ns;
    event.queued_ns = queued_ns;
    snapshot_buttons(event);
    push(event);
}

void graphics_input_publish_mouse(int dx, int dy, uint8_t buttons, int wheel, uint8_t source,
                                  uint64_t captured_sheet)
{
    publish_mouse(GraphicsRawInputKind::Mouse, dx, dy, 0, 0, buttons, wheel, source, captured_sheet);
}

void graphics_input_publish_absolute_mouse(int x, int y, uint8_t buttons, int wheel, uint64_t captured_sheet)
{
    publish_mouse(GraphicsRawInputKind::AbsoluteMouse, 0, 0, x, y, buttons, wheel, 0, captured_sheet);
}

bool graphics_input_pop(GraphicsRawInput *event)
{
    if (!event) return false;
    InputLock lock;
    if (!input_count) return false;
    *event = entries[input_head];
    input_head = (input_head + 1) % input_capacity;
    --input_count;
    return true;
}

void graphics_input_reset()
{
    const uint64_t timestamp_ns = nanoTime();
    const uint64_t queued_ns = input_now();
    InputLock lock;
    resynchronize(++next_sequence, queued_ns, timestamp_ns);
}

GraphicsInputOverflow graphics_input_take_overflow()
{
    InputLock lock;
    const auto result = overflow;
    overflow = {};
    return result;
}

void graphics_input_set_clock(GraphicsInputClock clock)
{
    __atomic_store_n(&input_clock, clock, __ATOMIC_RELEASE);
}
