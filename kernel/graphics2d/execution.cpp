#include <graphics/accel2d_driver.h>

#include "internal.h"

namespace {
struct SurfaceEntry
{
    G2DSurface *surface;
    void       *device_object;
    uint64_t    uploaded_version;
};
} // namespace

// A fence is also the queue-owned job. No caller stack, process, thread, or borrowed view is retained.
struct G2DFence
{
    uint32_t           references, cancel_requested;
    int32_t            status, device_status;
    uint32_t           state, completed_commands, cpu_commands, device_commands;
    uint64_t           sequence;
    G2DFence          *next;
    G2DCommand        *commands;
    uint32_t           command_count;
    SurfaceEntry      *surfaces;
    uint32_t           surface_count;
    G2DFence         **dependencies;
    uint32_t           dependency_count;
    G2DDriverOperation device_operation;
    G2DDriverFence     ticket;
    G2DSurfaceView     staging;
    G2DRect            download_rect;
    uint64_t           device_started_ns, last_quiesce_ns;
    bool               quiesce_attempted;
};

namespace {
G2DFence     *queue_head, *queue_tail;
uint64_t      next_sequence;
uint32_t      executor, runtime_state;
G2DQueueStats statistics;

struct Driver
{
    bool         registered, enabled;
    char         name[64];
    uint64_t     capabilities, generation, sequence;
    G2DDriverOps ops;
    void        *context;
    G2DFence    *owner; // Only the FIFO head can own device objects or accepted work.
} driver;
uint64_t next_device_generation;

bool enter_executor()
{
    uint32_t expected = 0;
    return __atomic_compare_exchange_n(&executor, &expected, 1U, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED);
}

void leave_executor()
{
    __atomic_store_n(&executor, 0U, __ATOMIC_RELEASE);
}

void increment(uint64_t *counter)
{
    __atomic_add_fetch(counter, 1ULL, __ATOMIC_RELAXED);
}

void set_state(G2DFence *job, uint32_t state)
{
    __atomic_store_n(&job->state, state, __ATOMIC_RELEASE);
}

bool cancelled(const G2DFence *job)
{
    return __atomic_load_n(&job->cancel_requested, __ATOMIC_ACQUIRE) != 0;
}

G2DOperation cpu_operation(const G2DCommand &command)
{
    return {command.type,           command.mode,  &command.dst->view, command.src ? &command.src->view : nullptr,
            command.rect,           command.dst_x, command.dst_y,      command.color,
            command.alpha_threshold};
}

void release_job_storage(G2DFence *job)
{
    // Reservations and device objects have already been retired. This function never holds a spin lock.
    for (uint32_t i = 0; i < job->surface_count; ++i)
        g2d_surface_release(job->surfaces[i].surface);
    for (uint32_t i = 0; i < job->dependency_count; ++i)
        g2d_fence_release(job->dependencies[i]);
    free(job->surfaces);
    free(job->dependencies);
    free(job->commands);
    job->surfaces      = nullptr;
    job->dependencies  = nullptr;
    job->commands      = nullptr;
    job->surface_count = job->dependency_count = 0;
}

void add_surface(G2DFence *job, G2DSurface *surface)
{
    if (!surface) return;
    for (uint32_t i = 0; i < job->surface_count; ++i)
        if (job->surfaces[i].surface == surface) return;
    g2d_surface_retain(surface);
    job->surfaces[job->surface_count++] = {surface, nullptr, 0};
}

SurfaceEntry *entry_for(G2DFence *job, G2DSurface *surface)
{
    for (uint32_t i = 0; i < job->surface_count; ++i)
        if (job->surfaces[i].surface == surface) return &job->surfaces[i];
    return nullptr;
}

void discard_staging(G2DFence *job)
{
    free(job->staging.pixels);
    job->staging = {};
}

void release_device_storage(G2DFence *job)
{
    // Only called after completion/rejection or successful quiesce, under the single-executor gate.
    for (uint32_t i = 0; i < job->surface_count; ++i)
    {
        SurfaceEntry &entry = job->surfaces[i];
        if (entry.device_object) driver.ops.release_surface(driver.context, entry.device_object);
        entry.device_object    = nullptr;
        entry.uploaded_version = 0;
    }
    if (driver.owner == job) driver.owner = nullptr;
    discard_staging(job);
}

void finish(G2DFence *job, G2DStatus status)
{
    release_device_storage(job);
    g2d_state_lock();
    queue_head = job->next;
    if (!queue_head) queue_tail = nullptr;
    for (uint32_t i = 0; i < job->surface_count; ++i)
        g2d_surface_unreserve(job->surfaces[i].surface);
    __atomic_sub_fetch(&statistics.queued_batches, 1U, __ATOMIC_RELAXED);
    set_state(job, G2D_FENCE_COMPLETE);
    // Release ordering makes committed CPU pixels and map availability visible to fence pollers.
    __atomic_store_n(&job->status, (int32_t)status, __ATOMIC_RELEASE);
    g2d_state_unlock();
    increment(&statistics.completed);
    if (status == G2D_CANCELLED) increment(&statistics.cancelled);
    if (status == G2D_DEPENDENCY_FAILED) increment(&statistics.dependency_failures);
    release_job_storage(job);
    g2d_fence_release(job); // Drop the queue's reference last, outside the metadata lock.
}

void command_completed(G2DFence *job, bool device)
{
    __atomic_add_fetch(&job->completed_commands, 1U, __ATOMIC_RELEASE);
    if (device)
    {
        __atomic_add_fetch(&job->device_commands, 1U, __ATOMIC_RELAXED);
        increment(&statistics.device_commands);
    }
    else
    {
        __atomic_add_fetch(&job->cpu_commands, 1U, __ATOMIC_RELAXED);
        increment(&statistics.cpu_commands);
    }
    set_state(job, G2D_FENCE_RUNNING);
    if (job->completed_commands == job->command_count) finish(job, G2D_OK);
}

void execute_cpu(G2DFence *job)
{
    const G2DCommand &command = job->commands[job->completed_commands];
    G2DOperation      op      = cpu_operation(command);
    G2DRegion         region  = g2d_clip_region(op);
    G2DStatus         status  = g2d_execute(&op);
    if (status != G2D_OK)
    {
        finish(job, status);
        return;
    }
    if (region.width > 0 && region.height > 0)
        __atomic_add_fetch(&command.dst->content_version, 1ULL, __ATOMIC_RELEASE);
    command_completed(job, false);
}

G2DStatus prepare_surface(G2DFence *job, G2DSurface *surface)
{
    SurfaceEntry *entry = entry_for(job, surface);
    if (!entry->device_object)
    {
        G2DStatus status = driver.ops.create_surface(driver.context, &surface->view.desc, &entry->device_object);
        if (status != G2D_OK) return status == G2D_PENDING ? G2D_UNSUPPORTED : status;
        if (!entry->device_object) return G2D_DEVICE_LOST;
        driver.owner = job;
    }
    uint64_t version = g2d_surface_content_version(surface);
    if (entry->uploaded_version != version)
    {
        G2DSurfaceView source = surface->view;
        source.access         = G2D_ACCESS_READ;
        G2DStatus status      = driver.ops.upload(driver.context, entry->device_object, &source);
        if (status != G2D_OK)
        {
            entry->uploaded_version = 0;
            return status == G2D_PENDING ? G2D_UNSUPPORTED : status;
        }
        entry->uploaded_version = version;
    }
    return G2D_OK;
}

// A rejection leaves the authoritative CPU copy untouched. Already created device objects stay job-owned.
G2DStatus dispatch_device(G2DFence *job, const G2DCommand &command, const G2DRegion &region)
{
    G2DStatus status = driver.ops.query_op(driver.context, &command);
    if (status != G2D_OK) return status == G2D_PENDING ? G2D_UNSUPPORTED : status;
    G2DSurfaceDesc staging_desc = {(uint32_t)region.width, (uint32_t)region.height, (uint64_t)region.width * 4,
                                   command.dst->view.desc.format, command.dst->view.desc.alpha_mode};
    uint64_t       span, allocation;
    status = g2d_check_layout(&staging_desc, &span, &allocation);
    if (status != G2D_OK) return status;
    void *pixels = malloc((__SIZE_TYPE__)allocation);
    if (!pixels) return G2D_NO_MEMORY;
    job->staging       = {staging_desc, pixels, allocation, G2D_ACCESS_READ_WRITE};
    job->download_rect = {(int32_t)region.dx, (int32_t)region.dy, (uint32_t)region.width, (uint32_t)region.height};
    status             = prepare_surface(job, command.dst);
    if (status == G2D_OK && command.src) status = prepare_surface(job, command.src);
    if (status != G2D_OK) return status;
    if (driver.sequence == (uint64_t)-1) return G2D_DEVICE_LOST;
    job->ticket           = {driver.generation, ++driver.sequence};
    job->device_operation = {sizeof(G2DDriverOperation),
                             command.type,
                             command.mode,
                             entry_for(job, command.dst)->device_object,
                             command.src ? entry_for(job, command.src)->device_object : nullptr,
                             command.rect,
                             command.dst_x,
                             command.dst_y,
                             command.color,
                             command.alpha_threshold};
    status                = driver.ops.submit(driver.context, &job->device_operation, job->ticket);
    if (status == G2D_OK || status == G2D_PENDING)
    {
        job->device_started_ns = g2d_platform_now();
        set_state(job, G2D_FENCE_DEVICE_PENDING);
        return G2D_PENDING;
    }
    return status;
}

void begin_recovery(G2DFence *job, G2DStatus reason)
{
    driver.enabled = false;
    __atomic_store_n(&job->device_status, (int32_t)reason, __ATOMIC_RELEASE);
    job->quiesce_attempted = false;
    set_state(job, G2D_FENCE_QUIESCING);
    increment(&statistics.device_faults);
    if (reason == G2D_TIMED_OUT) increment(&statistics.device_timeouts);
}

void recover(G2DFence *job)
{
    uint64_t now = g2d_platform_now();
    if (job->quiesce_attempted && now - job->last_quiesce_ns < 10000000ULL) return;
    job->quiesce_attempted = true;
    job->last_quiesce_ns   = now;
    if (driver.ops.quiesce(driver.context) != G2D_OK)
    {
        // Quarantine: keep the job, callbacks and all storage pinned. No unsafe reclamation on timeout.
        increment(&statistics.quiesce_failures);
        return;
    }
    release_device_storage(job);
    if (cancelled(job))
        finish(job, G2D_CANCELLED);
    else
    {
        increment(&statistics.fallbacks);
        // The pending operation never touched the CPU shadow. Replay only this operation, exactly once.
        execute_cpu(job);
    }
}

void poll_device(G2DFence *job)
{
    G2DStatus status = driver.ops.poll_fence(driver.context, job->ticket);
    if (status == G2D_PENDING)
    {
        if (g2d_platform_now() - job->device_started_ns >= G2D_DEVICE_TIMEOUT_NS) begin_recovery(job, G2D_TIMED_OUT);
        return;
    }
    if (status != G2D_OK)
    {
        begin_recovery(job, status);
        return;
    }
    const G2DCommand &command = job->commands[job->completed_commands];
    SurfaceEntry     *entry   = entry_for(job, command.dst);
    status = driver.ops.download(driver.context, entry->device_object, &job->download_rect, &job->staging);
    if (status != G2D_OK)
    {
        begin_recovery(job, status);
        return;
    }
    G2DRect staging_rect = {0, 0, job->staging.desc.width, job->staging.desc.height};
    status = g2d_blit(&command.dst->view, job->download_rect.x, job->download_rect.y, &job->staging, &staging_rect,
                      G2D_COPY_RGBA, 0);
    if (status != G2D_OK)
    {
        begin_recovery(job, status);
        return;
    }
    entry->uploaded_version = __atomic_add_fetch(&command.dst->content_version, 1ULL, __ATOMIC_RELEASE);
    discard_staging(job);
    command_completed(job, true);
}

void service_head(G2DFence *job)
{
    if (job->state == G2D_FENCE_DEVICE_PENDING)
    {
        poll_device(job);
        return;
    }
    if (job->state == G2D_FENCE_QUIESCING)
    {
        recover(job);
        return;
    }
    if (cancelled(job))
    {
        finish(job, G2D_CANCELLED);
        return;
    }
    for (uint32_t i = 0; i < job->dependency_count; ++i)
    {
        G2DStatus status = g2d_fence_poll(job->dependencies[i]);
        if (status == G2D_PENDING) return;
        if (status != G2D_OK)
        {
            finish(job, G2D_DEPENDENCY_FAILED);
            return;
        }
    }
    set_state(job, G2D_FENCE_RUNNING);
    const G2DCommand &command = job->commands[job->completed_commands];
    G2DOperation      op      = cpu_operation(command);
    G2DRegion         region  = g2d_clip_region(op);
    if (driver.enabled && (driver.capabilities & (1ULL << (command.type - 1))) && region.width > 0 && region.height > 0)
    {
        G2DStatus status = dispatch_device(job, command, region);
        if (status == G2D_PENDING) return;
        discard_staging(job);
        increment(&statistics.fallbacks);
        if (status == G2D_DEVICE_LOST)
        {
            driver.enabled = false;
            __atomic_store_n(&job->device_status, (int32_t)status, __ATOMIC_RELEASE);
        }
    }
    execute_cpu(job);
}
} // namespace

G2DStatus g2d_runtime_start()
{
    if (!g2d_platform_can_run()) return G2D_BAD_CONTEXT;
    uint32_t expected = 0;
    if (!__atomic_compare_exchange_n(&runtime_state, &expected, 1U, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
        return expected == 2 ? G2D_OK : G2D_BUSY;
    G2DStatus status = g2d_platform_start_worker();
    __atomic_store_n(&runtime_state, status == G2D_OK ? 2U : 0U, __ATOMIC_RELEASE);
    return status;
}

G2DStatus g2d_submit(const G2DCommand *commands, uint32_t count, G2DFence *const *dependencies,
                     uint32_t dependency_count, G2DFence **completion)
{
    if (!completion) return G2D_INVALID;
    *completion = nullptr;
    if (!g2d_platform_can_run()) return G2D_BAD_CONTEXT;
    if (!commands || !count || count > G2D_MAX_COMMANDS || dependency_count > G2D_MAX_DEPENDENCIES ||
        (dependency_count && !dependencies))
        return G2D_INVALID;
    G2DStatus status = g2d_runtime_start();
    if (status != G2D_OK) return status;
    G2DFence *job = (G2DFence *)malloc(sizeof(G2DFence));
    if (!job) return G2D_NO_MEMORY;
    memset(job, 0, sizeof(*job));
    job->references    = 1;
    job->status        = G2D_PENDING;
    job->command_count = count;
    job->commands      = (G2DCommand *)malloc(sizeof(G2DCommand) * count);
    job->surfaces      = (SurfaceEntry *)malloc(sizeof(SurfaceEntry) * count * 2);
    if (dependency_count) job->dependencies = (G2DFence **)malloc(sizeof(G2DFence *) * dependency_count);
    if (!job->commands || !job->surfaces || (dependency_count && !job->dependencies))
        status = G2D_NO_MEMORY;
    else
    {
        memcpy(job->commands, commands, sizeof(G2DCommand) * count);
        for (uint32_t i = 0; i < count && status == G2D_OK; ++i)
        {
            const G2DCommand &command = job->commands[i];
            if (command.struct_size < sizeof(G2DCommand) || !command.dst ||
                (command.type == G2D_OP_FILL ? command.src != nullptr : command.src == nullptr))
                status = G2D_INVALID;
            else
            {
                G2DOperation op = cpu_operation(command);
                status          = g2d_query_cpu(&op);
                if (status == G2D_OK)
                {
                    add_surface(job, command.dst);
                    add_surface(job, command.src);
                }
            }
        }
        for (uint32_t i = 0; i < dependency_count && status == G2D_OK; ++i)
        {
            if (!dependencies[i])
                status = G2D_INVALID;
            else
            {
                g2d_fence_retain(dependencies[i]);
                job->dependencies[job->dependency_count++] = dependencies[i];
            }
        }
    }
    if (status == G2D_OK)
    {
        g2d_state_lock();
        if (statistics.queued_batches >= G2D_MAX_QUEUED_BATCHES)
            status = G2D_BUSY;
        else if (next_sequence == (uint64_t)-1)
            status = G2D_DEVICE_LOST;
        else
        {
            uint32_t reserved = 0;
            while (reserved < job->surface_count && g2d_surface_reserve(job->surfaces[reserved].surface))
                ++reserved;
            if (reserved != job->surface_count)
            {
                while (reserved)
                    g2d_surface_unreserve(job->surfaces[--reserved].surface);
                status = G2D_BUSY;
            }
            else
            {
                job->sequence = ++next_sequence;
                g2d_fence_retain(job);
                if (queue_tail)
                    queue_tail->next = job;
                else
                    queue_head = job;
                queue_tail = job;
                __atomic_add_fetch(&statistics.queued_batches, 1U, __ATOMIC_RELAXED);
                increment(&statistics.submitted);
            }
        }
        g2d_state_unlock();
    }
    if (status != G2D_OK)
        g2d_fence_release(job);
    else
        *completion = job;
    return status;
}

void g2d_fence_retain(G2DFence *fence)
{
    if (fence) __atomic_add_fetch(&fence->references, 1U, __ATOMIC_RELAXED);
}

void g2d_fence_release(G2DFence *fence)
{
    if (fence && __atomic_sub_fetch(&fence->references, 1U, __ATOMIC_ACQ_REL) == 0)
    {
        release_job_storage(fence);
        free(fence);
    }
}

G2DStatus g2d_fence_poll(const G2DFence *fence)
{
    return fence ? (G2DStatus)__atomic_load_n(&fence->status, __ATOMIC_ACQUIRE) : G2D_INVALID;
}

G2DStatus g2d_fence_info(const G2DFence *fence, G2DFenceInfo *info)
{
    if (!fence || !info) return G2D_INVALID;
    // Observe terminal publication before its counters. A pending snapshot may advance while being read.
    info->status             = g2d_fence_poll(fence);
    info->sequence           = fence->sequence;
    info->command_count      = fence->command_count;
    info->state              = __atomic_load_n(&fence->state, __ATOMIC_ACQUIRE);
    info->completed_commands = __atomic_load_n(&fence->completed_commands, __ATOMIC_ACQUIRE);
    info->cpu_commands       = __atomic_load_n(&fence->cpu_commands, __ATOMIC_RELAXED);
    info->device_commands    = __atomic_load_n(&fence->device_commands, __ATOMIC_RELAXED);
    info->device_status      = __atomic_load_n(&fence->device_status, __ATOMIC_ACQUIRE);
    info->cancel_requested   = __atomic_load_n(&fence->cancel_requested, __ATOMIC_ACQUIRE);
    return G2D_OK;
}

G2DStatus g2d_fence_cancel(G2DFence *fence)
{
    if (!fence) return G2D_INVALID;
    G2DStatus status = g2d_fence_poll(fence);
    if (status != G2D_PENDING) return status;
    __atomic_store_n(&fence->cancel_requested, 1U, __ATOMIC_RELEASE);
    return G2D_OK;
}

G2DStatus g2d_service()
{
    if (!g2d_platform_can_run()) return G2D_BAD_CONTEXT;
    if (!enter_executor()) return G2D_BUSY;
    g2d_state_lock();
    G2DFence *job = queue_head;
    g2d_state_unlock();
    if (job) service_head(job);
    leave_executor();
    return job ? G2D_PENDING : G2D_OK;
}

G2DStatus g2d_fence_wait(G2DFence *fence, uint64_t timeout_ns)
{
    if (!fence) return G2D_INVALID;
    if (!timeout_ns) return g2d_fence_poll(fence);
    if (!g2d_platform_can_run()) return G2D_BAD_CONTEXT;
    uint64_t started = g2d_platform_now();
    for (;;)
    {
        G2DStatus status = g2d_fence_poll(fence);
        if (status != G2D_PENDING) return status;
        g2d_service();
        status = g2d_fence_poll(fence);
        if (status != G2D_PENDING) return status;
        uint64_t elapsed = g2d_platform_now() - started;
        if (elapsed >= timeout_ns) return G2D_TIMED_OUT;
        uint64_t remaining = timeout_ns - elapsed;
        g2d_platform_sleep(remaining < 1000000ULL ? remaining : 1000000ULL);
    }
}

G2DStatus g2d_cpu_wait_begin(G2DSurface *surface, uint32_t access, G2DSurfaceMap *map, uint64_t timeout_ns)
{
    if (!g2d_platform_can_run()) return G2D_BAD_CONTEXT;
    uint64_t started = g2d_platform_now();
    for (;;)
    {
        G2DStatus status = g2d_cpu_begin(surface, access, map);
        if (status != G2D_BUSY || !timeout_ns) return status;
        uint64_t elapsed = g2d_platform_now() - started;
        if (elapsed >= timeout_ns) return G2D_TIMED_OUT;
        g2d_service();
        uint64_t remaining = timeout_ns - elapsed;
        g2d_platform_sleep(remaining < 1000000ULL ? remaining : 1000000ULL);
    }
}

G2DStatus g2d_queue_stats(G2DQueueStats *stats)
{
    if (!stats) return G2D_INVALID;
#define READ_STAT(member) stats->member = __atomic_load_n(&statistics.member, __ATOMIC_RELAXED)
    READ_STAT(submitted);
    READ_STAT(completed);
    READ_STAT(cancelled);
    READ_STAT(dependency_failures);
    READ_STAT(cpu_commands);
    READ_STAT(device_commands);
    READ_STAT(fallbacks);
    READ_STAT(device_faults);
    READ_STAT(device_timeouts);
    READ_STAT(quiesce_failures);
    READ_STAT(queued_batches);
#undef READ_STAT
    return G2D_OK;
}

G2DStatus g2d_install_driver(const G2DDriverDesc &desc, const G2DDriverOps &ops, void *context)
{
    if (!enter_executor()) return G2D_BUSY;
    G2DStatus status = G2D_OK;
    if (driver.registered)
        status = G2D_BUSY;
    else if (next_device_generation == (uint64_t)-1)
        status = G2D_DEVICE_LOST;
    else
    {
        driver            = {};
        driver.registered = driver.enabled = true;
        driver.generation                  = ++next_device_generation;
        driver.capabilities                = desc.capabilities;
        driver.ops                         = ops;
        driver.context                     = context;
        uint32_t i                         = 0;
        for (; i + 1 < sizeof(driver.name) && desc.name[i]; ++i)
            driver.name[i] = desc.name[i];
        driver.name[i] = 0;
    }
    leave_executor();
    return status;
}

G2DStatus g2d_remove_driver(void *context)
{
    if (!enter_executor()) return G2D_BUSY;
    G2DStatus status = G2D_OK;
    if (!driver.registered || driver.context != context)
        status = G2D_INVALID;
    else
    {
        driver.enabled = false;
        if (driver.owner)
            status = G2D_BUSY;
        else
        {
            status = driver.ops.quiesce(driver.context);
            if (status == G2D_OK) driver = {};
        }
    }
    leave_executor();
    return status;
}
