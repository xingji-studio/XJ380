#pragma once

#include <graphics/presentation_tracker.h>

struct SHEET;
namespace native_presentation
{
struct Batch
{
    uint64_t tickets[capacity];
    unsigned count;
};

bool supported();
uint64_t reserve(uint64_t owner);
// Metadata-only; caller owns the sheet manager lock.
void publish_locked(SHEET *sheet, uint64_t ticket, Area area = {});
uint64_t capture_locked(SHEET *sheet, Area source, Area *content);
// Transfer an existing capture reference into a deduplicated batch.
void take(Batch &batch, uint64_t &ticket);
void release(uint64_t ticket);
void finish(Batch &batch, bool displayed);
bool query(uint64_t owner, uint64_t ticket, Result &result);
bool cancel(uint64_t owner, uint64_t ticket);
void cancel_owner(uint64_t owner);
} // namespace native_presentation
