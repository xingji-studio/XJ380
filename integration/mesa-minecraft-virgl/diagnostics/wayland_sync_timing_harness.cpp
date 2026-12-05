// SPDX-License-Identifier: Apache-2.0
#include "server.h"
#include "sync_timing.h"
#include "transport.h"

#include <assert.h>
#include <errno.h>
#include <stdio.h>

namespace
{
struct Fixture
{
    native_wayland::OutputQueue output;
    native_wayland::SyncTiming timing;
    int64_t next_write;
    uint64_t dispatch;
    size_t emit_calls;
    size_t fail_emit;
};

Fixture fixture;
uint64_t clock_ns;
uint64_t now() { return ++clock_ns; }

int64_t send(void *context, const void *, size_t bytes, int fd)
{
    auto &state = *static_cast<Fixture *>(context);
    assert(fd == -1);
    if (state.next_write > 0)
    {
        assert(uint64_t(state.next_write) <= bytes);
        state.timing.wrote(uint64_t(state.next_write), now);
    }
    return state.next_write;
}

const native_wayland::Transport transport = {&fixture, nullptr, nullptr, send};

bool emit(void *context, const void *bytes, size_t length)
{
    auto &state = *static_cast<Fixture *>(context);
    assert(context == &fixture);
    if (++state.emit_calls == state.fail_emit) return false;
    return state.output.append(transport, bytes, length);
}

void flush(int64_t accepted)
{
    fixture.next_write = accepted;
    assert(fixture.output.flush(transport));
}

void sync_request(xjwayland::Session *session, uint32_t callback, bool accepted = true)
{
    const uint32_t request[] = {1, 12U << 16, callback};
    assert(xjwayland::feed(session, request, sizeof(request)) == accepted);
}
} // namespace

void xjwayland::note_display_sync(void *context, uint32_t callback, bool enqueued)
{
    auto &state = *static_cast<Fixture *>(context);
    assert(context == &fixture);
    if (enqueued)
        state.timing.enqueue(state.dispatch, now(), state.output.end - state.output.begin, callback, 7);
    else
        state.dispatch = now();
}

int main()
{
    xjwayland::Backend backend = {};
    backend.context = &fixture;
    backend.emit = emit;
    backend.map = [](void *, int, size_t) -> void * { return nullptr; };
    backend.unmap = [](void *, void *, size_t) {};
    backend.close_fd = [](void *, int) {};
    backend.present = [](void *, uint32_t, const xjwayland::Frame &) { return false; };
    backend.hide = [](void *, uint32_t) {};
    backend.title = [](void *, uint32_t, const char *) {};
    backend.milliseconds = [](void *) { return 0U; };
    backend.output_width = 854;
    backend.output_height = 480;
    auto *session = xjwayland::create(backend);
    assert(session);

    // Each sync queues a 12-byte done followed by a 12-byte delete_id.
    sync_request(session, 2);
    sync_request(session, 3);
    auto &timing = fixture.timing;
    auto &first = timing.spans[0];
    auto &second = timing.spans[1];
    assert(timing.count == 2 && first.stream_end == 12 && second.stream_end == 36);
    assert(first.callback == 2 && second.callback == 3 && first.frame == 7 && second.frame == 7);
    assert(first.dispatch < first.enqueued && first.enqueued < second.dispatch && second.dispatch < second.enqueued);
    flush(11);
    flush(-EAGAIN);
    flush(-EINTR);
    assert(timing.sent_bytes == 11 && !first.sent && !second.sent);
    flush(1);
    assert(first.sent == clock_ns && first.sent >= second.enqueued && !second.sent);
    flush(36);
    assert(second.sent == clock_ns && first.sent < second.sent && fixture.output.begin == fixture.output.end);

    // Offset accounting must survive queue compaction and still separate done
    // from delete_id. Both replies in one write share the return timestamp.
    static uint8_t backlog[native_wayland::OutputQueue::capacity - 8];
    assert(fixture.output.append(transport, backlog, sizeof(backlog)));
    flush(sizeof(backlog) - 3);
    sync_request(session, 2);
    sync_request(session, 3);
    assert(fixture.output.begin == 0 && fixture.output.end == 51);
    auto &third = timing.spans[2];
    auto &fourth = timing.spans[3];
    assert(third.stream_end == 48 + sizeof(backlog) + 12);
    assert(fourth.stream_end == third.stream_end + 24);
    flush(39);
    assert(third.sent == clock_ns && fourth.sent == third.sent && fixture.output.end - fixture.output.begin == 12);
    flush(12);

    fixture.fail_emit = fixture.emit_calls + 1;
    sync_request(session, 4, false);
    assert(timing.count == 4);
    xjwayland::destroy(session);

    // A full ledger reports dropped records without overwriting its last row.
    const auto last_done = fourth.stream_end;
    for (uint32_t index = timing.count; index < timing.capacity; ++index)
    {
        const auto dispatch = now();
        const auto stream_end = last_done + uint64_t(index) * 24;
        timing.enqueue(dispatch, now(), stream_end - timing.sent_bytes, 5, 8);
    }
    const auto stream_end = timing.spans[timing.capacity - 1].stream_end;
    timing.enqueue(clock_ns, clock_ns, 1, 6, 8);
    assert(timing.count == timing.capacity && timing.dropped == 1 &&
           timing.spans[timing.capacity - 1].stream_end == stream_end);
    puts("Wayland sync timing: short writes, EAGAIN, EINTR, compaction, failed enqueue and capacity passed");
}
