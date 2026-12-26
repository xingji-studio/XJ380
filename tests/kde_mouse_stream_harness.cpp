// SPDX-License-Identifier: Apache-2.0
#include <assert.h>
#include <input/kde_mouse_stream.h>
#include <linux/input.h>

using namespace xj380_mouse;
static_assert(sizeof(Event) == sizeof(input_event));
static_assert(btn_left == BTN_LEFT && btn_left + 1 == BTN_RIGHT && btn_left + 2 == BTN_MIDDLE);
static_assert(syn_dropped == SYN_DROPPED && rel_wheel == REL_WHEEL);

int main()
{
    Stream stream;
    auto first = stream.open();
    auto second = stream.open();
    first.monotonic = true;
    Event batch[16]{};
    assert(!stream.report(15, 0, 1, 0, 0, 0, 0)); // Native login.
    assert(!stream.readable(first));
    stream.set_active(true);
    assert(!stream.report(0, 0, 1, 0, 0, 0, 0)); // Still held across the handoff.
    assert(!stream.report(0, 0, 0, 0, 0, 0, 0)); // Don't emit a release without a press.
    assert(stream.report(8, -4, 1, -1, 0, 2'300'456'789, 7'654'321'000));
    assert(stream.readable(first) && stream.readable(second) && stream.buttons() == 1);
    assert(stream.read(first, batch, 16) == 5);
    assert(batch[0].type == EV_REL && batch[0].code == REL_X && batch[0].value == 8);
    assert(batch[0].seconds == 2 && batch[0].microseconds == 300456);
    assert(batch[1].code == REL_Y && batch[1].value == -4);
    assert(batch[2].code == REL_WHEEL && batch[2].value == -1);
    assert(batch[3].type == EV_KEY && batch[3].code == BTN_LEFT && batch[3].value == 1);
    assert(batch[4].type == EV_SYN && batch[4].code == SYN_REPORT);
    assert(!stream.readable(first) && stream.readable(second));
    assert(stream.read(second, batch, 1) == 1 && stream.read(second, batch + 1, 4) == 4);
    assert(batch[0].seconds == 7 && batch[0].microseconds == 654321);
    assert(!stream.report(0, 0, 1, 0, 1, 0, 0)); // A second source shares button level.
    assert(!stream.report(0, 0, 0, 0, 0, 0, 0));
    assert(stream.report(0, 0, 0, 0, 1, 0, 0));
    assert(stream.read(first, batch, 16) == 2);
    assert(batch[0].type == EV_KEY && batch[0].code == BTN_LEFT && batch[0].value == 0);
    assert(stream.report(1, 0, 0, 0, 0, 0, 0));
    stream.set_active(false);
    assert(!stream.readable(first) && !stream.read(first, batch, 16));
    stream.set_active(true);
    assert(!stream.readable(first)); // Old reports must not survive ownership loss.
    for (int i = 1; i <= 80; ++i) assert(stream.report(i, 0, 0, 0, 0, 0, 0));
    assert(stream.read(first, batch, 1) == 1 && batch[0].type == EV_SYN && batch[0].code == SYN_DROPPED);
    assert(stream.read(first, batch, 2) == 2 && batch[0].value == 17 && batch[1].code == SYN_REPORT);
}
