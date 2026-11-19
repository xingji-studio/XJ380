// Independent register/physical-memory consumer for the production Haswell
// owner. These are protocol and lifetime tests, not physical Intel acceptance.
#include "../kmod/graphics/gpu/intel_backend.h"
#include <array>
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <graphics/managed_compositor.h>
#include <map>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

namespace {
constexpr uint32_t kTail = 0x22030, kHead = 0x22034, kStart = 0x22038, kControl = 0x2203c, kMode = 0x2209c;
constexpr uint32_t kPower = 0xa188, kAck = 0x130044, kFlush = 0x101008;
constexpr uint32_t kFirst = 128U * 1024 * 1024 / 4096, kPages = 256U * 1024 * 1024 / 4096;

struct Device;
Device       *active;
G2DDriverOps3 registered_ops{};
void         *registered_context{};
bool          locked{};

struct Device
{
    std::array<uint32_t, 64>             pci{};
    std::map<uint32_t, uint32_t>         registers;
    std::map<uint64_t, GpuDmaBuffer>     memory;
    std::vector<uint32_t>                table, original;
    std::vector<uint8_t>                 firmware;
    std::vector<std::array<uint32_t, 2>> writes;
    uint64_t                             clock{}, physical{0x1400000};
    uint32_t mappings{}, allocations{}, releases{}, draws{}, flushes{}, fences{}, barriers{};
    uint32_t fail_allocation{};
    bool     boot_ready{true}, wake_refused{}, sleep_refused{}, consume{true};

    explicit Device(uint32_t ggms = 1) : table(ggms * 1024 * 1024 / 4)
    {
        assert(!active);
        active           = this;
        pci[0]           = 0x04168086;
        pci[1]           = 0x00100002; // capabilities status bit + memory, initially no bus mastering
        pci[0x34 / 4]    = 0xd0;
        pci[0xd0 / 4]    = 1;
        pci[0x50 / 4]    = ggms << 8;
        registers[kMode] = 1U << 9;
        for (uint32_t i = 0; i < table.size(); ++i)
            table[i] = (i * 4096U) | ((i < kFirst || i >= kFirst + kPages) ? 1 : 2);
        original = table;
    }

    ~Device()
    {
        assert(memory.empty());
        active = nullptr;
    }

    GpuPciDevice descriptor()
    {
        GpuPciDevice result{};
        result.vendor     = 0x8086;
        result.device     = 0x0416;
        result.class_code = 0x030000;
        result.bars[0]    = {0xe0000000, 4 * 1024 * 1024, 1};
        result.bars[2]    = {0xd0000000, 256 * 1024 * 1024, 1};
        result.cookie     = this;
        return result;
    }

    static uint32_t read(void *context, uint32_t offset)
    {
        auto &d = *static_cast<Device *>(context);
        // PRI_SURF reads can revert a prior ring flip on real Haswell. Only
        // the read-only live surface register may establish the scanout target.
        assert(offset != 0x7019c && offset != 0x7119c && offset != 0x7219c);
        if (offset >= 0x71000 && offset < 0x73000) assert(d.registers[0x45400] & (1U << 30));
        if (offset == kFlush) return 0;
        if (offset != kPower && offset != kAck) assert(d.registers[kAck] & 1);
        return d.registers[offset];
    }

    static void write(void *context, uint32_t offset, uint32_t value)
    {
        auto &d = *static_cast<Device *>(context);
        d.writes.push_back({offset, value});
        if (offset == kPower)
        {
            assert((value >> 16) == 1 && !(value & 0xfffe));
            d.registers[kPower] = value & 1;
            if ((value & 1) ? !d.wake_refused : !d.sleep_refused) d.registers[kAck] = value & 1;
            return;
        }
        assert(d.registers[kAck] & 1);
        assert(offset < 0x40000 || offset >= 0x100000); // No display modeset/plane writes.
        if (offset == kFlush)
        {
            assert(value == 1);
            ++d.flushes;
            return;
        }
        if (offset == kMode)
        {
            assert(!(value & (1U << 25))); // Ring Idle is read-only.
            const uint32_t mask = value >> 16;
            d.registers[offset] = (d.registers[offset] & ~mask) | (value & mask);
            return;
        }
        if (offset == kStart || offset == kHead) assert(!(d.registers[kControl] & 1));
        if (offset == kControl && (value & 1))
            assert((d.registers[kMode] & (1U << 8)) && (d.pci[1] & 4) && d.memory.size() >= 2);
        d.registers[offset] = value;
        if (offset == kTail && (d.registers[kControl] & 1)) d.registers[kMode] &= ~(1U << 9);
    }

    static uint64_t now(void *context)
    {
        return static_cast<Device *>(context)->clock;
    }

    static void sleep(void *context, uint64_t ns)
    {
        auto &d  = *static_cast<Device *>(context);
        d.clock += ns;
        if (d.consume && (d.registers[kControl] & 1)) d.drain();
    }

    gpu::IntelRegisterIo io()
    {
        return {this, read, write, now, sleep};
    }

    uint64_t firmware_display(uint32_t width = 83, uint32_t height = 37, uint32_t pitch = 384,
                              uint32_t format = G2D_RGBA8888)
    {
        firmware.assign(uint64_t(pitch) * height, 0x51);
        registers[0x70180] = (1U << 31) | ((format == G2D_BGRA8888 ? 6U : 14U) << 26);
        registers[0x70188] = pitch;
        registers[0x701ac] = 8 * 1024 * 1024;
        registers[0x6001c] = (width - 1) << 16 | (height - 1);
        for (uint32_t i = 0; i < (firmware.size() + 4095) / 4096; ++i)
            table[8 * 1024 * 1024 / 4096 + i] = (0x30000000 + i * 4096) | 1;
        original = table;
        return descriptor().bars[2].address + 8 * 1024 * 1024;
    }

    uint8_t *translate(uint64_t address, uint32_t bytes)
    {
        assert(bytes <= 4096 - address % 4096);
        assert(address / 4096 < table.size());
        const uint64_t pte = table[address / 4096];
        assert((pte & 15) == 1);
        const uint64_t physical_page = (pte & 0xfffff000) | ((pte & 0x7f0) << 28);
        if (address >= 8 * 1024 * 1024 && address - 8 * 1024 * 1024 < firmware.size())
        {
            assert(physical_page == 0x30000000 + ((address - 8 * 1024 * 1024) & ~4095ULL));
            assert(bytes <= firmware.size() - (address - 8 * 1024 * 1024));
            return firmware.data() + address - 8 * 1024 * 1024;
        }
        assert(address / 4096 >= kFirst && address / 4096 < kFirst + kPages);
        for (auto &[base, allocation] : memory)
            if (physical_page >= base && physical_page - base < allocation.bytes)
                return static_cast<uint8_t *>(allocation.data) + physical_page - base + address % 4096;
        assert(false && "GGTT references retired or foreign DMA");
        return nullptr;
    }

    uint32_t get(uint64_t address)
    {
        uint32_t value;
        std::memcpy(&value, translate(address, 4), 4);
        return value;
    }

    void put(uint64_t address, uint32_t value)
    {
        std::memcpy(translate(address, 4), &value, 4);
    }

    void drain()
    {
        const uint32_t ring = registers[kStart], bytes = (registers[kControl] & 0x1ff000) + 4096;
        uint32_t       position = registers[kHead] & 0x1ffffc;
        const uint32_t tail     = registers[kTail];
        for (uint32_t budget = 0; position != tail; ++budget)
        {
            assert(budget < bytes / 4 && position < bytes);
            uint32_t packet[8]{};
            packet[0]      = get(ring + position);
            uint32_t count = 1;
            if (!packet[0]) {}
            else if ((packet[0] >> 29) == 2)
            {
                const uint32_t opcode = (packet[0] >> 22) & 127;
                count                 = (packet[0] & 255) + 2;
                assert(count == (opcode == 0x50 ? 6U : 8U) && (opcode == 0x50 || opcode == 0x53));
                assert(position + count * 4 <= bytes);
                for (uint32_t i = 1; i < count; ++i)
                    packet[i] = get(ring + position + i * 4);
                assert((packet[0] & 0x00300000) == 0x00300000 && (packet[1] >> 24) == 3);
                const uint32_t pitch = packet[1] & 65535, x = packet[2] & 65535, y = packet[2] >> 16;
                const uint32_t right = packet[3] & 65535, bottom = packet[3] >> 16;
                assert((packet[4] & 63) == 0 && right > x && bottom > y);
                assert(((packet[1] >> 16) & 255) == (opcode == 0x50 ? 0xf0 : 0xcc));
                for (uint32_t row = y; row < bottom; ++row)
                    for (uint32_t column = x; column < right; ++column)
                    {
                        const uint32_t value = opcode == 0x50
                                                   ? packet[5]
                                                   : get(packet[7] + uint64_t((packet[5] >> 16) + row - y) * packet[6] +
                                                         uint64_t((packet[5] & 65535) + column - x) * 4);
                        put(packet[4] + uint64_t(row) * pitch + uint64_t(column) * 4, value);
                    }
                ++draws;
            }
            else
            {
                assert(((packet[0] >> 23) & 0x3f) == 0x26);
                count = (packet[0] & 63) + 2;
                assert(count == 4);
                for (uint32_t i = 1; i < count; ++i)
                    packet[i] = get(ring + position + i * 4);
                if (packet[0] & (1U << 14))
                {
                    assert(packet[0] & (1U << 18));
                    assert((packet[1] & 63) == 4);
                    put(packet[1] & ~63U, packet[2]);
                    put((packet[1] & ~63U) + 4, packet[3]);
                    ++fences;
                }
                else
                {
                    assert(!(packet[0] & (1U << 18)) && !packet[1] && !packet[2] && !packet[3]);
                    ++barriers;
                }
            }
            position += count * 4;
            if (position == bytes) position = 0;
        }
        registers[kHead]  = position;
        registers[kMode] |= 1U << 9;
    }
};

void lifecycle(uint32_t ggms)
{
    Device          d(ggms);
    gpu::HaswellGpu gpu;
    auto            pci = d.descriptor();
    auto            io  = d.io();
    assert(gpu.start(pci, &io) == G2D_OK && gpu.healthy());
    assert(d.pci[1] == 0x00100006 && d.memory.size() == 2 && d.flushes == 2);
    assert(gpu.start(pci, &io) == G2D_BUSY);
    for (uint32_t format : {uint32_t(G2D_RGBA8888), uint32_t(G2D_BGRA8888)})
    {
        G2DSurfaceDesc     desc{83, 37, 83 * 4 + 28, format, G2D_ALPHA_STRAIGHT};
        gpu::IntelSurface *source{}, *target{};
        assert(gpu.create(desc, &source) == G2D_OK && gpu.create(desc, &target) == G2D_OK);
        assert(source->linear.pitch == 384 && source->linear.bytes >= 384 * 37);
        assert(!gpu.owns(nullptr) && gpu.owns(target));
        std::vector<uint8_t> input(desc.stride_bytes * desc.height, 0xa5), reference(input.size(), 0x5a);
        for (uint32_t i = 0; i < input.size(); ++i)
            input[i] = uint8_t(i * 37 + i / 41);
        G2DSurfaceView in{desc, input.data(), input.size(), G2D_ACCESS_READ_WRITE};
        G2DSurfaceView expected{desc, reference.data(), reference.size(), G2D_ACCESS_READ_WRITE};
        assert(gpu.upload(source, in) == G2D_OK && gpu.upload(target, expected) == G2D_OK);
        for (uint32_t frame = 1; frame <= 128; ++frame)
        {
            uint32_t             words[32]{};
            gpu::IntelBltEncoder encoder(gpu::IntelGeneration::Haswell, words, 32);
            G2DRect              area{int32_t(frame % 13), int32_t(frame % 7), 47, 19};
            G2DColor             color{uint8_t(frame), uint8_t(frame * 7), 27, uint8_t(frame * 11)};
            assert(encoder.fill(target->linear, area, color) == G2D_OK);
            assert(g2d_fill_rect(&expected, &area, color) == G2D_OK);
            assert(encoder.copy(target->linear, 11, 9, source->linear, area) == G2D_OK);
            assert(g2d_blit(&expected, 11, 9, &in, &area, G2D_COPY_RGBA, 0) == G2D_OK);
            assert(encoder.finish(false) == G2D_OK);
            const G2DDriverFence ticket{ggms, frame + (format - 1) * 128};
            assert(gpu.submit(words, encoder.count(), ticket) == G2D_PENDING);
            assert(gpu.submit(words, encoder.count(), {ggms, ticket.sequence + 1}) == G2D_BUSY);
            assert(gpu.poll(ticket) == G2D_PENDING && gpu.wait(ticket) == G2D_OK);
            std::vector<uint8_t> actual(reference.size(), 0x5a);
            G2DSurfaceView       out{desc, actual.data(), actual.size(), G2D_ACCESS_READ_WRITE};
            assert(gpu.download(target, {0, 0, desc.width, desc.height}, out) == G2D_OK);
            assert(actual == reference); // Every row-padding/untouched byte, not just the drawn rectangle.
        }
        gpu::IntelSurface foreign{};
        assert(gpu.release(&foreign) == G2D_INVALID);
        assert(gpu.release(source) == G2D_OK && gpu.release(target) == G2D_OK);
        assert(d.memory.size() == 2);
    }
    assert(d.draws == 512 && d.fences == 256);
    assert(gpu.stop() == G2D_OK && gpu.stop() == G2D_OK && !gpu.healthy());
    assert(d.table == d.original && d.memory.empty() && d.registers[kAck] == 0 && d.pci[1] == 0x00100002);
    assert(gpu.start(pci, &io) == G2D_OK && gpu.stop() == G2D_OK); // Clean stop permits reinitialization.
}

void admission()
{
    for (uint32_t variant = 0; variant < 12; ++variant)
    {
        Device          d;
        gpu::HaswellGpu gpu;
        auto            pci      = d.descriptor();
        auto            io       = d.io();
        G2DStatus       expected = G2D_INVALID;
        if (variant == 0)
        {
            pci.device = 0x1916;
            expected   = G2D_UNSUPPORTED;
        }
        if (variant == 1)
        {
            d.boot_ready = false;
            expected     = G2D_BUSY;
        }
        if (variant == 2) pci.bars[0].bytes = 2 * 1024 * 1024;
        if (variant == 3) d.pci[0] ^= 1;
        if (variant == 4) d.pci[0xd4 / 4] = 3;
        if (variant == 5)
        {
            d.pci[1] &= ~2U;
            expected  = G2D_UNSUPPORTED;
        }
        if (variant == 6)
        {
            d.pci[0x50 / 4] = 3 << 8;
            expected        = G2D_UNSUPPORTED;
        }
        if (variant == 7)
        {
            d.registers[kPower] = d.registers[kAck] = 1;
            expected                                = G2D_BUSY;
        }
        if (variant == 8)
        {
            d.registers[kControl] = 1;
            expected              = G2D_BUSY;
        }
        if (variant == 9)
        {
            d.table[kFirst + 16] |= 1;
            d.original            = d.table;
            expected              = G2D_BUSY;
        }
        if (variant == 10)
        {
            d.wake_refused = true;
            expected       = G2D_TIMED_OUT;
        }
        if (variant == 11) d.pci[0xd0 / 4] = 0xd000; // Capability cycle.
        assert(gpu.start(pci, &io) == expected);
        assert(d.memory.empty() && d.table == d.original && !(d.pci[1] & 4));
        assert(gpu.stop() == G2D_OK);
        if (variant <= 7 || variant == 11) assert(d.writes.empty());
    }
    for (uint32_t failure : {1U, 2U})
    {
        Device          d;
        gpu::HaswellGpu gpu;
        auto            io = d.io();
        d.fail_allocation  = failure;
        assert(gpu.start(d.descriptor(), &io) == G2D_NO_MEMORY);
        assert(gpu.stop() == G2D_OK && d.memory.empty() && d.table == d.original);
    }
}

void display_admission()
{
    // Each rejected firmware layout must leave all device bytes/registers alone.
    for (unsigned failure = 0; failure < 26; ++failure)
    {
        Device         d;
        auto           aperture = d.firmware_display();
        auto           pci      = d.descriptor();
        G2DSurfaceDesc desc{83, 37, 384, G2D_RGBA8888, G2D_ALPHA_STRAIGHT};
        switch (failure)
        {
        case 0: pci.bars[2].memory = 0; break;
        case 1: aperture = pci.bars[2].address - 4096; break;
        case 2: aperture += pci.bars[2].bytes; break;
        case 3: aperture += 64; break;
        case 4: desc.stride_bytes = 83 * 4; break;
        case 5: desc.format = G2D_BGRA8888; break;
        case 6: desc.alpha_mode = G2D_ALPHA_OPAQUE; break;
        case 7: d.registers[0x70180] &= ~(1U << 31); break;
        case 8: d.registers[0x70180] |= 1U << 10; break;
        case 9: d.registers[0x70180] |= 1U << 15; break;
        case 10: d.registers[0x70180] |= 1U << 9; break;
        case 11: d.registers[0x701a4] = 1; break;
        case 12: d.registers[0x701ac] += 4096; break;
        case 13: d.registers[0x6001c] += 1; break;
        case 14: d.registers[0x43208] = 1U << 31; break;
        case 15: d.registers[0x43408] = 1U << 31; break;
        case 16: d.registers[0x64800] = 1U << 31; break;
        case 17: d.registers[0x64840] = 2U << 29; break;
        case 18: d.registers[0x203c] = 1; break;
        case 19: d.registers[0x70080] = 7; break;
        case 20: d.registers[0x70280] = 1U << 31; break;
        case 21:
            d.registers[0x45400] = 1U << 30;
            d.registers[0x71180] = 1U << 31;
            break;
        case 22:
            d.registers[0x45400] = 1U << 30;
            d.registers[0x72080] = 7;
            break;
        case 23:
            d.registers[0x45400] = 1U << 30;
            d.registers[0x71280] = 1U << 31;
            break;
        case 24: d.table[8 * 1024 * 1024 / 4096 + 1] &= ~1U; break;
        case 25: aperture = pci.bars[2].address + kFirst * 4096; break;
        }
        d.original = d.table;
        gpu::HaswellGpu gpu;
        auto            io = d.io();
        assert(gpu.start(pci, &io) == G2D_OK);
        const auto writes = d.writes.size();
        assert(gpu.configure_display(desc, aperture) == G2D_UNSUPPORTED && d.writes.size() == writes);
        assert(gpu.stop() == G2D_OK && d.table == d.original && d.memory.empty());
    }
    for (unsigned change = 0; change < 6; ++change)
    {
        Device     d;
        const auto format   = change % 2 ? G2D_RGBA8888 : G2D_BGRA8888;
        const auto aperture = d.firmware_display(83, 37, 384, format);
        if (change & 1) d.registers[0x45400] = 1U << 30;
        gpu::HaswellGpu      gpu;
        auto                 io = d.io();
        const G2DSurfaceDesc desc{83, 37, 384, format, G2D_ALPHA_STRAIGHT};
        assert(gpu.start(d.descriptor(), &io) == G2D_OK);
        assert(gpu.configure_display(desc, aperture) == G2D_OK);
        assert(gpu.configure_display(desc, aperture) == G2D_BUSY);
        gpu::IntelSurface *source{};
        assert(gpu.create(desc, &source) == G2D_OK);
        std::vector<uint8_t> pixels(384 * 37, 0x51);
        for (uint32_t y = 0; y < 37; ++y)
            for (uint32_t x = 0; x < 83 * 4; ++x)
                pixels[y * 384 + x] = uint8_t(x + y * 37);
        G2DSurfaceView input{desc, pixels.data(), pixels.size(), G2D_ACCESS_READ};
        assert(gpu.upload(source, input) == G2D_OK && gpu.present(source) == G2D_OK && d.firmware == pixels);
        switch (change)
        {
        case 0: d.registers[0x701ac] += 4096; break;
        case 1: d.registers[0x70188] += 64; break;
        case 2: d.registers[0x64800] = 1U << 31; break;
        case 3: d.registers[0x71180] = 1U << 31; break;
        case 4:
            d.table[8 * 1024 * 1024 / 4096 + 1] += 4096;
            d.original                           = d.table;
            // stop restores only the private arena, not this foreign modification.
            for (uint32_t i = kFirst; i < kFirst + kPages; ++i)
                d.original[i] = i * 4096U | 2;
            break;
        case 5: d.registers[0x45400] = 0; break; // Must reject BEFORE touching gated B/C registers.
        }
        const auto writes = d.writes.size();
        assert(gpu.present(source) == G2D_DEVICE_LOST && d.writes.size() == writes && d.firmware == pixels);
        assert(gpu.stop() == G2D_OK && !gpu.firmware_output_preserved() && d.table == d.original && d.memory.empty());
    }
}

void managed_backend()
{
    Device              d;
    const auto          aperture = d.firmware_display();
    gpu::HaswellBackend backend;
    auto                io = d.io();
    assert(backend.initialize(d.descriptor(), &io) == G2D_OK);
    assert(d.draws == 8 && d.barriers == 8 && d.fences == 2); // Real production pixel self-test ran.
    assert(backend.install() == G2D_OK && registered_context == &backend);
    const G2DSurfaceDesc display{83, 37, 384, G2D_RGBA8888, G2D_ALPHA_STRAIGHT};
    assert(backend.configure_display(display, aperture) == G2D_OK && backend.install_display() == G2D_OK);
    assert(backend.initialize(d.descriptor(), &io) == G2D_BUSY);
    // Late rejection must not publish an earlier valid operation in the batch.
    const G2DSurfaceDesc desc{83, 37, 83 * 4 + 28, G2D_RGBA8888, G2D_ALPHA_STRAIGHT};
    std::vector<uint8_t> zero(desc.stride_bytes * desc.height, 0x51), actual(zero.size(), 0x51);
    G2DSurfaceView       host{desc, zero.data(), zero.size(), G2D_ACCESS_READ_WRITE};
    void                *native{};
    assert(registered_ops.single.create_surface(&backend, &desc, &native) == G2D_OK);
    assert(registered_ops.single.upload(&backend, native, &host) == G2D_OK);
    G2DDriverOperation rejected[2]{
        {sizeof(G2DDriverOperation), G2D_OP_FILL,      0, native, nullptr, {0, 0, 83, 37}, 0, 0, {1, 2, 3, 4}, 0},
        {sizeof(G2DDriverOperation), G2D_OP_COMPOSITE, 0, native, native,  {0, 0, 1, 1},   0, 0, {},           0}
    };
    const auto writes = d.writes.size();
    assert(registered_ops.submit_batch(&backend, rejected, 2, {7, 1}) == G2D_UNSUPPORTED);
    assert(d.writes.size() == writes);
    const G2DRect  full{0, 0, desc.width, desc.height};
    G2DSurfaceView out{desc, actual.data(), actual.size(), G2D_ACCESS_READ_WRITE};
    assert(registered_ops.single.download(&backend, native, &full, &out) == G2D_OK && actual == zero);
    registered_ops.single.release_surface(&backend, native);

    G2DSurface *src{}, *dst{}, *reference{};
    assert(g2d_surface_create(&desc, &src) == G2D_OK && g2d_surface_create(&desc, &dst) == G2D_OK &&
           g2d_surface_create(&desc, &reference) == G2D_OK);
    G2DSurfaceMap source{}, expected{}, observed{};
    assert(g2d_cpu_begin(src, G2D_ACCESS_WRITE, &source) == G2D_OK);
    for (uint32_t i = 0; i < source.view.bytes; ++i)
        static_cast<uint8_t *>(source.view.pixels)[i] = uint8_t(i * 37 + i / 41);
    assert(g2d_cpu_end(&source, nullptr) == G2D_OK);
    uint64_t upload_count{};
    for (uint32_t frame = 0; frame < 16; ++frame)
    {
        std::array<G2DCommand, G2D_MAX_COMMANDS> commands{};
        assert(g2d_cpu_begin(src, G2D_ACCESS_READ, &source) == G2D_OK);
        assert(g2d_cpu_begin(reference, G2D_ACCESS_READ_WRITE, &expected) == G2D_OK);
        for (uint32_t i = 0; i < commands.size(); ++i)
        {
            auto &op       = commands[i];
            op.struct_size = sizeof(op);
            op.type        = i % 3 ? G2D_OP_BLIT : G2D_OP_FILL;
            op.dst         = dst;
            op.src         = op.type == G2D_OP_FILL ? nullptr : i % 3 == 2 ? dst : src;
            op.rect        = {int32_t((i + frame) % 31) - 7, int32_t(i % 11) - 3, 37, 19};
            op.dst_x       = int32_t(i % 41) - 5;
            op.dst_y       = int32_t(i % 23) - 3;
            op.color       = {uint8_t(i * 7), uint8_t(frame * 13), 171, uint8_t(i * 19 + frame)};
            const G2DOperation cpu{
                op.type,  op.mode,  &expected.view,    op.src == dst ? &expected.view : &source.view, op.rect, op.dst_x,
                op.dst_y, op.color, op.alpha_threshold};
            assert(g2d_execute(&cpu) == G2D_OK);
        }
        assert(g2d_cpu_end(&source, nullptr) == G2D_OK && g2d_cpu_end(&expected, nullptr) == G2D_OK);
        G2DFence *fence{};
        assert(g2d_submit_frame(commands.data(), commands.size(), nullptr, 0, &fence) == G2D_OK);
        assert(g2d_fence_wait(fence, G2D_DEVICE_TIMEOUT_NS * 2) == G2D_OK);
        G2DFenceInfo info{};
        assert(g2d_fence_info(fence, &info) == G2D_OK && info.device_commands == commands.size() && !info.cpu_commands);
        g2d_fence_release(fence);
        assert(g2d_cpu_begin(dst, G2D_ACCESS_READ, &observed) == G2D_OK);
        assert(g2d_cpu_begin(reference, G2D_ACCESS_READ, &expected) == G2D_OK);
        assert(observed.view.bytes == expected.view.bytes &&
               !std::memcmp(observed.view.pixels, expected.view.pixels, observed.view.bytes));
        auto scanout = d.firmware;
        for (uint32_t y = 0; y < desc.height; ++y)
            std::memcpy(scanout.data() + uint64_t(y) * display.stride_bytes,
                        static_cast<const uint8_t *>(expected.view.pixels) + uint64_t(y) * desc.stride_bytes,
                        desc.width * 4);
        assert(g2d_cpu_end(&observed, nullptr) == G2D_OK && g2d_cpu_end(&expected, nullptr) == G2D_OK);
        // Presentation uses the resident object, waits for its BLT and keeps no
        // source pin. Every firmware pixel AND untouched scanout padding is checked.
        assert(g2d_submit_present(dst, nullptr, 0, &fence) == G2D_OK);
        assert(g2d_fence_wait(fence, G2D_DEVICE_TIMEOUT_NS * 2) == G2D_OK);
        assert(g2d_fence_info(fence, &info) == G2D_OK && !info.device_commands && !info.cpu_commands);
        g2d_fence_release(fence);
        assert(d.firmware == scanout);
        G2DDeviceStats stats{};
        assert(g2d_device_stats(&stats) == G2D_OK && stats.resident_surfaces == 2);
        if (!frame)
            upload_count = stats.uploads;
        else
            assert(stats.uploads == upload_count); // Unchanged inputs and GPU targets remain resident.
    }
    const auto visible = d.firmware;
    assert(g2d_trim_device_cache() == G2D_OK && d.firmware == visible);
    G2DCommand mixed[2]{};
    for (auto &op : mixed)
    {
        op.struct_size = sizeof(op);
        op.dst         = dst;
        op.rect        = {1, 2, 31, 19};
    }
    mixed[0].type  = G2D_OP_FILL;
    mixed[0].color = {247, 41, 79, 123};
    mixed[1].type  = G2D_OP_COMPOSITE;
    mixed[1].mode  = G2D_BLEND_LEGACY_SHEET;
    mixed[1].src   = src;
    mixed[1].dst_x = 5;
    mixed[1].dst_y = 3;
    assert(g2d_cpu_begin(src, G2D_ACCESS_READ, &source) == G2D_OK);
    assert(g2d_cpu_begin(reference, G2D_ACCESS_READ_WRITE, &expected) == G2D_OK);
    for (const auto &op : mixed)
    {
        G2DOperation cpu{op.type,  op.mode,  &expected.view, &source.view,      op.rect,
                         op.dst_x, op.dst_y, op.color,       op.alpha_threshold};
        assert(g2d_execute(&cpu) == G2D_OK);
    }
    assert(g2d_cpu_end(&source, nullptr) == G2D_OK && g2d_cpu_end(&expected, nullptr) == G2D_OK);
    G2DFence *fence{};
    assert(g2d_submit(mixed, 2, nullptr, 0, &fence) == G2D_OK);
    assert(g2d_fence_wait(fence, G2D_DEVICE_TIMEOUT_NS * 2) == G2D_OK);
    G2DFenceInfo info{};
    assert(g2d_fence_info(fence, &info) == G2D_OK && info.device_commands == 1 && info.cpu_commands == 1);
    g2d_fence_release(fence);
    assert(g2d_cpu_begin(dst, G2D_ACCESS_READ, &observed) == G2D_OK);
    assert(g2d_cpu_begin(reference, G2D_ACCESS_READ, &expected) == G2D_OK);
    assert(!std::memcmp(observed.view.pixels, expected.view.pixels, observed.view.bytes));
    assert(g2d_cpu_end(&observed, nullptr) == G2D_OK && g2d_cpu_end(&expected, nullptr) == G2D_OK);
    // Exercise the actual desktop producer against this partial-capability GPU:
    // fill + opaque copy, CPU alpha, then another GPU copy in the same frame.
    gpu::ManagedCompositor compositor;
    std::vector<uint8_t>   opaque(zero.size(), 0xff), alpha(zero.size(), 0x80);
    G2DSurfaceView         opaque_view{desc, opaque.data(), opaque.size(), G2D_ACCESS_READ};
    G2DSurfaceView         alpha_view{desc, alpha.data(), alpha.size(), G2D_ACCESS_READ};
    G2DSurfaceView         canvas{desc, actual.data(), actual.size(), G2D_ACCESS_READ_WRITE};
    G2DSurfaceView         cpu_canvas{desc, zero.data(), zero.size(), G2D_ACCESS_READ_WRITE};
    for (uint32_t frame = 0; frame < 64; ++frame)
    {
        std::memset(actual.data(), 0x51, actual.size());
        std::memset(zero.data(), 0x51, zero.size());
        const G2DRect  area{0, 0, 83, 37}, inset{1, 2, 57, 29}, top{0, 0, 13, 11};
        const G2DColor color{uint8_t(frame), 71, 173, 19};
        assert(compositor.begin(83, 37) == G2D_OK && compositor.fill(area, color) == G2D_OK);
        assert(compositor.composite(2, 1, opaque_view, inset, G2D_BLEND_LEGACY_SHEET) == G2D_OK);
        assert(compositor.composite(4, 3, alpha_view, inset, G2D_BLEND_LEGACY_SHEET) == G2D_OK);
        assert(compositor.composite(17, 9, opaque_view, top, G2D_BLEND_LEGACY_SHEET) == G2D_OK);
        assert(compositor.finish(canvas, area) == G2D_OK);
        assert(g2d_fill_rect(&cpu_canvas, &area, color) == G2D_OK);
        assert(g2d_composite(&cpu_canvas, 2, 1, &opaque_view, &inset, G2D_BLEND_LEGACY_SHEET) == G2D_OK);
        assert(g2d_composite(&cpu_canvas, 4, 3, &alpha_view, &inset, G2D_BLEND_LEGACY_SHEET) == G2D_OK);
        assert(g2d_composite(&cpu_canvas, 17, 9, &opaque_view, &top, G2D_BLEND_LEGACY_SHEET) == G2D_OK);
        assert(actual == zero);
    }
    const auto composition = compositor.stats();
    assert(composition.frames == 64 && composition.batches == 64 * 3 && composition.gpu_commands == 64 * 3 &&
           composition.cpu_commands == 64 && composition.unchanged_sources >= 63 * 2);
    assert(compositor.close() == G2D_OK);
    assert(g2d_unregister_driver(&backend) == G2D_OK && d.memory.empty() && d.table == d.original &&
           backend.firmware_output_preserved() && d.firmware == visible);
    g2d_surface_release(src);
    g2d_surface_release(dst);
    g2d_surface_release(reference);
}

void quarantine()
{
    // An actual boot owner intentionally retains quarantined allocations until
    // device reset/power-off. Isolate this case in a child whose _Exit is that
    // independent terminal shutdown; do not disable leak checking on healthy paths.
    const pid_t child = fork();
    assert(child >= 0);
    if (!child)
    {
        Device          d;
        gpu::HaswellGpu gpu;
        auto            io = d.io();
        assert(gpu.start(d.descriptor(), &io) == G2D_OK);
        d.consume = false;
        assert(gpu.submit(nullptr, 0, {3, 1}) == G2D_PENDING);
        const auto table  = d.table;
        d.clock          += G2D_DEVICE_TIMEOUT_NS;
        assert(gpu.poll({3, 1}) == G2D_TIMED_OUT);
        assert(gpu.stop() == G2D_DEVICE_LOST && d.memory.size() == 2 && !d.releases && d.table == table);
        assert(d.registers[kAck] == 1 && (d.pci[1] & 4));
        _Exit(0);
    }
    int status{};
    assert(waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 0);
}
} // namespace

extern "C" uint32_t gpu_pci_read32(const GpuPciDevice *pci, uint32_t offset)
{
    assert(active && pci->cookie == active && offset <= 252 && !(offset & 3));
    return active->pci[offset / 4];
}

extern "C" void gpu_pci_write32(const GpuPciDevice *pci, uint32_t offset, uint32_t value)
{
    assert(active && pci->cookie == active && offset == 4 && !(value >> 16));
    active->pci[1] = (active->pci[1] & 0xffff0000) | value;
}

extern "C" G2DStatus gpu_mmio_map(const GpuPciDevice *pci, uint32_t bar, uint64_t offset, uint64_t bytes, void **mapped)
{
    assert(active && pci->cookie == active && bar == 0);
    assert((offset == 0 && bytes == 2 * 1024 * 1024) ||
           (offset == 2 * 1024 * 1024 && bytes == active->table.size() * 4));
    ++active->mappings;
    *mapped = active->table.data(); // Registers use the explicitly supplied independent transport.
    return G2D_OK;
}

extern "C" G2DStatus gpu_dma_allocate(uint64_t bytes, GpuDmaBuffer *buffer)
{
    auto &d = *active;
    *buffer = {};
    if (++d.allocations == d.fail_allocation) return G2D_NO_MEMORY;
    assert((d.pci[1] & 4) && (d.registers[kAck] & 1));
    bytes      = (bytes + 4095) & ~4095ULL;
    void *data = std::aligned_alloc(4096, bytes);
    assert(data);
    std::memset(data, 0, bytes);
    *buffer = {d.physical, bytes, data};
    assert(d.memory.emplace(d.physical, *buffer).second);
    d.physical += bytes + 0x9000;
    return G2D_OK;
}

extern "C" void gpu_dma_release(GpuDmaBuffer *buffer)
{
    if (!buffer->data) return;
    assert(active->memory.erase(buffer->physical) == 1);
    ++active->releases;
    std::free(buffer->data);
    *buffer = {};
}

extern "C" uint32_t gpu_boot_display_ready()
{
    return active->boot_ready;
}
extern "C" uint64_t gpu_now_ns()
{
    return active->clock;
}
extern "C" void gpu_sleep_ns(uint64_t ns)
{
    active->clock += ns;
}

void write_serial_fmt(const char *, ...) {}
bool g2d_platform_can_run()
{
    return !locked;
}
bool g2d_platform_is_worker()
{
    return true;
}
void g2d_state_lock()
{
    assert(!locked);
    locked = true;
}
void g2d_state_unlock()
{
    assert(locked);
    locked = false;
}
uint64_t g2d_platform_now()
{
    assert(!locked);
    return active->clock;
}
void g2d_platform_sleep(uint64_t ns)
{
    assert(!locked);
    Device::sleep(active, ns);
}
void g2d_platform_notify_worker()
{
    assert(!locked);
}

G2DStatus g2d_platform_start_worker()
{
    return G2D_OK;
}

extern "C" G2DStatus __real_g2d_register_driver3(const G2DDriverDesc *, const G2DDriverOps3 *, void *);
extern "C" G2DStatus __wrap_g2d_register_driver3(const G2DDriverDesc *desc, const G2DDriverOps3 *ops, void *context)
{
    const auto result = __real_g2d_register_driver3(desc, ops, context);
    if (result == G2D_OK)
    {
        registered_ops     = *ops;
        registered_context = context;
    }
    return result;
}

int main()
{
    admission();
    lifecycle(1);
    lifecycle(2);
    display_admission();
    managed_backend();
    quarantine();
    std::puts("Haswell: PCI/forcewake, GGTT/BLT, 16x128 managed batch operations, residency, CPU fallback and "
              "quarantine passed");
}
