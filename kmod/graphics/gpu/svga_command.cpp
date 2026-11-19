#include "vmware_svga.h"

extern void write_serial_fmt(const char *, ...);

namespace gpu {
namespace {
struct CommandHeader
{
    volatile uint32_t status, error_offset;
    uint64_t          id;
    uint32_t          flags, length;
    uint64_t          address;
    uint32_t          offset, dx_context, zero[6];
};
static_assert(sizeof(CommandHeader) == 64, "SVGA command-buffer wire header");
constexpr uint32_t kCommandBytes = 64 * 1024;
} // namespace

uint32_t VmwareSvga::device_capability(uint32_t index) const
{
    if (!healthy_ || !(capabilities_ & 0x08000000U)) return 0;
    write(52, index);
    return read(52);
}

G2DStatus VmwareSvga::device_command(uint32_t enable)
{
    auto *header    = static_cast<CommandHeader *>(device_commands_.data);
    *header         = {};
    header->id      = ++command_id_;
    header->flags   = 1; // No interrupt; bootstrap and runtime use bounded polling.
    header->length  = 12;
    header->address = device_commands_.physical + sizeof(CommandHeader);
    auto *words     = reinterpret_cast<uint32_t *>(header + 1);
    words[0]        = 1; // Device-context START_STOP_CONTEXT, not an SVGA3D packet.
    words[1]        = enable;
    words[2]        = 0; // Native queue zero.
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    write(49, uint32_t(device_commands_.physical >> 32));
    write(48, uint32_t(device_commands_.physical) | 0x3f); // Device context in low address bits.
    const uint64_t start = gpu_now_ns();
    while (__atomic_load_n(&header->status, __ATOMIC_ACQUIRE) == 0)
    {
        if (gpu_now_ns() - start >= G2D_DEVICE_TIMEOUT_NS) return G2D_TIMED_OUT;
        gpu_sleep_ns(100000);
    }
    if (header->status != 1)
    {
        write_serial_fmt("gpu svga: device command status=%u offset=%u\n", header->status, header->error_offset);
        return G2D_DEVICE_LOST;
    }
    return G2D_OK;
}

G2DStatus VmwareSvga::start_command_queue()
{
    if (!healthy_) return G2D_DEVICE_LOST;
    if (native_started_ || device_commands_.data) return G2D_BUSY;
    if (!(capabilities_ & 0x01000000U) || !(fifo_.capabilities() & 1)) return G2D_UNSUPPORTED;
    if (pending_fence_) return G2D_BUSY;
    G2DStatus status = gpu_dma_allocate(4096, &device_commands_);
    if (status == G2D_OK) status = gpu_dma_allocate(sizeof(CommandHeader) + kCommandBytes + 8, &native_commands_);
    if (status != G2D_OK)
    {
        // No address has reached the device on this path.
        gpu_dma_release(&device_commands_);
        gpu_dma_release(&native_commands_);
        return status;
    }
    native_started_ = true; // Any failed/ambiguous activation pins both allocations.
    status          = device_command(1);
    if (status != G2D_OK) native_fault_ = true;
    return status;
}

G2DStatus VmwareSvga::submit_context(const uint32_t *words, uint32_t count, uint32_t context, G2DDriverFence ticket)
{
    if (!healthy_ || native_fault_) return G2D_DEVICE_LOST;
    if (!native_started_) return G2D_UNSUPPORTED;
    if (pending_fence_ || native_pending_) return G2D_BUSY;
    if (!words || !count || count > kCommandBytes / 4) return G2D_INVALID;
    if (command_id_ == uint64_t(-1)) return G2D_DEVICE_LOST;
    auto *header       = static_cast<CommandHeader *>(native_commands_.data);
    *header            = {};
    header->id         = ++command_id_;
    header->flags      = context == uint32_t(-1) ? 1 : 3; // NO_IRQ and optionally DX_CONTEXT.
    header->dx_context = context == uint32_t(-1) ? 0 : context;
    header->length     = (count + 2) * 4;
    header->address    = native_commands_.physical + sizeof(CommandHeader);
    auto *stream       = reinterpret_cast<uint32_t *>(header + 1);
    for (uint32_t i = 0; i < count; ++i)
        stream[i] = words[i];
    uint32_t fence = ++next_fence_;
    if (!fence) fence = ++next_fence_;
    stream[count]     = 30;
    stream[count + 1] = fence;
    pending_fence_    = fence;
    pending_ticket_   = ticket;
    native_pending_   = true;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    write(49, uint32_t(native_commands_.physical >> 32));
    write(48, uint32_t(native_commands_.physical));
    return G2D_PENDING;
}

G2DStatus VmwareSvga::poll_context(G2DDriverFence ticket)
{
    if (ticket.device_generation != pending_ticket_.device_generation || ticket.sequence != pending_ticket_.sequence)
        return G2D_INVALID;
    auto    *header = static_cast<CommandHeader *>(native_commands_.data);
    uint32_t status = __atomic_load_n(&header->status, __ATOMIC_ACQUIRE);
    if (!status) return G2D_PENDING;
    if (status != 1)
    {
        write_serial_fmt("gpu svga: command status=%u offset=%u id=%llu\n", status, header->error_offset,
                         (unsigned long long)header->id);
        const auto *body = reinterpret_cast<const uint32_t *>(header + 1);
        if (header->error_offset < header->length && !(header->error_offset & 3))
            write_serial_fmt("gpu svga: rejected opcode=%u bytes=%u\n", body[header->error_offset / 4], header->length);
        native_fault_ = true;
        healthy_      = false;
        return G2D_DEVICE_LOST;
    }
    if (int32_t(fifo_.fence() - pending_fence_) < 0) return G2D_PENDING;
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    native_pending_ = false;
    pending_fence_  = 0;
    pending_ticket_ = {};
    return G2D_OK;
}

G2DStatus VmwareSvga::execute_context(const uint32_t *words, uint32_t count, uint32_t context)
{
    const G2DDriverFence ticket{uint64_t(-3), uint64_t(next_fence_) + 1};
    G2DStatus            status = submit_context(words, count, context, ticket);
    if (status != G2D_PENDING) return status;
    const uint64_t start = gpu_now_ns();
    // Short command buffers often complete before a scheduler tick. Poll for
    // at most 100 us per submission, then use the ordinary yielding timeout
    // path; a slow host must never turn this into an unbounded busy wait.
    constexpr uint64_t kInitialPollBudgetNs = 100000ULL;
    do
    {
        status = poll(ticket);
        if (status == G2D_PENDING)
        {
            if (gpu_now_ns() - start >= G2D_DEVICE_TIMEOUT_NS)
            {
                native_fault_ = true;
                healthy_      = false;
                return G2D_TIMED_OUT;
            }
            if (gpu_now_ns() - start < kInitialPollBudgetNs)
                __asm__ volatile("pause");
            else
                gpu_sleep_ns(100000);
        }
    } while (status == G2D_PENDING);
    return status;
}

G2DStatus VmwareSvga::stop_command_queue()
{
    if (!native_started_) return G2D_OK;
    // Never infer DMA safety from a caller timeout, a command error or a FIFO-only drain.
    // Recovery from an ambiguous native command remains quarantined until device reset.
    if (native_fault_ || native_pending_ || pending_fence_) return G2D_DEVICE_LOST;
    G2DStatus status = device_command(0);
    if (status != G2D_OK)
    {
        native_fault_ = true;
        return status;
    }
    native_started_ = false;
    gpu_dma_release(&native_commands_);
    gpu_dma_release(&device_commands_);
    return G2D_OK;
}
} // namespace gpu
