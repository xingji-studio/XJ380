#pragma once

#include <efi/fbc.h>
#include <stdint.h>

// Product-side fixed-mode KMS core ported from code-cube. The VFS adapter
// must serialize calls (including backend calls) with a sleepable lock, and
// retain open files and framebuffer storage for the duration of a call.
namespace xj380_drm
{
constexpr uint32_t crtc_id = 1, connector_id = 2, encoder_id = 3;
constexpr uint32_t max_dimension = 8192;

constexpr uint32_t fourcc(char a, char b, char c, char d)
{
    return uint32_t(a) | (uint32_t(b) << 8) | (uint32_t(c) << 16) | (uint32_t(d) << 24);
}
constexpr uint32_t xrgb8888 = fourcc('X', 'R', '2', '4'), xbgr8888 = fourcc('X', 'B', '2', '4');
constexpr uint32_t argb8888 = fourcc('A', 'R', '2', '4'), abgr8888 = fourcc('A', 'B', '2', '4');

struct Mode
{
    uint32_t clock;
    uint16_t hdisplay, hsync_start, hsync_end, htotal, hskew;
    uint16_t vdisplay, vsync_start, vsync_end, vtotal, vscan;
    uint32_t vrefresh, flags, type;
    char name[32];
};
static_assert(sizeof(Mode) == 68, "Linux DRM mode ABI");
bool fixed_mode(uint32_t width, uint32_t height, Mode &mode);

struct Layout
{
    uint32_t width, height, pitch, offset, format;
};
bool dumb_layout(uint32_t width, uint32_t height, uint32_t bpp, Layout &layout, uint64_t &bytes);
bool valid_layout(const Layout &layout, uint64_t bytes);

struct Framebuffer
{
    // A backend may interpret storage as a pinned CPU mapping or a retained
    // device buffer. The GOP backend takes a pointer to linear pixel data.
    const void *storage;
    uint64_t bytes;
    Layout layout;
    // Optional linear CPU view backed by noncontiguous pages. Return the
    // contiguous span starting at offset; spans must be pixel-aligned.
    const uint8_t *(*resolve)(const void *storage, uint64_t offset, uint64_t &span) = nullptr;
};
int present_gop(const FrameBufferConfig &target, uint64_t target_bytes, const Framebuffer &source);

struct FlipEvent
{
    uint32_t type, length;
    uint64_t user_data;
    uint32_t seconds, microseconds, sequence, crtc;
};
static_assert(sizeof(FlipEvent) == 32, "Linux DRM page flip event ABI");

struct OpenFile
{
    static constexpr uint32_t capacity = 16;

    OpenFile() = default;
    OpenFile(const OpenFile &) = delete;
    OpenFile &operator=(const OpenFile &) = delete;

    bool readable() const { return count != 0; }
    uint32_t drain(FlipEvent *out, uint32_t slots);

private:
    friend class Card;
    // An open file description, not a PID or an fd number. Dup/fork share
    // this identity; only final close drops master and its event queue.
    FlipEvent events[capacity]{};
    uint32_t head = 0, count = 0;
};

struct Backend
{
    void *context;
    // Take or release physical display ownership, including quiescing or
    // resuming the native presenter. A failed acquire must keep it untouched.
    int (*acquire)(void *);
    void (*release)(void *);
    // Return only after scanout publication completes. The timestamp is in
    // monotonic nanoseconds; a GOP copy has no real hardware vblank signal.
    int (*present)(void *, const Framebuffer &, uint64_t &completed_ns);
};

enum class Dpms : uint32_t { On, Standby, Suspend, Off };

class Card
{
    Backend backend_{};
    Mode mode_{};
    OpenFile *master_ = nullptr;
    bool output_owned_ = false;
    Dpms dpms_ = Dpms::On;
    uint32_t current_ = 0, sequence_ = 0;

public:
    Card() = default;
    Card(const Card &) = delete;
    Card &operator=(const Card &) = delete;

    bool initialize(uint32_t width, uint32_t height, const Backend &backend);
    const Mode &mode() const { return mode_; }
    uint32_t current_framebuffer() const { return current_; }
    Dpms dpms() const { return dpms_; }
    bool is_master(const OpenFile &file) const { return master_ == &file; }
    // A primary-node opener may become DRM master without changing the screen.
    // Defer physical ownership until it has a valid frame to present.
    bool claim_primary(OpenFile &file);
    // Caller must separately authorize access to the active display session.
    int set_master(OpenFile &file);
    int drop_master(OpenFile &file);
    int clear_framebuffer(OpenFile &file);
    // Supply the current framebuffer when waking a previously active output.
    int set_dpms(OpenFile &file, Dpms state, const Framebuffer *frame = nullptr);
    void close(OpenFile &file);
    // The caller has already resolved and pinned the framebuffer in this
    // open file's namespace. No publication or event if the backend fails.
    int present(OpenFile &file, uint32_t fb_id, const Framebuffer &frame, bool event, uint64_t user_data);
};
} // namespace xj380_drm
