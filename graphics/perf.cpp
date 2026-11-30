#include <cpu/lock.h>
#include <graphics/gpu_platform.h>
#include <graphics/perf.h>

namespace {
spin_t               lock = SPIN_INIT;
GraphicsPerfSnapshot data{};
uint64_t             active_session{}, next_session{};
} // namespace

GraphicsPerfStamp graphics_perf_begin(GraphicsPerfStage stage)
{
    const uint64_t session = __atomic_load_n(&active_session, __ATOMIC_ACQUIRE);
    if (!session || uint32_t(stage) >= GFXPERF_STAGE_COUNT) return {};
    const uint64_t now = gpu_now_ns();
    spin_lock(&lock);
    const bool admitted = session == active_session;
    if (admitted) ++data.stages[stage].started;
    spin_unlock(&lock);
    return admitted ? GraphicsPerfStamp{session, now} : GraphicsPerfStamp{};
}

void graphics_perf_end(GraphicsPerfStage stage, GraphicsPerfStamp stamp, uint64_t bytes, bool success)
{
    if (!stamp.session || uint32_t(stage) >= GFXPERF_STAGE_COUNT) return;
    const uint64_t now     = gpu_now_ns();
    const uint64_t elapsed = now >= stamp.started_ns ? now - stamp.started_ns : 0;
    uint32_t       bucket  = 0;
    while (bucket + 1 < GRAPHICS_PERF_BUCKETS && elapsed > (250000ULL << bucket))
        ++bucket;
    spin_lock(&lock);
    if (stamp.session == active_session)
    {
        auto &sample = data.stages[stage];
        ++sample.count;
        if (!success) ++sample.failures;
        sample.total_ns += elapsed;
        if (elapsed > sample.max_ns) sample.max_ns = elapsed;
        sample.bytes += bytes;
        ++sample.histogram[bucket];
    }
    spin_unlock(&lock);
}

void graphics_perf_cancel(GraphicsPerfStage stage, GraphicsPerfStamp stamp)
{
    if (!stamp.session || uint32_t(stage) >= GFXPERF_STAGE_COUNT) return;
    spin_lock(&lock);
    if (stamp.session == active_session && data.stages[stage].started) --data.stages[stage].started;
    spin_unlock(&lock);
}

void graphics_perf_commands(GraphicsPerfStamp stamp, uint64_t device, uint64_t cpu)
{
    if (!stamp.session) return;
    spin_lock(&lock);
    if (stamp.session == active_session)
    {
        data.device_commands += device;
        data.cpu_commands    += cpu;
    }
    spin_unlock(&lock);
}

bool graphics_perf_start()
{
    const uint64_t now = gpu_now_ns();
    spin_lock(&lock);
    if (active_session || next_session == ~uint64_t(0))
    {
        spin_unlock(&lock);
        return false;
    }
    const auto     width = data.width, height = data.height, vendor = data.vendor, device = data.device;
    const uint64_t capabilities = data.capabilities;
    data                        = {};
    data.abi_version            = GRAPHICS_PERF_ABI_VERSION;
    data.struct_size            = sizeof(data);
    data.width                  = width;
    data.height                 = height;
    data.vendor                 = vendor;
    data.device                 = device;
    data.capabilities           = capabilities;
    data.session                = ++next_session;
    data.started_ns             = now;
    data.active                 = 1;
    __atomic_store_n(&active_session, data.session, __ATOMIC_RELEASE);
    spin_unlock(&lock);
    return true;
}

bool graphics_perf_stop()
{
    const uint64_t now = gpu_now_ns();
    spin_lock(&lock);
    const bool was_active = active_session != 0;
    if (was_active)
    {
        __atomic_store_n(&active_session, 0ULL, __ATOMIC_RELEASE);
        data.active     = 0;
        data.stopped_ns = now;
    }
    spin_unlock(&lock);
    return was_active;
}

bool graphics_perf_enabled()
{
    return __atomic_load_n(&active_session, __ATOMIC_ACQUIRE) != 0;
}

void graphics_perf_expire(uint64_t now)
{
    spin_lock(&lock);
    // Recheck the current session under the same lock as start/stop. A newer
    // session must not be stopped using an older snapshot's deadline.
    if (active_session && now >= data.started_ns && now - data.started_ns >= 120000000000ULL)
    {
        __atomic_store_n(&active_session, 0ULL, __ATOMIC_RELEASE);
        data.active     = 0;
        data.stopped_ns = now;
    }
    spin_unlock(&lock);
}

void graphics_perf_snapshot(GraphicsPerfSnapshot *snapshot)
{
    if (!snapshot) return;
    spin_lock(&lock);
    *snapshot             = data;
    snapshot->abi_version = GRAPHICS_PERF_ABI_VERSION;
    snapshot->struct_size = sizeof(data);
    spin_unlock(&lock);
}

void graphics_perf_output(uint32_t width, uint32_t height, uint32_t vendor, uint32_t device, uint64_t capabilities)
{
    spin_lock(&lock);
    data.width        = width;
    data.height       = height;
    data.vendor       = vendor;
    data.device       = device;
    data.capabilities = capabilities;
    spin_unlock(&lock);
}
