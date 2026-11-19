#pragma once

#include <stdint.h>

// Product-private input records. The provider kernel does not consume this ABI.
struct ImeRawKey
{
    uint64_t type, value, sheet;
    uint32_t modifiers;
};

enum class GraphicsRawInputKind : uint8_t
{
    Key,
    Mouse,
    Resync,
    AbsoluteMouse,
};

struct GraphicsRawInput
{
    GraphicsRawInputKind kind;
    ImeRawKey key;
    int dx, dy, wheel;
    int absolute_x, absolute_y;
    uint8_t buttons, source; // Mouse source: 0 = PS/2, 1 = USB.
    uint64_t pointer_epoch;
    uint64_t captured_sheet;
    uint64_t sequence;
    // Resync restores these levels without synthesizing button edges.
    uint8_t source_buttons[2];
};

struct GraphicsInputOverflow
{
    uint64_t motion_dropped;
    uint64_t critical_overflows;
};

// Both producers publish under one IRQ-saving lock. Pure motion may be dropped
// under pressure to reserve space for keys, button transitions, and wheel input.
void graphics_input_publish_key(const ImeRawKey &key);
void graphics_input_publish_mouse(int dx, int dy, uint8_t buttons, int wheel,
                                  uint8_t source, uint64_t captured_sheet);
void graphics_input_publish_absolute_mouse(int x, int y, uint8_t buttons, int wheel,
                                           uint64_t captured_sheet);
bool graphics_input_pop(GraphicsRawInput *event);

// Security transitions discard queued input and publish the latest button
// levels as Resync. Callers must invalidate any focus-retarget mapping on it.
void graphics_input_reset();
GraphicsInputOverflow graphics_input_take_overflow();
