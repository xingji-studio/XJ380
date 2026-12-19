#include <graphics/presentation_tracker.h>
#include <cassert>

int main()
{
    native_presentation::Tracker tracker;
    native_presentation::Result result{};
    auto old = tracker.reserve(10);
    tracker.publish(old, 4, 12, 27, 640, 480);
    assert(!tracker.capture(old, 4, 0, 0, 12, 27)); // Server border is not client content.
    assert(tracker.capture(old, 4, 12, 27, 640, 480) == old);
    assert(tracker.query(10, old, result) && result.status == 0);
    assert(!tracker.query(11, old, result));
    tracker.replace(old);
    auto newer = tracker.reserve(10);
    tracker.publish(newer, 4, 12, 27, 640, 480);
    assert(tracker.capture(newer, 4, 12, 27, 640, 480) == newer);
    tracker.release(old, true, 100, 7); // Old private capture really reached the framebuffer.
    assert(tracker.query(10, old, result) && result.status == 1 && result.nanoseconds == 100);
    assert(tracker.query(10, newer, result) && result.status == 0); // No global-latest timestamp reuse.
    tracker.replace(newer);
    tracker.release(newer); // Capture failed; it was never displayed.
    assert(tracker.query(10, newer, result) && result.status == 2);
    assert(!tracker.cancel(11, old));
    assert(tracker.cancel(10, old));
    auto reused = tracker.reserve(10);
    assert(reused != old);
    tracker.release(old, true, 200, 8); // Stale callbacks cannot complete a reused slot.
    assert(tracker.query(10, reused, result) && result.status == 0);
    tracker.publish(reused, 9, 0, 0, 10, 10);
    assert(!tracker.capture(reused, 10, 0, 0, 10, 10)); // Resized backing is not the submitted content.
    assert(tracker.query(10, reused, result) && result.status == 2);
    tracker.cancel_owner(10);
    for (unsigned i = 0; i < native_presentation::capacity; ++i) assert(tracker.reserve(20));
    assert(!tracker.reserve(20));
    tracker.cancel_owner(20);
    assert(tracker.reserve(30));
}
