// Independent PCI/MMIO/GGTT/BCS model for the production Skylake owner.
// This exercises the real Gen9 owner and command stream, not Intel silicon.
#include "../kmod/graphics/gpu/intel_skylake_backend.h"
#include <array>
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <vector>

namespace {
constexpr uint32_t kTail = 0x22030, kHead = 0x22034, kStart = 0x22038, kControl = 0x2203c;
constexpr uint32_t kMode = 0x2209c, kPower = 0xa188, kAck = 0x130044, kFlush = 0x101008;
constexpr uint32_t kRenderWake = 0xa278, kRenderAck = 0xd84;
constexpr uint32_t kGfxMode = 0x2229c, kFirst = 128U * 1024 * 1024 / 4096;
constexpr uint32_t kPages = 256U * 1024 * 1024 / 4096;

struct Device;
Device       *active;
G2DDriverOps3 registered_ops{};
void         *registered_context{};
G2DDisplayOps registered_display{};

struct Device
{
    std::array<uint32_t, 64>             pci{};
    std::vector<uint32_t>                mmio;
    std::map<uint32_t, uint32_t>         registers;
    std::map<uint64_t, GpuDmaBuffer>     memory;
    std::vector<uint64_t>                table, original;
    std::vector<uint8_t>                 firmware;
    std::vector<std::array<uint32_t, 2>> writes;
    uint64_t                             clock{}, physical{0x18000000}, last_fence{};
    uint32_t                             flushes{}, fills{}, copies{}, barriers{}, fences{};
    bool                                 boot_ready{true}, refuse_tail{}, consume{true};

    Device() : mmio(2U * 1024 * 1024 / 4), table(2 * 1024 * 1024 / 8)
    {
        assert(!active);
        active              = this;
        pci[0]              = 0x19168086;
        pci[1]              = 0x00100002; // Capabilities + memory, bus mastering initially disabled.
        pci[0x34 / 4]       = 0xd0;
        pci[0xd0 / 4]       = 1;                     // PCI power management capability.
        pci[0x50 / 4]       = (5U << 8) | (1U << 6); // GMS=160 MiB, GGMS=2 MiB. These are separate fields.
        registers[kMode]    = 1U << 9;
        registers[kGfxMode] = 0;                       // Reset-style direct ring-buffer mode using GGTT.
        registers[0x45400]  = (1U << 28) | (1U << 30); // PG1 and PG2 are enabled.
        for (uint32_t i = kFirst; i < kFirst + kPages; ++i)
            table[i] = 2; // Preserve invalid firmware values with ignored bits set.
        original = table;
    }

    ~Device()
    {
        assert(memory.empty());
        active = nullptr;
    }

    GpuPciDevice descriptor(uint16_t device = 0x1916)
    {
        GpuPciDevice result{};
        result.vendor     = 0x8086;
        result.device     = device;
        result.class_code = 0x030000;
        result.bars[0]    = {0xe0000000, 16U * 1024 * 1024, 1};
        result.bars[2]    = {0xd0000000, 256U * 1024 * 1024, 1};
        result.cookie     = this;
        return result;
    }

    uint64_t firmware_display(uint32_t width = 23, uint32_t height = 17, uint32_t pitch = 128,
                              uint32_t format = G2D_RGBA8888)
    {
        firmware.assign(uint64_t(pitch) * height, 0xa7);
        registers[0x70180] = (1U << 31) | (4U << 24) | (format == G2D_RGBA8888 ? 1U << 20 : 0U);
        registers[0x70188] = pitch / 64;
        registers[0x70190] = (height - 1) << 16 | (width - 1);
        registers[0x701a4] = 0;
        registers[0x701ac] = 8U * 1024 * 1024;
        registers[0x6001c] = (width - 1) << 16 | (height - 1);
        registers[0x43208] = registers[0x6f800] = registers[0x6f840] = registers[0x203c] = 0;
        registers[0x70080] = registers[0x70280] = registers[0x70380] = 0;
        for (uint32_t i = 0; i < (firmware.size() + 4095) / 4096; ++i)
            table[8U * 1024 * 1024 / 4096 + i] = (0x30000000ULL + uint64_t(i) * 4096) | 1;
        original = table;
        return descriptor().bars[2].address + 8U * 1024 * 1024;
    }

    static uint32_t read(void *context, uint32_t offset)
    {
        auto &device = *static_cast<Device *>(context);
        if (offset == kFlush) return 0;
        if (offset != kPower && offset != kAck && offset != kRenderWake && offset != kRenderAck)
            assert(device.registers[kAck] & 1);
        if (offset == 0x203c) assert(device.registers[kRenderAck] & 1);
        if ((offset >= 0x70000 && offset < 0x71000) || offset == 0x43208 || offset == 0x6f800 || offset == 0x6f840)
            assert(device.registers[0x45400] & (1U << 28));
        if ((offset >= 0x71000 && offset < 0x73000) || offset == 0x60800 || offset == 0x60840 || offset == 0x61800 ||
            offset == 0x61840 || offset == 0x62800 || offset == 0x62840)
            assert(device.registers[0x45400] & (1U << 30));
        return device.registers[offset];
    }

    static void write(void *context, uint32_t offset, uint32_t value)
    {
        auto &device = *static_cast<Device *>(context);
        device.writes.push_back({offset, value});
        if (offset == kPower || offset == kRenderWake)
        {
            assert((value >> 16) == 1 && !(value & 0xfffe));
            device.registers[offset]                               = value & 1;
            device.registers[offset == kPower ? kAck : kRenderAck] = value & 1;
            return;
        }
        assert(device.registers[kAck] & 1);
        if (offset == kFlush)
        {
            assert(value == 1);
            ++device.flushes;
            return;
        }
        if (offset == kMode)
        {
            assert(!(value & (1U << 25)));
            const uint32_t mask      = value >> 16;
            device.registers[offset] = (device.registers[offset] & ~mask) | (value & mask);
            if (value & (1U << 8)) device.registers[offset] |= 1U << 9;
            return;
        }
        if (offset == kHead || offset == kStart) assert(!(device.registers[kControl] & 1));
        if (offset == kControl && (value & 1))
            assert((device.registers[kMode] & (1U << 8)) && (device.pci[1] & 4) && device.memory.size() >= 2);
        if (offset == kTail && (device.registers[kControl] & 1) && device.refuse_tail) return;
        device.registers[offset] = value;
        if (offset == kTail && (device.registers[kControl] & 1)) device.registers[kMode] &= ~(1U << 9);
    }

    static uint64_t now(void *context)
    {
        return static_cast<Device *>(context)->clock;
    }

    static void sleep(void *context, uint64_t ns)
    {
        auto &device  = *static_cast<Device *>(context);
        device.clock += ns;
        if (device.consume && (device.registers[kControl] & 1)) device.drain();
    }

    gpu::IntelRegisterIo io()
    {
        return {this, read, write, now, sleep};
    }

    uint8_t *translate(uint64_t address, uint32_t bytes)
    {
        assert(bytes <= 4096 - address % 4096 && address / 4096 < table.size());
        const uint64_t pte = table[address / 4096];
        assert(pte & 1);
        const uint64_t page = pte & 0x0000007ffffff000ULL;
        if (page >= 0x30000000 && page - 0x30000000 < firmware.size())
            return firmware.data() + page - 0x30000000 + address % 4096;
        for (auto &[base, allocation] : memory)
            if (page >= base && page - base < allocation.bytes)
                return static_cast<uint8_t *>(allocation.data) + page - base + address % 4096;
        assert(false && "GGTT references unknown or retired DMA");
        return nullptr;
    }

    uint32_t get32(uint64_t address)
    {
        uint32_t value;
        std::memcpy(&value, translate(address, 4), 4);
        return value;
    }

    void put32(uint64_t address, uint32_t value)
    {
        std::memcpy(translate(address, 4), &value, 4);
    }

    uint64_t get64(uint64_t address)
    {
        uint64_t value;
        std::memcpy(&value, translate(address, 8), 8);
        return value;
    }

    void put64(uint64_t address, uint64_t value)
    {
        std::memcpy(translate(address, 8), &value, 8);
    }

    void drain()
    {
        const uint64_t ring     = registers[kStart];
        const uint32_t bytes    = (registers[kControl] & 0x1ff000) + 4096;
        uint32_t       position = registers[kHead] & 0x1ffffc;
        const uint32_t tail     = registers[kTail];
        for (uint32_t budget = 0; position != tail; ++budget)
        {
            assert(budget < bytes / 4 && position < bytes);
            uint32_t packet[10]{};
            packet[0]      = get32(ring + position);
            uint32_t count = 1;
            if (!packet[0]) {}
            else if ((packet[0] >> 29) == 2)
            {
                assert(registers[kAck] & 1);
                const uint32_t opcode = (packet[0] >> 22) & 127;
                count                 = (packet[0] & 255) + 2;
                assert((opcode == 0x50 && count == 7) || (opcode == 0x53 && count == 10));
                assert(position + count * 4 <= bytes);
                for (uint32_t i = 1; i < count; ++i)
                    packet[i] = get32(ring + position + i * 4);
                const uint32_t dst_pitch = packet[1] & 0xffff;
                const uint32_t left = packet[2] & 0xffff, top = packet[2] >> 16;
                const uint32_t right = packet[3] & 0xffff, bottom = packet[3] >> 16;
                const uint64_t dst = packet[4] | (uint64_t(packet[5]) << 32);
                assert(dst_pitch >= right * 4 && bottom > top && right > left);
                if (opcode == 0x50)
                {
                    const uint32_t color = packet[6];
                    for (uint32_t y = top; y < bottom; ++y)
                        for (uint32_t x = left; x < right; ++x)
                            put32(dst + uint64_t(y) * dst_pitch + uint64_t(x) * 4, color);
                    ++fills;
                }
                else
                {
                    const uint32_t src_x = packet[6] & 0xffff, src_y = packet[6] >> 16;
                    const uint32_t src_pitch = packet[7] & 0xffff;
                    const uint64_t src       = packet[8] | (uint64_t(packet[9]) << 32);
                    assert(src_pitch >= (src_x + right - left) * 4);
                    for (uint32_t y = 0; y < bottom - top; ++y)
                        for (uint32_t x = 0; x < right - left; ++x)
                        {
                            const uint32_t pixel =
                                get32(src + uint64_t(src_y + y) * src_pitch + uint64_t(src_x + x) * 4);
                            put32(dst + uint64_t(top + y) * dst_pitch + uint64_t(left + x) * 4, pixel);
                        }
                    ++copies;
                }
            }
            else
            {
                assert((registers[kAck] & 1) && ((packet[0] >> 23) & 0x3f) == 0x26);
                count = (packet[0] & 0x3f) + 2;
                assert(count == 5 && position + count * 4 <= bytes);
                for (uint32_t i = 1; i < count; ++i)
                    packet[i] = get32(ring + position + i * 4);
                if (packet[0] & (1U << 14))
                {
                    assert(packet[0] & (1U << 18));
                    assert((packet[1] & 63) == 4);
                    const uint64_t address = (packet[1] & ~63U) | (uint64_t(packet[2]) << 32);
                    last_fence             = uint64_t(packet[3]) | (uint64_t(packet[4]) << 32);
                    put64(address, last_fence);
                    ++fences;
                }
                else
                {
                    assert(!(packet[0] & ((1U << 14) | (1U << 18))));
                    for (uint32_t i = 1; i < count; ++i)
                        assert(packet[i] == 0);
                    ++barriers;
                }
            }
            position += count * 4;
            if (position == bytes) position = 0;
        }
        registers[kHead]  = tail;
        registers[kMode] |= 1U << 9;
    }
};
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
    if (!offset)
    {
        assert(bytes == 2U * 1024 * 1024);
        *mapped = active->mmio.data();
    }
    else
    {
        assert(offset == 8U * 1024 * 1024 && bytes == active->table.size() * 8);
        *mapped = active->table.data();
    }
    return G2D_OK;
}

extern "C" G2DStatus gpu_dma_allocate(uint64_t bytes, GpuDmaBuffer *buffer)
{
    *buffer    = {};
    bytes      = (bytes + 4095) & ~4095ULL;
    void *data = std::aligned_alloc(4096, bytes);
    assert(data);
    std::memset(data, 0, bytes);
    *buffer = {active->physical, bytes, data};
    assert(active->memory.emplace(buffer->physical, *buffer).second);
    active->physical += bytes + 0x9000;
    return G2D_OK;
}

extern "C" void gpu_dma_release(GpuDmaBuffer *buffer)
{
    if (!buffer->data) return;
    assert(active->memory.erase(buffer->physical) == 1);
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

extern "C" G2DStatus g2d_register_driver3(const G2DDriverDesc *desc, const G2DDriverOps3 *ops, void *context)
{
    assert(desc && ops && context && !registered_context);
    registered_ops     = *ops;
    registered_context = context;
    return G2D_OK;
}

extern "C" G2DStatus g2d_register_display(void *context, const G2DDisplayOps *ops)
{
    assert(context == registered_context && ops && ops->present && !registered_display.present);
    registered_display = *ops;
    return G2D_OK;
}

void backend_frame_and_native_presentation()
{
    Device               d;
    gpu::SkylakeBackend  backend;
    auto                 pci = d.descriptor();
    auto                 io  = d.io();
    const G2DSurfaceDesc output_desc{23, 17, 128, G2D_RGBA8888, G2D_ALPHA_STRAIGHT};
    const uint64_t       aperture = d.firmware_display(output_desc.width, output_desc.height,
                                                       uint32_t(output_desc.stride_bytes), output_desc.format);
    assert(backend.initialize(pci, &io) == G2D_OK);
    assert(d.fills == 2 && d.copies == 6 && d.barriers == 8 && d.fences == 2);
    assert(backend.install() == G2D_OK && registered_context == &backend);

    const G2DSurfaceDesc desc{23, 17, 23 * 4 + 12, G2D_RGBA8888, G2D_ALPHA_STRAIGHT};
    std::vector<uint8_t> input(desc.stride_bytes * desc.height, 0x27);
    std::vector<uint8_t> expected(input.size(), 0x27);
    std::vector<uint8_t> output(output_desc.stride_bytes * output_desc.height, 0xa7);
    G2DSurfaceView       in{desc, input.data(), input.size(), G2D_ACCESS_READ};
    G2DSurfaceView       reference{desc, expected.data(), expected.size(), G2D_ACCESS_READ_WRITE};
    assert(backend.configure_display(output_desc, aperture) == G2D_OK && backend.install_display() == G2D_OK);

    void *native{};
    assert(registered_ops.single.create_surface(&backend, &desc, &native) == G2D_OK);
    assert(registered_ops.single.upload(&backend, native, &in) == G2D_OK);
    G2DDriverOperation operation{
        sizeof(G2DDriverOperation), G2D_OP_FILL, 0, native, nullptr, {2,  3,  17,  11 },
             0, 0, {91, 37, 203, 127},
             0
    };
    assert(g2d_fill_rect(&reference, &operation.rect, operation.color) == G2D_OK);
    assert(registered_ops.submit_batch(&backend, &operation, 1, {101, 1}) == G2D_PENDING);
    d.drain();
    assert(registered_ops.single.poll_fence(&backend, {101, 1}) == G2D_OK);
    const uint32_t copies = d.copies;
    assert(registered_display.present(&backend, native, &desc) == G2D_OK);
    assert(d.copies == copies + 1); // The production present path publishes an actual Gen9 BLT.
    assert(d.firmware.size() == output.size());
    for (uint32_t y = 0; y < desc.height; ++y)
        assert(std::memcmp(d.firmware.data() + uint64_t(y) * output_desc.stride_bytes,
                           expected.data() + uint64_t(y) * desc.stride_bytes, desc.width * 4) == 0);
    for (uint32_t y = 0; y < output_desc.height; ++y)
        for (uint32_t x = desc.width * 4; x < output_desc.stride_bytes; ++x)
            assert(d.firmware[uint64_t(y) * output_desc.stride_bytes + x] == 0xa7);
    const auto visible = d.firmware;
    registered_ops.single.release_surface(&backend, native);
    assert(d.firmware == visible); // Render allocation retirement cannot retire firmware scanout.
    const G2DStatus stopped = backend.stop();
    assert(stopped == G2D_OK && backend.firmware_output_preserved() && d.memory.empty() && d.table == d.original);
    registered_ops     = {};
    registered_context = nullptr;
    registered_display = {};
}

void display_admission_and_changes()
{
    for (uint32_t variant = 0; variant < 31; ++variant)
    {
        Device               d;
        auto                 aperture = d.firmware_display();
        auto                 pci      = d.descriptor();
        auto                 io       = d.io();
        const G2DSurfaceDesc desc{23, 17, 128, G2D_RGBA8888, G2D_ALPHA_STRAIGHT};
        switch (variant)
        {
        case 0: d.registers[0x45400] = 0; break; // Must reject before reading PG1.
        case 1: d.registers[0x45504] = 1; break; // Autonomous DC5 must not be accepted.
        case 2: d.registers[0x70180] &= ~(1U << 31); break;
        case 3: d.registers[0x70180] ^= 1U << 20; break;
        case 4: d.registers[0x70180] = (1U << 31) | (14U << 26); break; // HSW encoding is invalid on SKL.
        case 5: d.registers[0x70180] |= 1U << 10; break;
        case 6: d.registers[0x70180] |= 1U << 11; break;
        case 7: d.registers[0x70180] |= 1U << 12; break;
        case 8: d.registers[0x70180] |= 1U << 15; break;
        case 9: d.registers[0x70180] |= 1U << 9; break;
        case 10: d.registers[0x70180] |= 1U << 4; break;
        case 11: d.registers[0x70180] |= 1U << 21; break;
        case 12: d.registers[0x70180] |= 1U; break;
        case 13: d.registers[0x70188] = 128; break; // HSW byte-stride is invalid on SKL.
        case 14: d.registers[0x70190] ^= 1; break;
        case 15: d.registers[0x7018c] = 1; break;
        case 16: d.registers[0x701a4] = 1; break;
        case 17: d.registers[0x701ac] += 4096; break;
        case 18: d.registers[0x6f800] = 1U << 31; break;
        case 19: d.registers[0x6f840] = 1U << 29; break;
        case 20: d.registers[0x43208] = 1U << 31; break;
        case 21: d.registers[0x68180] = 1U << 31; break;
        case 22: d.registers[0x68280] = 1U << 31; break;
        case 23: d.registers[0x70380] = 1U << 31; break;
        case 24: d.registers[0x71380] = 1U << 31; break;
        case 25: d.registers[0x72380] = 1U << 31; break;
        case 26: d.registers[0x60800] = 1U << 31; break;
        case 27: d.registers[0x61840] = 1U << 29; break;
        case 28: d.registers[0x72080] = 0x27; break;
        case 29: aperture += 64; break;
        case 30: pci.bars[2].memory = 0; break;
        }
        gpu::SkylakeGpu gpu;
        assert(gpu.start(pci, &io) == G2D_OK);
        const auto writes   = d.writes;
        const auto firmware = d.firmware;
        assert(gpu.configure_display(desc, aperture) == G2D_UNSUPPORTED);
        assert(d.writes == writes && d.firmware == firmware);
        assert(gpu.stop() == G2D_OK && d.memory.empty() && d.table == d.original);
    }
    for (uint32_t variant = 0; variant < 8; ++variant)
    {
        Device               d;
        const auto           aperture = d.firmware_display();
        auto                 io       = d.io();
        const G2DSurfaceDesc desc{23, 17, 128, G2D_RGBA8888, G2D_ALPHA_STRAIGHT};
        gpu::SkylakeGpu      gpu;
        assert(gpu.start(d.descriptor(), &io) == G2D_OK);
        assert(gpu.configure_display(desc, aperture) == G2D_OK);
        gpu::IntelSurface *surface{};
        assert(gpu.create(desc, &surface) == G2D_OK);
        switch (variant)
        {
        case 0: d.registers[0x45400] &= ~(1U << 28); break; // Validate power before any gated reads.
        case 1: d.registers[0x45400] &= ~(1U << 30); break;
        case 2: d.registers[0x45504] = 2; break;
        case 3: d.registers[0x70188] += 1; break;
        case 4: d.registers[0x70180] ^= 1U << 20; break;
        case 5: d.registers[0x70380] = 1U << 31; break;
        case 6: d.registers[0x6f800] = 1U << 31; break;
        case 7:
            d.table[8U * 1024 * 1024 / 4096]    ^= 1ULL << 32;
            d.original[8U * 1024 * 1024 / 4096] ^= 1ULL << 32;
            break;
        }
        const auto writes  = d.writes;
        const auto visible = d.firmware;
        assert(gpu.present(surface) == G2D_DEVICE_LOST);
        assert(d.writes == writes && d.firmware == visible); // No tail was published to changed scanout.
        assert(gpu.stop() == G2D_OK && !gpu.firmware_output_preserved());
        assert(d.memory.empty() && d.table == d.original);
    }
    // A PG2-off eDP/pipe-A boot must not read any gated B/C/ABC-SRD state.
    Device     d;
    const auto aperture     = d.firmware_display(23, 17, 128, G2D_BGRA8888);
    d.registers[0x45400]    = 1U << 28;
    auto                 io = d.io();
    gpu::SkylakeGpu      gpu;
    const G2DSurfaceDesc desc{23, 17, 128, G2D_BGRA8888, G2D_ALPHA_STRAIGHT};
    assert(gpu.start(d.descriptor(), &io) == G2D_OK && gpu.configure_display(desc, aperture) == G2D_OK);
    assert(gpu.stop() == G2D_OK && gpu.firmware_output_preserved());
}

int main()
{
    {
        Device          d;
        gpu::SkylakeGpu gpu;
        auto            pci = d.descriptor();
        auto            io  = d.io();
        assert(gpu.start(pci, &io) == G2D_OK && gpu.healthy());
        assert(d.pci[1] == 0x00100006 && d.memory.size() == 2 && d.flushes == 2);
        assert(gpu.start(pci, &io) == G2D_BUSY);

        const G2DSurfaceDesc desc{37, 19, 37 * 4 + 12, G2D_BGRA8888, G2D_ALPHA_STRAIGHT};
        gpu::IntelSurface   *source{}, *target{};
        assert(gpu.create(desc, &source) == G2D_OK && gpu.create(desc, &target) == G2D_OK);
        std::vector<uint8_t> input(desc.stride_bytes * desc.height, 0x5a);
        std::vector<uint8_t> expected(input.size(), 0x19), actual(input.size(), 0x19);
        for (uint32_t i = 0; i < input.size(); ++i)
            input[i] = uint8_t(i * 29 + i / 13);
        G2DSurfaceView in{desc, input.data(), input.size(), G2D_ACCESS_READ};
        G2DSurfaceView reference{desc, expected.data(), expected.size(), G2D_ACCESS_READ_WRITE};
        G2DSurfaceView out{desc, actual.data(), actual.size(), G2D_ACCESS_WRITE};
        assert(gpu.upload(source, in) == G2D_OK && gpu.upload(target, reference) == G2D_OK);

        uint32_t             words[32]{};
        gpu::IntelBltEncoder encoder(gpu::IntelGeneration::Skylake, words, 32);
        const G2DRect        area{2, 3, 21, 11};
        const G2DColor       color{17, 83, 201, 127};
        assert(encoder.fill(target->linear, area, color) == G2D_OK);
        assert(g2d_fill_rect(&reference, &area, color) == G2D_OK);
        assert(encoder.copy(target->linear, 7, 5, source->linear, area) == G2D_OK);
        assert(g2d_blit(&reference, 7, 5, &in, &area, G2D_COPY_RGBA, 0) == G2D_OK);
        assert(encoder.finish(false) == G2D_OK);
        const G2DDriverFence ticket{91, 1};
        assert(gpu.submit(words, encoder.count(), ticket) == G2D_PENDING);
        assert(gpu.wait(ticket) == G2D_OK && d.last_fence == 1);
        assert(gpu.download(target, {0, 0, desc.width, desc.height}, out) == G2D_OK);
        assert(actual == expected); // Includes untouched pixels and per-row padding.
        assert(d.fills == 1 && d.copies == 1 && d.barriers == 0 && d.fences == 1);

        assert(gpu.release(source) == G2D_OK && gpu.release(target) == G2D_OK);
        assert(gpu.stop() == G2D_OK && gpu.stop() == G2D_OK);
        assert(d.memory.empty() && d.table == d.original && d.pci[1] == 0x00100002 && d.registers[kAck] == 0);
    }
    {
        Device          d;
        gpu::SkylakeGpu gpu;
        auto            pci = d.descriptor(0x1912);
        auto            io  = d.io();
        assert(!gpu::SkylakeGpu::supports(pci)); // The non-target HD 530 ID is not admitted.
        assert(gpu.start(pci, &io) == G2D_UNSUPPORTED && d.writes.empty());
        pci                   = d.descriptor();
        d.registers[kGfxMode] = 1U << 15;
        assert(gpu.start(pci, &io) == G2D_BUSY);
        assert(gpu.stop() == G2D_OK && d.memory.empty() && d.table == d.original && d.registers[kAck] == 0);
    }
    backend_frame_and_native_presentation();
    display_admission_and_changes();
    std::puts(
        "Skylake Gen9: PCI/forcewake, 64-bit GGTT, BCS fill/copy/present, 31 rejected layouts, state guards passed");
}
