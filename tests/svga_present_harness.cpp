#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#define private public
#include "vmware_backend.h"
#undef private

namespace {
using gpu::SvgaGuestSurface;
std::vector<SvgaGuestSurface *> objects;
std::vector<uint32_t> visible;
uint32_t target, source, constants, left, top, right, bottom;
unsigned protocol_calls, constant_uploads, draws, fail_call;
G2DRect last_damage;

SvgaGuestSurface *object(uint32_t id)
{
    for (auto *entry : objects)
        if (entry->id == id) return entry;
    assert(false);
    return nullptr;
}

uint32_t *pixels(SvgaGuestSurface *surface)
{
    return static_cast<uint32_t *>(surface->mob->memory.data.data);
}

G2DStatus next_call()
{
    ++protocol_calls;
    return fail_call == protocol_calls ? G2D_NO_MEMORY : G2D_OK;
}
} // namespace

namespace gpu {
// Device and allocation adapters only: the backend's present_damage and the
// constants/draw/unbind encoders below are compiled from production sources.
G2DStatus SvgaGuest::create(const G2DSurfaceDesc &desc, SvgaGuestSurface **result, bool)
{
    auto *entry = new SvgaGuestSurface{};
    entry->desc = desc;
    entry->id = entry->view = uint32_t(objects.size()) + 1;
    entry->mob = new SvgaMob{};
    entry->mob->memory.data.data = std::calloc(desc.height, desc.stride_bytes);
    assert(entry->mob->memory.data.data);
    objects.push_back(entry);
    *result = entry;
    return G2D_OK;
}

G2DStatus SvgaGuest::execute(const uint32_t *words, uint32_t count, bool context)
{
    return device_->execute_context(words, count, context ? 1 : uint32_t(-1));
}

G2DStatus VmwareSvga::execute_context(const uint32_t *words, uint32_t count, uint32_t context)
{
    const auto status = next_call();
    if (status != G2D_OK) return status;
    for (uint32_t i = 0; i < count;)
    {
        assert(i + 2 <= count && words[i + 1] % 4 == 0);
        const uint32_t length = 2 + words[i + 1] / 4;
        assert(i + length <= count);
        const auto *packet = words + i;
        switch (packet[0])
        {
        case 1102:
            assert(context == uint32_t(-1));
            ++constant_uploads;
            break;
        case 1161:
            target = packet[3];
            break;
        case 1149:
            source = packet[4];
            break;
        case 1148:
            constants = packet[4];
            break;
        case 1174:
            break;
        case 1175:
            left = packet[3];
            top = packet[4];
            right = packet[5];
            bottom = packet[6];
            break;
        case 1152:
        {
            assert(context == 1);
            auto *dst = object(target), *src = object(source);
            const auto *values = pixels(object(constants));
            assert(values[8] == G2D_OP_BLIT && values[9] == G2D_COPY_RGBA && values[11] == 1);
            assert(right <= dst->desc.width && bottom <= dst->desc.height);
            for (uint32_t y = top; y < bottom; ++y)
                for (uint32_t x = left; x < right; ++x)
                    pixels(dst)[y * dst->desc.width + x] = pixels(src)[y * src->desc.width + x] | 0xff000000U;
            ++draws;
            break;
        }
        default:
            assert(false);
        }
        i += length;
    }
    return G2D_OK;
}

G2DStatus SvgaGuest::present(SvgaGuestSurface &surface, const G2DRect *damage)
{
    assert(target == uint32_t(-1) && source == uint32_t(-1) && constants == uint32_t(-1));
    const auto status = next_call();
    if (status != G2D_OK) return status;
    assert(damage);
    last_damage = *damage;
    visible.assign(pixels(&surface), pixels(&surface) + surface.desc.width * surface.desc.height);
    return G2D_OK;
}
} // namespace gpu

int main()
{
    gpu::VmwareBackend backend;
    backend.transport_.healthy_ = true;
    backend.transport_.width_ = 24;
    backend.transport_.height_ = 18;
    backend.guest_.device_ = &backend.transport_;
    backend.guest_.ready_ = true;
    backend.pixels_.guest_ = &backend.guest_;
    backend.pixels_.ready_ = true;
    const G2DSurfaceDesc desc{24, 18, 24 * 4, G2D_RGBA8888, G2D_ALPHA_STRAIGHT};
    const G2DSurfaceDesc constant_desc{64, 1, 256, G2D_RGBA8888, G2D_ALPHA_STRAIGHT};
    assert(backend.guest_.create(constant_desc, &backend.pixels_.constants_) == G2D_OK);
    SvgaGuestSurface *input = nullptr;
    assert(backend.guest_.create(desc, &input) == G2D_OK);
    std::vector<uint32_t> expected(desc.width * desc.height, 0xff182838);
    std::copy(expected.begin(), expected.end(), pixels(input));
    auto check = [&]() {
        assert(visible == expected);
        for (auto *scanout : backend.scanout_)
            assert(std::equal(expected.begin(), expected.end(), pixels(scanout)));
    };
    const G2DRect first{2, 3, 4, 5};
    assert(backend.present_damage(&backend, input, &desc, &first) == G2D_OK);
    assert(last_damage.width == desc.width && last_damage.height == desc.height);
    assert(protocol_calls == 3 && constant_uploads == 1 && draws == 2);
    check();
    for (unsigned frame = 0; frame < 6; ++frame)
    {
        const G2DRect damage{int32_t(2 + frame * 3), int32_t(3 + frame), 2, 2};
        for (uint32_t y = damage.y; y < uint32_t(damage.y) + damage.height; ++y)
            for (uint32_t x = damage.x; x < uint32_t(damage.x) + damage.width; ++x)
                expected[y * desc.width + x] = pixels(input)[y * desc.width + x] = 0xff010203U + frame;
        const auto before = protocol_calls;
        assert(backend.present_damage(&backend, input, &desc, &damage) == G2D_OK);
        assert(protocol_calls - before == 3 && last_damage.x == damage.x && last_damage.y == damage.y &&
               last_damage.width == damage.width && last_damage.height == damage.height);
        check();
    }
    for (unsigned failing_stage : {1U, 2U, 3U})
    {
        fail_call = protocol_calls + failing_stage;
        const auto slot = backend.scanout_slot_;
        assert(backend.present_damage(&backend, input, &desc, &first) == G2D_NO_MEMORY);
        assert(!backend.scanout_valid_[0] && !backend.scanout_valid_[1] && backend.scanout_slot_ == slot);
        fail_call = 0;
        // The caller has consumed damage before an admission failure. A later
        // retry must include this unrelated changed pixel through full refresh.
        expected.back() = pixels(input)[expected.size() - 1] = 0xffabcdef;
        assert(backend.present_damage(&backend, input, &desc, &first) == G2D_OK);
        assert(last_damage.width == desc.width && last_damage.height == desc.height);
        check();
    }
    for (auto *entry : objects)
    {
        std::free(entry->mob->memory.data.data);
        delete entry->mob;
        delete entry;
    }
    std::puts("SVGA presentation: disjoint alternating damage, three round trips, unbound sources and retry PASS");
}
