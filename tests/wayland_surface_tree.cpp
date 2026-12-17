// SPDX-License-Identifier: Apache-2.0
#include "../OpenXJ380/user/wayland/server.h"
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <string>
#include <vector>

static void check(bool condition, const char *message)
{
    if (!condition) throw std::runtime_error(message);
}

struct Wire
{
    std::vector<uint32_t> words;
    Wire(uint32_t object, uint32_t opcode) : words{object, opcode} {}
    Wire &word(uint32_t value)
    {
        words.push_back(value);
        return *this;
    }
    Wire &string(const char *value)
    {
        size_t size = strlen(value) + 1;
        word(uint32_t(size));
        size_t offset = words.size();
        words.resize(offset + (size + 3) / 4);
        memcpy(words.data() + offset, value, size);
        return *this;
    }
};

struct Fixture
{
    xjwayland::Session   *session = nullptr;
    std::vector<Wire>     events;
    std::vector<uint32_t> memory = std::vector<uint32_t>(1024, 0xff102030);
    std::vector<uint32_t> pixels;
    uint32_t              presents = 0, width = 0, height = 0, next = 100;
    int32_t               origin_x = 0, origin_y = 0;
    unsigned              captures = 0, capture_reads = 0;
    struct Image
    { std::vector<uint32_t> pixels; };
    static void *import_image(void *opaque, int, const xjwayland::Dmabuf &image)
    {
        auto &self = *static_cast<Fixture *>(opaque);
        return new Image{std::vector<uint32_t>(size_t(image.width) * image.height, self.memory[0])};
    }
    static bool snapshot(void *, void *image, uint8_t *pixels)
    {
        auto &source = *static_cast<Image *>(image);
        memcpy(pixels, source.pixels.data(), source.pixels.size() * 4);
        return true;
    }
    static void destroy_image(void *, void *image)
    { delete static_cast<Image *>(image); }
    static void *capture(void *opaque, void *image)
    {
        ++static_cast<Fixture *>(opaque)->captures;
        return new Image(*static_cast<Image *>(image));
    }
    static bool read_capture(void *opaque, void *image, uint8_t *pixels)
    {
        ++static_cast<Fixture *>(opaque)->capture_reads;
        return snapshot(opaque, image, pixels);
    }
    static bool emit(void *opaque, const void *bytes, size_t size)
    {
        auto &self = *static_cast<Fixture *>(opaque);
        Wire  event(0, 0);
        event.words.resize(size / 4);
        memcpy(event.words.data(), bytes, size);
        self.events.push_back(event);
        return true;
    }
    static void *map(void *opaque, int, size_t)
    { return static_cast<Fixture *>(opaque)->memory.data(); }
    static void unmap(void *, void *, size_t) {}
    static void close(void *, int) {}
    static bool present(void *opaque, uint32_t id, const xjwayland::Frame &frame)
    {
        auto &self = *static_cast<Fixture *>(opaque);
        check(id == 10, "child must be composed into its root, not a native window");
        check(frame.pixels && !frame.capture, "fixture expects CPU pixels");
        ++self.presents;
        self.width    = frame.content_width;
        self.height   = frame.content_height;
        self.origin_x = frame.origin_x;
        self.origin_y = frame.origin_y;
        self.pixels.resize(size_t(self.width) * self.height);
        for (uint32_t y = 0; y < self.height; ++y)
            for (uint32_t x = 0; x < self.width; ++x)
                memcpy(&self.pixels[size_t(y) * self.width + x],
                       frame.pixels + size_t(frame.y + int32_t(y)) * frame.scale * frame.stride +
                           size_t(frame.x + int32_t(x)) * frame.scale * 4,
                       4);
        return true;
    }
    static void     hide(void *, uint32_t) {}
    static void     title(void *, uint32_t, const char *) {}
    static uint32_t time(void *)
    { return 77; }
    static bool emit_fd(void *opaque, const void *bytes, size_t size, int)
    { return emit(opaque, bytes, size); }
    static bool seat(void *)
    { return true; }
    Fixture()
    {
        xjwayland::Backend backend                = {};
        backend.context                           = this;
        backend.emit                              = emit;
        backend.map                               = map;
        backend.unmap                             = unmap;
        backend.close_fd                          = close;
        backend.present                           = present;
        backend.hide                              = hide;
        backend.title                             = title;
        backend.milliseconds                      = time;
        backend.output_width                      = 1280;
        backend.output_height                     = 720;
        backend.emit_fd                           = emit_fd;
        backend.seat_ready                        = seat;
        backend.keymap_fd                         = 7;
        backend.keymap_size                       = 10;
        static const xjwayland::DmabufBackend gpu = {import_image, snapshot,      destroy_image,
                                                     capture,      destroy_image, read_capture};
        backend.dmabuf                            = &gpu;
        session                                   = xjwayland::create(backend);
        check(session, "create server");
        send(Wire(1, 1).word(2));
        bind(1, "wl_compositor", 4, 3);
        bind(2, "wl_shm", 1, 4);
        bind(3, "xdg_wm_base", 1, 5);
        send(Wire(4, 0).word(6).word(memory.size() * 4), true, 8);
    }
    ~Fixture()
    { xjwayland::destroy(session); }
    bool send(Wire request, bool expected = true, int fd = -1)
    {
        request.words[1] |= uint32_t(request.words.size() * 4) << 16;
        bool result = xjwayland::feed(session, request.words.data(), request.words.size() * 4, fd < 0 ? nullptr : &fd,
                                      fd < 0 ? 0 : 1);
        if (result != expected)
            throw std::runtime_error(std::string("request ") + std::to_string(request.words[0]) + "/" +
                                     std::to_string(request.words[1] & 0xffff) + ": " + xjwayland::last_error(session));
        return result;
    }
    void bind(uint32_t name, const char *interface, uint32_t version, uint32_t id)
    { send(Wire(2, 0).word(name).string(interface).word(version).word(id)); }
    void surface(uint32_t id)
    { send(Wire(3, 0).word(id)); }
    uint32_t serial(uint32_t id)
    {
        for (auto iterator = events.rbegin(); iterator != events.rend(); ++iterator)
            if (iterator->words[0] == id && (iterator->words[1] & 0xffff) == 0) return iterator->words[2];
        throw std::runtime_error("missing configure");
    }
    unsigned count(uint32_t id, unsigned opcode)
    {
        return std::count_if(events.begin(), events.end(), [&](const Wire &event) {
            return event.words[0] == id && (event.words[1] & 0xffff) == opcode;
        });
    }
    void commit(uint32_t id)
    { send(Wire(id, 6)); }
    void attach(uint32_t id, uint32_t color, uint32_t width = 2, uint32_t height = 2)
    {
        uint32_t buffer = next++;
        std::fill(memory.begin() + (buffer - 100) * 16, memory.begin() + (buffer - 100) * 16 + width * height, color);
        send(Wire(6, 0).word(buffer).word((buffer - 100) * 64).word(width).word(height).word(width * 4).word(0));
        send(Wire(id, 1).word(buffer).word(0).word(0));
    }
    void root()
    {
        surface(10);
        send(Wire(5, 2).word(11).word(10));
        send(Wire(11, 1).word(12));
        commit(10);
        send(Wire(11, 4).word(serial(11)));
        attach(10, 0xff102030, 4, 4);
        commit(10);
    }
    void sub(uint32_t id = 20, uint32_t role = 21, uint32_t parent = 10)
    {
        surface(id);
        send(Wire(7, 1).word(role).word(id).word(parent));
    }
    void subcompositor()
    { bind(11, "wl_subcompositor", 1, 7); }
};

static void protocol_error(Fixture &fixture, uint32_t object, uint32_t code)
{
    bool found = false;
    for (const Wire &event : fixture.events)
        if (event.words[0] == 1 && (event.words[1] & 0xffff) == 0)
            found |= event.words[2] == object && event.words[3] == code;
    check(found, "wrong protocol error object/code");
}

static void viewport_case(Fixture &f, const std::string &scenario)
{
    f.subcompositor();
    f.root();
    f.bind(12, "wp_single_pixel_buffer_manager_v1", 1, 70);
    f.bind(13, "wp_viewporter", 1, 71);
    if (scenario == "single-lifetime")
    {
        f.send(Wire(70, 1).word(80).word(0xffffffff).word(0).word(0).word(0xffffffff));
        f.send(Wire(10, 1).word(80).word(0).word(0));
        f.send(Wire(80, 0)); // Pending surface owns a reference after buffer destruction.
        f.send(Wire(70, 1).word(80).word(0).word(0).word(0xffffffff).word(0xffffffff));
        f.send(Wire(70, 0)); // Manager destruction must not destroy its buffers.
        f.commit(10);
        check(f.width == 1 && f.height == 1 && f.pixels[0] == 0xffff0000,
              "destroy/reuse changed already attached single-pixel content");
        check(f.count(80, 0) == 0, "release sent to a destroyed/reused buffer ID");
        f.send(Wire(10, 1).word(80).word(0).word(0));
        f.commit(10);
        check(f.pixels[0] == 0xff0000ff && f.count(80, 0) == 1, "reused buffer content/release incorrect");
        f.commit(10);
        check(f.count(80, 0) == 1, "state-only commit released the same buffer again");
        return;
    }
    if (scenario == "single-alpha" || scenario == "viewport-sync")
    {
        f.sub();
        f.send(Wire(70, 1).word(80).word(0x40404040).word(0).word(0).word(0x80808080));
        f.send(Wire(71, 1).word(81).word(20));
        f.send(Wire(81, 2).word(3).word(2));
        f.send(Wire(20, 1).word(80).word(0).word(0));
        f.commit(20);
        f.send(Wire(81, 2).word(1).word(1)); // Must not mutate the previous child snapshot.
        f.commit(10);
        check(f.pixels[0] == 0xff481018 && f.pixels[6] == 0xff481018 && f.pixels[7] == 0xff102030,
              "premultiplied color, normalized 32-bit channels or cached destination incorrect");
        if (scenario == "viewport-sync")
        {
            f.commit(20);
            f.commit(10);
            check(f.pixels[0] == 0xff481018 && f.pixels[1] == 0xff102030 && f.pixels[4] == 0xff102030,
                  "second child commit did not apply pending destination");
        }
        return;
    }
    if (scenario == "viewport-sync-destroy")
    {
        f.sub();
        f.attach(20, 0xffabcdef);
        f.send(Wire(71, 1).word(81).word(20));
        f.send(Wire(81, 2).word(4).word(4));
        f.commit(20);
        f.send(Wire(81, 0));
        f.send(Wire(71, 1).word(81).word(20));
        f.send(Wire(81, 2).word(1).word(1));
        f.commit(10);
        check(f.pixels[15] == 0xffabcdef, "viewport destruction/reuse mutated an already cached child");
        f.commit(20);
        f.commit(10);
        check(f.pixels[0] == 0xffabcdef && f.pixels[1] == 0xff102030,
              "replacement viewport did not apply on the next child commit");
        return;
    }
    f.send(Wire(71, 1).word(81).word(10));
    if (scenario == "viewport-gpu")
    {
        f.bind(7, "zwp_linux_dmabuf_v1", 3, 60);
        f.send(Wire(60, 1).word(61));
        f.send(Wire(61, 1).word(0).word(0).word(8).word(0x00ffffff).word(0xffffffff), true, 9);
        f.memory[0] = 0x00112233;
        f.send(Wire(61, 3).word(62).word(2).word(2).word(0x34325258).word(0));
        f.send(Wire(10, 1).word(62).word(0).word(0));
        f.send(Wire(81, 2).word(2).word(2));
        f.commit(10);
        check(f.captures == 1 && f.count(62, 0) == 1, "GPU buffer was not captured before release");
        f.memory[0] = 0xffffffff;
        f.send(Wire(62, 0));
        f.send(Wire(81, 2).word(4).word(4));
        f.commit(10);
        check(f.width == 4 && f.height == 4 && f.capture_reads == 1 && f.pixels[15] == 0xff112233,
              "viewport-only commit did not scale the immutable GPU capture");
        f.commit(10);
        check(f.capture_reads == 1, "viewport repaint reread the released GPU producer");
        return;
    }
    if (scenario == "viewport-duplicate")
    {
        f.send(Wire(71, 1).word(82).word(10), false);
        protocol_error(f, 71, 0);
        return;
    }
    if (scenario == "viewport-no-surface" || scenario == "viewport-dead-destroy")
    {
        f.send(Wire(12, 0));
        f.send(Wire(11, 0));
        f.send(Wire(10, 0));
        f.surface(10); // A viewport must not attach itself to a recycled numeric ID.
        if (scenario == "viewport-dead-destroy")
        {
            f.send(Wire(81, 0));
            f.send(Wire(71, 1).word(82).word(10));
        }
        else
        {
            f.send(Wire(81, 2).word(2).word(2), false);
            protocol_error(f, 81, 3);
        }
        return;
    }
    if (scenario == "viewport-bad-value")
    {
        f.send(Wire(81, 1).word(-256).word(0).word(-256).word(-256), false);
        protocol_error(f, 81, 0);
        return;
    }
    if (scenario == "viewport-bad-size")
    {
        f.send(Wire(81, 1).word(0).word(0).word(384).word(256));
        f.send(Wire(10, 6), false);
        protocol_error(f, 81, 1);
        return;
    }
    if (scenario == "viewport-outside")
    {
        f.send(Wire(81, 2).word(1).word(1));
        f.send(Wire(81, 1).word(0x7fffffff).word(0).word(0x7fffffff).word(256));
        f.send(Wire(10, 6), false);
        protocol_error(f, 81, 2);
        return;
    }
    if (scenario == "viewport-null")
    {
        f.send(Wire(10, 1).word(0).word(0).word(0));
        f.send(Wire(81, 1).word(0x7fffffff).word(0).word(256).word(256));
        f.commit(10); // NULL buffers have no source bounds to validate.
        check(f.count(1, 0) == 0, "NULL buffer rejected viewport source bounds");
        return;
    }
    if (scenario == "viewport-crop" || scenario == "viewport-scale-source" || scenario == "viewport-source-only" ||
        scenario == "viewport-fractional")
    {
        f.attach(10, 0, 4, 4);
        size_t start = (f.next - 1 - 100) * 16;
        for (unsigned i = 0; i < 16; ++i)
            f.memory[start + i] = 0xff000000 | i;
        if (scenario == "viewport-scale-source")
        {
            f.send(Wire(10, 8).word(2));
            f.send(Wire(81, 1).word(128).word(128).word(256).word(256));
        }
        else if (scenario == "viewport-fractional")
            f.send(Wire(81, 1).word(384).word(384).word(384).word(384));
        else
            f.send(Wire(81, 1).word(256).word(256).word(512).word(512));
        if (scenario == "viewport-source-only")
        {
            f.commit(10);
            check(f.width == 2 && f.height == 2 && f.pixels[0] == 0xff000005 && f.pixels[3] == 0xff00000a,
                  "source-only viewport did not crop the surface to integral source dimensions");
            return;
        }
        f.send(Wire(81, 2).word(4).word(4));
        f.commit(10);
        check(f.width == 4 && f.height == 4 && f.pixels[0] == 0xff000005 && f.pixels[3] == 0xff000006 &&
                  f.pixels[12] == 0xff000009 && f.pixels[15] == 0xff00000a,
              "crop sampling or transform-before-scale-before-viewport order incorrect");
        return;
    }
    f.send(Wire(81, 2).word(8).word(2));
    check(f.width == 4 && f.height == 4, "viewport changed surface before commit");
    std::fill(f.memory.begin(), f.memory.end(), 0xffffffff); // Released SHM must not be read again.
    f.commit(10);
    check(f.width == 8 && f.height == 2 && f.pixels[15] == 0xff102030,
          "state-only viewport commit lost retained pixels or destination dimensions");
    if (scenario == "viewport-input")
    {
        f.bind(5, "wl_seat", 5, 50);
        f.send(Wire(50, 0).word(51));
        check(xjwayland::pointer_motion(f.session, 10, 7 * 256, 256, 1), "motion to scaled surface");
        check(f.count(51, 0) == 1, "input hit testing used raw buffer rather than viewport destination size");
        check(xjwayland::pointer_motion(f.session, 10, 8 * 256, 256, 2), "motion outside scaled surface");
        check(f.count(51, 1) == 1, "viewport input bounds did not exclude destination edge");
    }
    else
    {
        if (scenario == "viewport-unset")
        {
            f.send(Wire(81, 1).word(-256).word(-256).word(-256).word(-256));
            f.send(Wire(81, 2).word(-1).word(-1));
        }
        else
            f.send(Wire(81, 0));
        check(f.width == 8 && f.height == 2, "viewport removal was not double buffered");
        f.commit(10);
        check(f.width == 4 && f.height == 4 && f.pixels[15] == 0xff102030,
              "viewport removal lost original buffer or reread released SHM");
        f.send(Wire(71, 0)); // Manager lifetime is independent of viewport state.
    }
}

static void run(const std::string &scenario)
{
    Fixture f;
    if (scenario.rfind("viewport-", 0) == 0 || scenario == "single-lifetime" || scenario == "single-alpha")
    {
        viewport_case(f, scenario);
        return;
    }
    if (scenario == "single-pixel")
    {
        f.subcompositor();
        f.root();
        f.sub();
        f.bind(12, "wp_single_pixel_buffer_manager_v1", 1, 70);
        f.bind(13, "wp_viewporter", 1, 71);
        f.send(Wire(70, 1).word(80).word(0xffffffff).word(0x80808080).word(0).word(0xffffffff));
        f.send(Wire(71, 1).word(81).word(20));
        f.send(Wire(81, 2).word(4).word(4));
        f.send(Wire(20, 1).word(80).word(0).word(0));
        f.commit(20);
        f.commit(10);
        check(f.width == 4 && f.height == 4 && f.pixels.size() == 16, "viewport destination size was not applied");
        for (uint32_t pixel : f.pixels)
            check(pixel == 0xffff8000, "single-pixel RGBA was not premultiplied and scaled");
        f.send(Wire(70, 0));
        f.send(Wire(71, 0));
        return;
    }
    if (scenario == "positioner" || scenario == "popup" || scenario == "popup-grab" || scenario == "popup-invalid" ||
        scenario == "popup-placement")
    {
        f.root();
        f.send(Wire(5, 1).word(30));
        if (scenario == "positioner")
        {
            f.send(Wire(30, 1).word(0).word(2), false);
            check(f.count(1, 0) == 1, "invalid positioner dimensions need protocol error");
            return;
        }
        f.send(Wire(30, 1).word(2).word(2));
        f.send(Wire(30, 2).word(1).word(1).word(1).word(1));
        if (scenario == "popup-placement")
        {
            f.send(Wire(30, 3).word(8)); // bottom-right anchor
            f.send(Wire(30, 4).word(8)); // extend down/right
            f.send(Wire(30, 6).word(1).word(1));
            f.send(Wire(30, 5).word(3)); // slide back inside the embedding window
        }
        f.surface(20);
        f.send(Wire(5, 2).word(22).word(20));
        f.send(Wire(22, 2).word(23).word(11).word(30));
        f.send(Wire(30, 0)); // Positioner is copied by get_popup.
        if (scenario == "popup-grab")
        {
            f.bind(5, "wl_seat", 5, 50);
            f.send(Wire(50, 0).word(51));
            f.send(Wire(50, 1).word(52));
            check(xjwayland::keyboard_focus(f.session, 10), "root keyboard focus");
            check(xjwayland::pointer_motion(f.session, 10, 256, 256, 1), "root motion");
            check(xjwayland::pointer_button(f.session, 10, 0x110, true, 2), "root press");
            uint32_t serial = 0;
            for (const auto &event : f.events)
                if (event.words[0] == 51 && (event.words[1] & 0xffff) == 3) serial = event.words[2];
            f.send(Wire(23, 1).word(50).word(serial));
        }
        f.commit(20);
        check(f.count(23, 0) == 1 && f.count(22, 0) == 1, "popup configure before xdg configure");
        if (scenario == "popup-placement")
            for (const auto &event : f.events)
                if (event.words[0] == 23 && (event.words[1] & 0xffff) == 0)
                    check(event.words[2] == 2 && event.words[3] == 2 && event.words[4] == 2 && event.words[5] == 2,
                          "positioner anchor/gravity/offset/slide incorrect");
        f.send(Wire(22, 4).word(f.serial(22)));
        f.attach(20, 0xffabcdef);
        if (scenario == "popup-invalid")
        {
            f.bind(5, "wl_seat", 5, 50);
            f.commit(20);
            f.send(Wire(23, 1).word(50).word(1), false);
            return;
        }
        f.commit(20);
        check(std::find(f.pixels.begin(), f.pixels.end(), 0xffabcdef) != f.pixels.end(), "popup pixels missing");
        if (scenario == "popup-grab")
        {
            bool entered = false;
            for (const auto &event : f.events)
                if (event.words[0] == 52 && (event.words[1] & 0xffff) == 1) entered = event.words[3] == 20;
            check(entered, "grabbing popup did not get keyboard focus");
            check(xjwayland::keyboard_key(f.session, 10, 30, true, 3), "root keyboard adapter lost popup key");
            check(xjwayland::pointer_motion(f.session, 10, 3 * 256, 3 * 256, 4), "outside motion");
            check(xjwayland::pointer_button(f.session, 10, 0x110, false, 5), "release outside popup");
            check(xjwayland::pointer_button(f.session, 10, 0x110, true, 6), "outside press");
            check(f.count(23, 1) == 1, "outside press did not dismiss grab");
        }
        f.send(Wire(23, 0));
        check(std::find(f.pixels.begin(), f.pixels.end(), 0xffabcdef) == f.pixels.end(), "destroy leaves stale popup");
        return;
    }
    f.subcompositor();
    f.root();
    f.sub();
    if (scenario == "invalid")
    {
        f.send(Wire(7, 1).word(31).word(10).word(20), false);
        check(f.count(1, 0) == 1, "role/cycle must fail");
        return;
    }
    if (scenario == "bounds")
    {
        f.send(Wire(21, 1).word(0x7fffffff).word(0));
        f.attach(20, 0xffabcdef);
        f.commit(20);
        f.send(Wire(10, 6), false);
        return;
    }
    f.attach(20, 0xffabcdef);
    f.send(Wire(20, 3).word(90));
    uint32_t baseline = f.presents;
    f.commit(20);
    check(f.presents == baseline && !f.count(90, 0), "synchronized child escaped parent commit");
    f.commit(10);
    check(f.pixels[0] == 0xffabcdef && f.count(90, 0) == 1, "parent failed to apply cached child");
    if (scenario == "sync")
    {
        std::fill(f.memory.begin(), f.memory.end(), 0xffffffff);
        f.commit(10);
        check(f.pixels[0] == 0xffabcdef, "released SHM was reread");
        f.send(Wire(20, 1).word(0).word(0).word(0));
        f.commit(20);
        check(f.pixels[0] == 0xffabcdef, "null attach applied before parent");
        f.commit(10);
        check(f.pixels[0] == 0xff102030, "null attach failed to unmap child");
    }
    else if (scenario == "desync")
    {
        f.send(Wire(21, 5));
        f.attach(20, 0xff112233);
        f.commit(20);
        check(f.pixels[0] == 0xff112233, "desynchronized child did not present");
        f.sub(40, 41, 20);
        f.send(Wire(41, 5));
        f.send(Wire(21, 4));
        baseline = f.presents;
        f.attach(40, 0xff556677);
        f.commit(40);
        f.commit(20);
        check(f.presents == baseline, "inherited synchronization ignored");
        f.commit(10);
        check(f.pixels[0] == 0xff556677, "nested cache not applied");
    }
    else if (scenario == "stack")
    {
        f.send(Wire(21, 3).word(10));
        check(f.pixels[0] == 0xffabcdef, "restack applied without parent commit");
        f.commit(10);
        check(f.pixels[0] == 0xff102030, "below-parent stacking incorrect");
        f.send(Wire(21, 2).word(10));
        f.send(Wire(21, 1).word(1).word(1));
        f.commit(10);
        check(f.pixels[0] == 0xff102030 && f.pixels[5] == 0xffabcdef, "position/stack not applied atomically");
    }
    else if (scenario == "lifetime")
    {
        f.send(Wire(21, 0));
        check(f.pixels[0] == 0xff102030, "destroyed child left visible pixels");
        f.send(Wire(5, 2).word(31).word(20), false);
        check(f.count(1, 0), "permanent subsurface role was lost");
    }
    else if (scenario == "input")
    {
        f.bind(5, "wl_seat", 5, 50);
        f.send(Wire(50, 0).word(51));
        f.send(Wire(21, 1).word(1).word(1));
        f.commit(10);
        check(xjwayland::pointer_motion(f.session, 10, 384, 384, 10), "root motion failed");
        bool entered = false;
        for (const auto &event : f.events)
            if (event.words[0] == 51 && (event.words[1] & 0xffff) == 0)
                entered = event.words[3] == 20 && event.words[4] == 128 && event.words[5] == 128;
        check(entered, "pointer was not hit-tested into child-local coordinates");
        check(xjwayland::pointer_button(f.session, 10, 0x110, true, 11), "child focus broke root button input");
        check(xjwayland::pointer_axis(f.session, 10, 0, 256, 12), "child focus broke root wheel input");
    }
    else if (scenario == "nested-order")
    {
        f.sub(40, 41, 20);
        f.attach(40, 0xff111111);
        f.commit(40);
        f.commit(20);
        f.attach(40, 0xff222222);
        f.commit(40);
        f.commit(10);
        check(f.pixels[0] == 0xff111111, "ancestor applied grandchild state committed after parent snapshot");
        f.commit(20);
        f.commit(10);
        check(f.pixels[0] == 0xff222222, "subsequent nested state missing");
    }
    else if (scenario == "alpha-scale")
    {
        f.send(Wire(20, 8).word(2));
        f.attach(20, 0x80800000);
        f.commit(20);
        f.commit(10);
        check(f.pixels[0] == 0xff881018 && f.pixels[1] == 0xff102030, "premultiplied alpha or logical scale incorrect");
    }
    else if (scenario == "negative")
    {
        f.send(Wire(21, 1).word(uint32_t(-1)).word(uint32_t(-1)));
        f.commit(10);
        check(f.origin_x == -1 && f.origin_y == -1 && f.width == 5 && f.height == 5,
              "negative child extents clipped or origin incorrect");
        check(f.pixels[0] == 0xffabcdef, "negative pixels missing");
    }
    else if (scenario == "orphan")
    {
        f.send(Wire(12, 0));
        f.send(Wire(11, 0));
        f.send(Wire(10, 0));
        f.surface(10); // No stale parent relationship may survive ID reuse.
        f.send(Wire(21, 5));
        f.attach(20, 0xff998877);
        f.commit(20);
        f.send(Wire(21, 0));
        f.send(Wire(20, 0));
    }
    else if (scenario == "pending")
    {
        f.send(Wire(21, 4));
        f.attach(20, 0xff223344);
        f.commit(20);
        f.attach(20, 0xff556677); // Uncommitted attachment must remain pending.
        f.commit(10);
        check(f.pixels[0] == 0xff223344, "parent consumed uncommitted buffer");
        f.commit(20);
        f.commit(10);
        check(f.pixels[0] == 0xff556677, "pending buffer lost");
    }
    else if (scenario == "callbacks")
    {
        f.send(Wire(20, 3).word(91));
        f.commit(20);
        f.send(Wire(20, 3).word(92));
        f.commit(20);
        check(!f.count(91, 0) && !f.count(92, 0), "cached callbacks completed early");
        f.commit(10);
        check(f.count(91, 0) == 1 && f.count(92, 0) == 1, "merged cached callbacks lost");
    }
    else if (scenario == "buffer-destroy")
    {
        f.attach(20, 0xff314159);
        f.commit(20);
        f.send(Wire(f.next - 1, 0));
        f.commit(10);
        check(f.pixels[0] == 0xff314159, "destroyed buffer invalidated retained child pixels");
    }
    else if (scenario == "region")
    {
        f.bind(5, "wl_seat", 5, 50);
        f.send(Wire(50, 0).word(51));
        f.send(Wire(3, 1).word(60));
        f.send(Wire(20, 5).word(60));
        f.send(Wire(60, 0));
        f.commit(20);
        f.commit(10);
        check(xjwayland::pointer_motion(f.session, 10, 128, 128, 1), "empty region motion");
        bool entered_root = false;
        for (const auto &event : f.events)
            if (event.words[0] == 51 && (event.words[1] & 0xffff) == 0) entered_root = event.words[3] == 10;
        check(entered_root, "empty child input region swallowed root input");
    }
    else if (scenario == "snapshot-destroy")
    {
        f.sub(40, 41, 20);
        f.attach(40, 0xff777777);
        f.send(Wire(40, 3).word(91));
        f.commit(40);
        f.commit(20);
        f.send(Wire(41, 0));
        f.send(Wire(40, 0));
        f.surface(40); // An old dependency must not apply to a recycled ID.
        f.commit(10);
        check(f.pixels[0] == 0xffabcdef && f.count(91, 0) == 0 && f.count(1, 1) > 0,
              "destroyed dependency survived or callback applied");
    }
    else if (scenario == "desync-release")
    {
        f.sub(40, 41, 20);
        f.send(Wire(41, 5));
        f.attach(40, 0xff123456);
        f.commit(40);
        f.commit(20);
        f.send(Wire(21, 5));
        check(f.pixels[0] == 0xff123456, "set_desync failed to release inherited cached state");
    }
    else if (scenario == "restack-invalid") { f.send(Wire(21, 2).word(20), false); }
    else if (scenario == "implicit-grab")
    {
        f.bind(5, "wl_seat", 5, 50);
        f.send(Wire(50, 0).word(51));
        check(xjwayland::pointer_motion(f.session, 10, 128, 128, 1), "enter child");
        check(xjwayland::pointer_button(f.session, 10, 0x110, true, 2), "grab child");
        check(xjwayland::pointer_motion(f.session, 10, 3 * 256, 3 * 256, 3), "drag out of child");
        check(f.count(51, 1) == 0, "implicit grab changed pointer focus while pressed");
        check(xjwayland::pointer_button(f.session, 10, 0x110, false, 4), "release child");
        check(xjwayland::pointer_motion(f.session, 10, 3 * 256, 3 * 256, 5), "move after release");
        check(f.count(51, 1) == 1, "implicit grab did not end at release");
    }
    else if (scenario == "gpu-capture")
    {
        f.bind(7, "zwp_linux_dmabuf_v1", 3, 60);
        f.send(Wire(60, 1).word(61));
        f.send(Wire(61, 1).word(0).word(0).word(8).word(0x00ffffff).word(0xffffffff), true, 9);
        f.memory[0] = 0x00112233;
        f.send(Wire(61, 3).word(62).word(2).word(2).word(0x34325258).word(0));
        f.send(Wire(20, 1).word(62).word(0).word(0));
        f.commit(20);
        check(f.captures == 1 && f.count(62, 0) == 1 && !f.capture_reads,
              "GPU release did not follow immutable capture");
        f.memory[0] = 0xffffffff;
        f.send(Wire(62, 0));
        f.commit(10);
        check(f.capture_reads == 1 && f.pixels[0] == 0xff112233, "composition reread producer or ignored XRGB opacity");
        f.commit(10);
        check(f.capture_reads == 1, "state-only repaint discarded retained GPU copy");
    }
}

int main(int argc, char **argv)
{
    try
    {
        check(argc == 2, "expected scenario");
        run(argv[1]);
        return 0;
    } catch (const std::exception &error)
    {
        fprintf(stderr, "%s\n", error.what());
        return 1;
    }
}
