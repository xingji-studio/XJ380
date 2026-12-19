// SPDX-License-Identifier: Apache-2.0
// Reuse the production wire/SHM fixture, not a second protocol implementation.
#define main surface_tree_test_main
#include "wayland_surface_tree.cpp"
#undef main

struct DisplayFixture : Fixture
{
    uint64_t next_ticket = 0, completed = 0;
    unsigned cancellations = 0;
    bool stale = false;
    static bool submit(void *opaque, uint32_t surface, const xjwayland::Frame &frame, uint64_t *ticket)
    {
        auto &self = *static_cast<DisplayFixture *>(opaque);
        *ticket = self.stale ? 0 : ++self.next_ticket;
        return Fixture::present(opaque, surface, frame);
    }
    static int poll(void *opaque, uint64_t ticket, xjwayland::PresentationTime *time)
    {
        auto &self = *static_cast<DisplayFixture *>(opaque);
        if (ticket > self.completed) return 0;
        *time = {123456789012345ULL, 0x100000002ULL, 0, 0};
        return 1;
    }
    static void cancel(void *opaque, uint64_t)
    { ++static_cast<DisplayFixture *>(opaque)->cancellations; }
    DisplayFixture()
    {
        // Extensions must be selected before the client's first registry.
        xjwayland::destroy(session);
        xjwayland::Backend backend = {};
        backend.context = this;
        backend.emit = emit;
        backend.map = map;
        backend.unmap = unmap;
        backend.close_fd = close;
        backend.present = present;
        backend.hide = hide;
        backend.title = title;
        backend.milliseconds = time;
        backend.output_width = 1280;
        backend.output_height = 720;
        session = xjwayland::create(backend);
        check(xjwayland::enable_presentation(session, {1, submit, poll, cancel}), "enable presentation");
        send(Wire(1, 1).word(2));
        bind(1, "wl_compositor", 4, 3);
        bind(2, "wl_shm", 1, 4);
        bind(3, "xdg_wm_base", 1, 5);
        bind(4, "wl_output", 2, 9);
        bind(16, "wp_presentation", 1, 8);
        send(Wire(4, 0).word(6).word(memory.size() * 4), true, 8);
        check(count(8, 0) == 1 && events.back().words[2] == 1, "CLOCK_MONOTONIC must be announced at bind");
        root();
    }
    void feedback(uint32_t id, uint32_t target = 10)
    { send(Wire(8, 1).word(target).word(id)); }
    void poll_events()
    { check(xjwayland::poll_presentation(session), "poll presentation"); }
};

int main()
{
    try
    {
        {
            DisplayFixture f;
            f.feedback(60);
            f.feedback(61);
            f.poll_events();
            check(f.next_ticket == 0 && !f.count(60, 1), "feedback must wait for commit");
            f.commit(10);
            f.poll_events();
            check(f.next_ticket == 1 && !f.count(60, 1), "publication is not display completion");
            f.send(Wire(8, 0)); // Destroying the factory must not destroy its feedbacks.
            f.completed = 1;
            f.poll_events();
            check(f.count(60, 0) == 1 && f.count(60, 1) == 1 && f.count(61, 1) == 1,
                  "one completion must resolve all feedbacks with sync_output");
            const Wire *presented = nullptr;
            for (const auto &event : f.events)
                if (event.words[0] == 60 && (event.words[1] & 0xffff) == 1) presented = &event;
            check(presented && presented->words.size() == 9 && presented->words[2] == 0 &&
                  presented->words[3] == 123456 && presented->words[4] == 789012345 &&
                  presented->words[5] == 0 && presented->words[6] == 1 && presented->words[7] == 2 &&
                  presented->words[8] == 0, "timestamps/sequence must be encoded without invented hardware flags");
            f.poll_events();
            check(f.count(60, 1) == 1, "feedback must complete exactly once");
        }
        {
            DisplayFixture f;
            f.subcompositor();
            f.sub();
            f.feedback(60, 20);
            f.attach(20, 0xffaabbcc);
            f.commit(20);
            f.poll_events();
            check(f.next_ticket == 0, "synchronized child feedback escaped its parent commit");
            f.feedback(61, 20);
            f.attach(20, 0xff123456);
            f.commit(20);
            check(f.count(60, 2) == 1, "superseded cached commit must be discarded");
            f.commit(10);
            check(f.next_ticket == 1 && !f.count(61, 1), "child must use the actual compound submission");
            f.completed = 1;
            f.poll_events();
            check(f.count(61, 1) == 1, "compound submission did not complete child feedback");
        }
        {
            DisplayFixture f;
            f.stale = true;
            f.feedback(60);
            f.commit(10);
            check(f.count(60, 2) == 1 && !f.count(60, 1), "resize-dropped frame must be discarded");
            f.surface(30);
            f.feedback(61, 30);
            f.send(Wire(30, 0));
            check(f.count(61, 2) == 1, "uncommitted feedback leaked on surface destruction");
            f.surface(30); // Reusing a surface number must not inherit old feedback.
            f.feedback(62, 30);
            f.commit(30);
            check(!f.count(62, 1), "unmapped surface must not be presented");
            f.send(Wire(30, 0));
            check(f.count(62, 2) == 1, "unmapped committed feedback leaked");
        }
        {
            DisplayFixture f;
            f.feedback(60);
            f.commit(10);
            xjwayland::destroy(f.session);
            f.session = nullptr;
            check(f.cancellations == 1, "disconnect must cancel the native observation");
        }
    }
    catch (const std::exception &error)
    {
        fprintf(stderr, "presentation: %s\n", error.what());
        return 1;
    }
    puts("presentation wire lifecycle passed");
    return 0;
}
