#include <assert.h>
#include <drm/kms_abi.h>
#include <drm/xj380_drm.h>
#include <errno.h>
#include <stdint.h>
#include <string.h>

using namespace xj380_drm;
using namespace xj380_drm::abi;

static_assert(prime_handle_to_fd == 0xc00c642d && prime_fd_to_handle == 0xc00c642e, "Linux DRM PRIME ioctl numbers");
static_assert(dma_buf_sync == 0x40086200, "Linux dma-buf sync ioctl number");
static_assert(cap_prime == 5 && prime_import == 1 && prime_export == 2, "Linux DRM PRIME capability ABI");

struct Output
{
    unsigned acquires = 0, releases = 0, presents = 0;
    int      acquire_error = 0, present_error = 0;
    bool     owned = false;

    static int acquire(void *opaque)
    {
        auto &output = *static_cast<Output *>(opaque);
        assert(!output.owned);
        if (output.acquire_error) return output.acquire_error;
        output.owned = true;
        ++output.acquires;
        return 0;
    }

    static void release(void *opaque)
    {
        auto &output = *static_cast<Output *>(opaque);
        assert(output.owned);
        output.owned = false;
        ++output.releases;
    }

    static int present(void *opaque, const Framebuffer &, uint64_t &ns)
    {
        auto &output = *static_cast<Output *>(opaque);
        assert(output.owned);
        if (output.present_error) return output.present_error;
        ns = 1234567890;
        ++output.presents;
        return 0;
    }
};

static void check_layout_and_scanout()
{
    Mode mode = {};
    assert(fixed_mode(1024, 768, mode));
    assert(mode.clock == 65000 && mode.htotal == 1344 && mode.vtotal == 806);
    assert(!strcmp(mode.name, "1024x768"));
    assert(!fixed_mode(0, 768, mode));
    assert(!fixed_mode(8193, 768, mode));
    Layout   layout = {};
    uint64_t bytes  = 0;
    assert(dumb_layout(65, 4, 32, layout, bytes));
    assert(layout.pitch == 320 && bytes == 1280);
    assert(!dumb_layout(8192, 8192, 32, layout, bytes));
    assert(!dumb_layout(65, 4, 24, layout, bytes));

    const uint8_t pixels[]   = {9, 9, 9, 9, 1, 2, 3, 255, 4, 5, 6, 255, 77, 77, 77, 77, 7, 8, 9, 255, 10, 11, 12, 255};
    uint8_t       screen[24] = {};
    FrameBufferConfig gop{screen, 3, 2, 2, kBGRR};
    Framebuffer       image{
        pixels, sizeof(pixels), {2, 2, 12, 4, xrgb8888}
    };
    const uint8_t expected[] = {1, 2, 3, 255, 4, 5, 6, 255, 0, 0, 0, 0, 7, 8, 9, 255, 10, 11, 12, 255, 0, 0, 0, 0};
    assert(present_gop(gop, sizeof(screen), image) == 0);
    assert(!memcmp(screen, expected, sizeof(screen)));
    gop.pixel_format          = kRGBR;
    const uint8_t converted[] = {3, 2, 1, 255, 6, 5, 4, 255, 0, 0, 0, 0, 9, 8, 7, 255, 12, 11, 10, 255, 0, 0, 0, 0};
    assert(present_gop(gop, sizeof(screen), image) == 0);
    assert(!memcmp(screen, converted, sizeof(screen)));
    assert(present_gop(gop, 19, image) == -EINVAL);
    image.bytes = sizeof(pixels) - 1;
    assert(present_gop(gop, sizeof(screen), image) == -EINVAL);
    image.bytes        = sizeof(pixels);
    image.layout.pitch = 4;
    assert(present_gop(gop, sizeof(screen), image) == -EINVAL);
    image.layout.pitch  = 12;
    image.layout.offset = UINT32_MAX - 3;
    assert(present_gop(gop, sizeof(screen), image) == -EINVAL);
    assert(!memcmp(screen, converted, sizeof(screen)));
}

static void check_master_and_flips()
{
    Output      output;
    Card        card;
    OpenFile    first, second;
    uint8_t     pixel[4] = {};
    Framebuffer frame{
        pixel, sizeof(pixel), {1, 1, 4, 0, xrgb8888}
    };
    assert(card.set_master(first) == -ENODEV);
    assert(card.initialize(1, 1, {&output, Output::acquire, Output::release, Output::present}));
    assert(!card.initialize(2, 2, {&output, Output::acquire, Output::release, Output::present}));
    output.acquire_error = -EIO;
    assert(card.set_master(first) == -EIO);
    assert(card.present(first, 12, frame, true, 77) == -EACCES);
    output.acquire_error = 0;
    assert(card.set_master(first) == 0 && card.set_master(first) == 0);
    assert(output.acquires == 1);
    assert(card.set_master(second) == -EBUSY && card.drop_master(second) == -EACCES);
    assert(card.present(second, 12, frame, true, 77) == -EACCES);
    assert(card.present(first, 0, frame, false, 0) == -EINVAL);
    output.present_error = -EIO;
    assert(card.present(first, 12, frame, true, 77) == -EIO);
    assert(!first.readable() && !card.current_framebuffer());
    output.present_error = 0;
    for (uint32_t i = 0; i < OpenFile::capacity; ++i)
        assert(card.present(first, 12, frame, true, 77 + i) == 0);
    assert(card.current_framebuffer() == 12 && !second.readable() && first.readable());
    assert(card.present(first, 13, frame, true, 100) == -EBUSY);
    assert(output.presents == OpenFile::capacity && card.current_framebuffer() == 12);
    FlipEvent events[OpenFile::capacity];
    assert(first.drain(events, 1) == 1);
    assert(events[0].type == 2 && events[0].length == 32 && events[0].user_data == 77 && events[0].seconds == 1 &&
           events[0].microseconds == 234567 && events[0].sequence == 1 && events[0].crtc == crtc_id);
    assert(card.present(first, 13, frame, true, 100) == 0);
    assert(first.drain(events, OpenFile::capacity) == OpenFile::capacity);
    assert(events[0].user_data == 78 && events[OpenFile::capacity - 1].user_data == 100);
    assert(card.present(first, 13, frame, true, 101) == 0);
    card.close(first);
    assert(!first.readable() && !card.current_framebuffer() && output.releases == 1);
    assert(card.set_master(second) == 0);
    assert(card.drop_master(second) == 0 && output.releases == 2);
    card.close(second);
    assert(output.releases == 2);
}

static void check_scattered_scanout()
{
    constexpr unsigned page = 4096, width = 1025, height = 2, pitch = 4160, offset = 4088;
    uint8_t            frames[4][page]{};
    uint8_t           *pages[] = {frames[2], frames[0], frames[3], frames[1]};
    for (unsigned y = 0; y < height; ++y)
        for (unsigned x = 0; x < width; ++x)
        {
            const unsigned address = offset + y * pitch + x * 4;
            auto          *pixel   = pages[address / page] + address % page;
            pixel[0]               = uint8_t(x);
            pixel[1]               = uint8_t(y);
            pixel[2]               = uint8_t(x / 256);
            pixel[3]               = 0xff;
        }
    Framebuffer frame{
        pages,
        sizeof(frames),
        {width, height, pitch, offset, xrgb8888},
        [](const void *storage, uint64_t address, uint64_t &span) {
            const auto *parts = static_cast<uint8_t *const *>(storage);
            span              = page - address % page;
            return static_cast<const uint8_t *>(parts[address / page] + address % page);
                  }
    };
    constexpr unsigned stride = width + 5;
    uint8_t            pixels[stride * height * 4];
    memset(pixels, 0x70, sizeof(pixels));
    FrameBufferConfig gop{pixels, stride, width, height, kRGBR};
    assert(present_gop(gop, sizeof(pixels), frame) == 0);
    for (unsigned y = 0; y < height; ++y)
    {
        for (unsigned x = 0; x < width; ++x)
        {
            const auto *pixel = pixels + (y * stride + x) * 4;
            assert(pixel[0] == uint8_t(x / 256) && pixel[1] == y && pixel[2] == uint8_t(x) && pixel[3] == 0xff);
        }
        for (unsigned byte = width * 4; byte < stride * 4; ++byte)
            assert(pixels[y * stride * 4 + byte] == 0x70);
    }
}

static void check_primary_open_defers_scanout()
{
    Output      output;
    Card        card;
    OpenFile    first, second;
    uint8_t     pixel[4]{};
    Framebuffer frame{
        pixel, sizeof(pixel), {1, 1, 4, 0, xrgb8888}
    };
    assert(!card.claim_primary(first));
    assert(card.initialize(1, 1, {&output, Output::acquire, Output::release, Output::present}));
    assert(card.claim_primary(first) && card.is_master(first) && !output.owned);
    assert(!card.claim_primary(second) && card.set_master(second) == -EBUSY);
    card.close(first);
    assert(!output.acquires && !output.releases);
    assert(card.claim_primary(second));
    assert(card.present(second, 0, frame, false, 0) == -EINVAL && !output.owned);
    output.acquire_error = -EBUSY;
    assert(card.present(second, 1, frame, true, 5) == -EBUSY && !output.owned && !second.readable());
    output.acquire_error = 0;
    output.present_error = -EIO;
    assert(card.present(second, 1, frame, true, 5) == -EIO && !output.owned && !second.readable());
    assert(card.is_master(second) && !card.current_framebuffer() && output.releases == 1);
    output.present_error = 0;
    assert(card.present(second, 1, frame, true, 5) == 0 && output.owned && second.readable());
    card.close(second);
    assert(!output.owned && output.releases == 2 && card.claim_primary(first));
}

int main()
{
    check_layout_and_scanout();
    check_scattered_scanout();
    check_master_and_flips();
    check_primary_open_defers_scanout();
}
