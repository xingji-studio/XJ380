#include <graphics/presentation.h>
#include <graphics/sheet.h>
#include <fbdev.h>
#include <proto.hpp>

namespace native_presentation
{
static Tracker tracker;

bool supported()
{
    // The firmware endpoint has an observable CPU copy. Redirected/native GPU
    // output needs its own exact scanout-fence handoff before opting in; copying
    // into its intermediate mirror is NOT presentation.
    return fbdev_direct_presentation_epoch() != 0;
}

uint64_t reserve(uint64_t owner)
{
    lock_sheet_manager();
    uint64_t ticket = tracker.reserve(owner);
    unlock_sheet_manager();
    return ticket;
}

void publish_locked(SHEET *sheet, uint64_t ticket, Area area)
{
    tracker.replace(sheet->presentation_ticket);
    sheet->presentation_ticket = ticket;
    tracker.publish(ticket, sheet->buffer_generation, area.x, area.y, area.width, area.height);
}

uint64_t capture_locked(SHEET *sheet, Area source, Area *content)
{
    return tracker.capture(sheet->presentation_ticket, sheet->buffer_generation, source.x, source.y,
                           source.width, source.height, content);
}

void take(Batch &batch, uint64_t &ticket)
{
    if (!ticket) return;
    for (unsigned i = 0; i < batch.count; ++i)
        if (batch.tickets[i] == ticket)
        {
            release(ticket);
            ticket = 0;
            return;
        }
    // At most capacity tickets can be alive, so a unique capture always fits.
    if (batch.count < capacity) batch.tickets[batch.count++] = ticket;
    else release(ticket);
    ticket = 0;
}

void release(uint64_t ticket)
{
    if (!ticket) return;
    lock_sheet_manager();
    tracker.release(ticket);
    unlock_sheet_manager();
}

void finish(Batch &batch, bool displayed)
{
    if (!batch.count) return;
    const uint64_t now = bootNanoTime(); // Linux CLOCK_MONOTONIC uses this boot-relative domain.
    lock_sheet_manager();
    for (unsigned i = 0; i < batch.count; ++i)
        tracker.release(batch.tickets[i], displayed, now);
    batch.count = 0;
    unlock_sheet_manager();
}

bool query(uint64_t owner, uint64_t ticket, Result &result)
{
    lock_sheet_manager();
    bool found = tracker.query(owner, ticket, result);
    unlock_sheet_manager();
    return found;
}

bool cancel(uint64_t owner, uint64_t ticket)
{
    lock_sheet_manager();
    bool found = tracker.cancel(owner, ticket);
    unlock_sheet_manager();
    return found;
}

void cancel_owner(uint64_t owner)
{
    lock_sheet_manager();
    tracker.cancel_owner(owner);
    unlock_sheet_manager();
}
} // namespace native_presentation
