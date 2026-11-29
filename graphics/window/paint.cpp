#include <graphics/window/paint.h>
#include <graphics/window/paint_batch.h>
#include <graphics/window_gpu.h>
#include <graphics/retained_image.h>
#include <errno.h>
#include <krlibc.h>
#include <cpu/lock.h>
#include <graphics/window/paint_controls.h>
#include <syscall/xapi_user.h>

// Private, unpublished sheets reuse the existing draw APIs. Only the owning
// thread may draw into a surface. The compositor sees pixels only at commit.
struct PaintState
{
    PaintState *next;
    uint64_t token, user_window;
    pcb_t owner;
    tcb_t thread;
    WINDOWLS *window;
    SHEET *source;
    uint64_t source_generation;
    SHEET target;
    WINDOWLS target_window;
    WINDOW_HANDLE target_handle;
    size_t capacity;
    unsigned references;
    bool active, preparing, retired, explicit_damage;
    int x1, y1, x2, y2;
    PaintControls *controls;
    uint64_t controls_generation, frame_controls_generation;
    bool manages_controls;
    PaintBatch *fill_batch;
};

static spin_t paint_lock = SPIN_INIT;
static PaintState *paint_states;
static uint64_t paint_sequence;

static bool caller_alive(tcb_t task)
{
    return task && task->parent_group && task->status != DEATH && task->status != OUT &&
           task->parent_group->status != DEATH && task->parent_group->status != OUT;
}

static void release_state(PaintState *state)
{
    if (!state) return;
    spin_lock(&paint_lock);
    bool destroy = --state->references == 0;
    spin_unlock(&paint_lock);
    if (destroy)
    {
        destroy_paint_controls(state->controls);
        paint_batch_destroy(state->fill_batch);
        free(state->target.buffer);
        free(state);
    }
}

void window_paint_note_control_change(SHEET *sheet)
{
    if (!sheet) return;
    spin_lock(&paint_lock);
    for (PaintState *state = paint_states; state; state = state->next)
        if (state->source == sheet) ++state->controls_generation;
    spin_unlock(&paint_lock);
}

bool window_paint_manages_controls(SHEET *sheet)
{
    bool managed = false;
    spin_lock(&paint_lock);
    for (PaintState *state = paint_states; state; state = state->next)
        if (state->source == sheet && state->manages_controls) { managed = true; break; }
    spin_unlock(&paint_lock);
    return managed;
}

bool window_paint_render_control(SHEET *sheet, int x, int y, int width, int height,
                                 void (*render)(SHEET *, void *), void *context)
{
    // Input dispatch owns the window lifetime lock. Render a complete widget
    // outside the sheet lock, then publish just its small rectangle. This also
    // keeps a cursor flush from observing half a native key/drag update.
    if (!sheet || x < 0 || y < 0 || width <= 0 || height <= 0 || width > (int)sheet->width ||
        height > (int)sheet->height || x > (int)sheet->width - width || y > (int)sheet->height - height)
        return false;
    if (window_gpu_materialize_sheet(sheet)) return false;
    SHEET target = {};
    target.width = width;
    target.height = height;
    target.buffer = malloc((size_t)width * height * sizeof(SHEET_BUFFER));
    if (!target.buffer) return false;
    lock_sheet_manager();
    for (int row = 0; row < height; ++row)
        memcpy((SHEET_BUFFER *)target.buffer + (size_t)row * width,
               (SHEET_BUFFER *)sheet->buffer + (size_t)(y + row) * sheet->width + x,
               (size_t)width * sizeof(SHEET_BUFFER));
    unlock_sheet_manager();
    render(&target, context);
    lock_sheet_manager();
    for (int row = 0; row < height; ++row)
        memcpy((SHEET_BUFFER *)sheet->buffer + (size_t)(y + row) * sheet->width + x,
               (SHEET_BUFFER *)target.buffer + (size_t)row * width, (size_t)width * sizeof(SHEET_BUFFER));
    sheet_manager_note_mutation();
    unlock_sheet_manager();
    free(target.buffer);
    return true;
}

bool window_paint_is_handle(uint64_t handle)
{
    return (handle & XPAINT_HANDLE_MASK) == XPAINT_HANDLE_TAG;
}

static PaintState *acquire_surface(uint64_t token)
{
    tcb_t task = get_current_task();
    if (!task) return NULL;
    PaintState *result = NULL;
    spin_lock(&paint_lock);
    for (PaintState *state = paint_states; state; state = state->next)
    {
        if (state->active && !state->retired && state->token == token && state->thread == task &&
            state->owner == task->parent_group)
        {
            state->references++;
            result = state;
            break;
        }
    }
    spin_unlock(&paint_lock);
    return result;
}

static bool surface_syscall(uint64_t number)
{
    switch (number)
    {
    case XAPI_GET_WIN_SZIE:
    case XAPI_DRAW_POINT: case XAPI_DRAW_LINE: case XAPI_DRAW_RECT: case XAPI_DRAW_RECT_FILL:
    case XAPI_DRAW_TEXT: case XAPI_DRAW_TEXT_L: case XAPI_DRAW_TEXT_SW:
    case XAPI_DRAW_BMP: case XAPI_DRAW_PNG: case XAPI_DRAW_PICTURE: case XAPI_DRAW_SVG: case XAPI_DRAW_FA:
    case XAPI_READBUFFER: case XAPI_WRITEBUFFER: case XAPI_READBUFFERA: case XAPI_WRITEBUFFERA:
    case XAPI_REFRESH_WINDOW: case XAPI_REFRESH_PART_WINDOW: return true;
    default: return false;
    }
}

WindowPaintCall::WindowPaintCall(uint64_t number, uint64_t handle) : state(NULL), valid(true)
{
    if (!window_paint_is_handle(handle)) return;
    if (surface_syscall(number)) state = acquire_surface(handle);
    valid = state != NULL;
}

WindowPaintCall::~WindowPaintCall()
{
    release_state((PaintState *)state);
}

static G2DSurfaceView paint_view(PaintState *state)
{
    G2DSurfaceView view{};
    g2d_view_init_packed(&view, state->target.buffer, state->target.width, state->target.height,
                         G2D_RGBA8888, G2D_ACCESS_READ_WRITE);
    return view;
}

WINDOW_HANDLE *window_paint_resolve(uint64_t handle)
{
    // The graphics syscall guard pins the state until the entire draw returns,
    // including image decoding and text rendering outside all metadata locks.
    PaintState *state = acquire_surface(handle);
    if (!state) return NULL;
    const bool ready = paint_batch_flush(state->fill_batch, paint_view(state));
    WINDOW_HANDLE *result = ready ? &state->target_handle : nullptr;
    release_state(state);
    return result;
}

WINDOW_HANDLE *window_paint_resolve_deferred(uint64_t handle)
{
    PaintState *state = acquire_surface(handle);
    if (!state) return NULL;
    WINDOW_HANDLE *result = paint_batch_failed(state->fill_batch) ? nullptr : &state->target_handle;
    release_state(state);
    return result;
}

static PaintState *acquire_target(const SHEET *sheet)
{
    PaintState *state = nullptr;
    tcb_t task = get_current_task();
    spin_lock(&paint_lock);
    for (PaintState *entry = paint_states; entry; entry = entry->next)
        if (&entry->target == sheet && entry->active && !entry->retired && entry->thread == task)
        {
            state = entry;
            ++state->references;
            break;
        }
    spin_unlock(&paint_lock);
    return state;
}

bool window_paint_fills(WINDOW_HANDLE *handle, const G2DRect *rects, uint32_t count, G2DColor color)
{
    if (!handle || !handle->is_paint_surface) return false;
    PaintState *state = acquire_target(handle->WindowNodePtr->w_sheet);
    if (!state) return false;
    bool recorded = paint_batch_fills(&state->fill_batch, paint_view(state), rects, count, color);
    release_state(state);
    return recorded;
}

bool window_paint_image(SHEET *sheet, int32_t x, int32_t y, const G2DSurfaceView &source,
                        const G2DRect &rect, uint32_t type, uint32_t mode)
{
    PaintState *state = acquire_target(sheet);
    if (!state) return false;
    bool recorded = paint_batch_image(&state->fill_batch, paint_view(state), x, y, source, rect, type, mode);
    release_state(state);
    return recorded;
}

bool window_paint_flush(WINDOW_HANDLE *handle)
{
    if (!handle || !handle->is_paint_surface) return true;
    PaintState *state = acquire_target(handle->WindowNodePtr->w_sheet);
    if (!state) return false;
    const bool ready = paint_batch_flush(state->fill_batch, paint_view(state));
    release_state(state);
    return ready;
}

bool window_paint_refresh(WINDOW_HANDLE *handle, int x1, int y1, int x2, int y2)
{
    if (!handle || !handle->is_paint_surface) return false;
    spin_lock(&paint_lock);
    for (PaintState *state = paint_states; state; state = state->next)
    {
        if (&state->target_handle != handle) continue;
        if (!state->explicit_damage)
        {
            state->x1 = x1; state->y1 = y1; state->x2 = x2; state->y2 = y2;
            state->explicit_damage = true;
        }
        else
        {
            if (x1 < state->x1) state->x1 = x1;
            if (y1 < state->y1) state->y1 = y1;
            if (x2 > state->x2) state->x2 = x2;
            if (y2 > state->y2) state->y2 = y2;
        }
        break;
    }
    spin_unlock(&paint_lock);
    return true;
}

// Called under the window lifetime lock. Never dereference an untrusted handle.
static WINDOWLS *owned_window(uint64_t handle, pcb_t owner)
{
    if (!handle || !xwmii) return NULL;
    for (WINDOWLS *window = xwmii->start; window; window = window->next)
        if (window->ime_user_handle == handle && window->w_task && window->w_task->parent_group == owner)
            return window;
    return NULL;
}

static void snapshot_paint_frame(void *destination, const void *source, uint32_t sheet_width, uint32_t sheet_height,
                                  uint32_t left, uint32_t top, uint32_t width, uint32_t height)
{
    // Skip the overlap owned by the retained GPU image. The CPU backing
    // supplies the frame and any newly exposed client pixels after resize.
    auto       *out    = static_cast<uint8_t *>(destination);
    const auto *in     = static_cast<const uint8_t *>(source);
    const size_t pitch = size_t(sheet_width) * sizeof(SHEET_BUFFER);
    const size_t right = size_t(left + width) * sizeof(SHEET_BUFFER);
    const size_t side  = size_t(left) * sizeof(SHEET_BUFFER);
    if (top) memcpy(out, in, size_t(top) * pitch);
    if (side || right < pitch)
        for (uint32_t y = top; y < top + height; ++y)
        {
            const size_t offset = size_t(y) * pitch;
            if (side) memcpy(out + offset, in + offset, side);
            if (right < pitch) memcpy(out + offset + right, in + offset + right, pitch - right);
        }
    const size_t bottom = size_t(top + height) * pitch;
    if (top + height < sheet_height)
        memcpy(out + bottom, in + bottom, size_t(sheet_height - top - height) * pitch);
}

static int64_t begin_paint(uint64_t handle, uint64_t width, uint64_t height)
{
    tcb_t task = get_current_task();
    if (!handle || !caller_alive(task) || !sht_img || !width || !height || width > 16384 || height > 16384)
        return -EINVAL;
    PaintState *state = NULL;
    spin_lock(&paint_lock);
    for (PaintState *entry = paint_states; entry; entry = entry->next)
    {
        if (entry->owner != task->parent_group || entry->user_window != handle) continue;
        if (entry->active || entry->preparing)
        {
            spin_unlock(&paint_lock);
            return -EBUSY;
        }
        state = entry;
        state->references++;
        state->preparing = true;
        break;
    }
    spin_unlock(&paint_lock);

    if (!state)
    {
        state = (PaintState *)calloc(1, sizeof(PaintState));
        if (!state) return -ENOMEM;
        state->references = 1; // Current call; the registry adds its own reference.
        state->owner = task->parent_group;
        state->user_window = handle;
        state->preparing = true;
        window_lifetime_lock();
        WINDOWLS *window = owned_window(handle, state->owner);
        spin_lock(&paint_lock);
        bool duplicate = false;
        for (PaintState *entry = paint_states; entry; entry = entry->next)
            if (entry->owner == state->owner && entry->user_window == handle) duplicate = true;
        bool publish = window && caller_alive(task) && !duplicate;
        if (publish)
        {
            state->window = window;
            state->references++;
            state->next = paint_states;
            paint_states = state;
        }
        spin_unlock(&paint_lock);
        window_lifetime_unlock();
        if (!publish)
        {
            release_state(state);
            return duplicate ? -EBUSY : -EBADF;
        }
    }

    // Measure, allocate with all metadata locks released, then validate again.
    int64_t result = -EAGAIN;
    uint32_t sheet_width = 0, sheet_height = 0;
    window_lifetime_lock();
    WINDOWLS *window = owned_window(handle, task->parent_group);
    if (window == state->window && window->width == width && window->height == height && window->w_sheet)
    {
        sheet_width = window->w_sheet->width;
        sheet_height = window->w_sheet->height;
    }
    window_lifetime_unlock();
    size_t bytes = (size_t)sheet_width * sheet_height * sizeof(SHEET_BUFFER);
    if (bytes && sheet_width <= 16432 && sheet_height <= 16432)
    {
        if (bytes > state->capacity)
        {
            void *buffer = malloc(bytes);
            if (!buffer) result = -ENOMEM;
            else
            {
                free(state->target.buffer);
                state->target.buffer = buffer;
                state->capacity = bytes;
            }
        }
        if (state->capacity >= bytes)
        {
            bool retained_client = false;
            G2DRect retained_overlap{};
            window_lifetime_lock();
            window = owned_window(handle, task->parent_group);
            spin_lock(&paint_lock);
            bool usable = !state->retired && caller_alive(task);
            spin_unlock(&paint_lock);
            if (usable && window == state->window && window->w_sheet && window->width == width &&
                window->height == height && window->w_sheet->width == sheet_width &&
                window->w_sheet->height == sheet_height)
            {
                WindowGpuLayer layer{};
                lock_sheet_manager();
                window_gpu_snapshot_locked(window->w_sheet, &layer);
                unlock_sheet_manager();
                if (layer.image)
                {
                    G2DSurface *seed = gfx_retained_image_surface(layer.image);
                    G2DSurfaceDesc desc{};
                    const int left = (window->type == XWIN_NORMAL) ? 12 : 0;
                    const int top = (window->type == XWIN_NORMAL) ? 27 : 0;
                    if (layer.preserve_alpha && layer.x == left && layer.y == top &&
                        layer.source.width <= width && layer.source.height <= height &&
                        g2d_surface_describe(seed, &desc) == G2D_OK)
                    {
                        retained_overlap = {left, top, layer.source.width, layer.source.height};
                        const bool same_frame = layer.source.x == left && layer.source.y == top &&
                            layer.source.width == width && layer.source.height == height &&
                            desc.width == sheet_width && desc.height == sheet_height;
                        retained_client = same_frame ? paint_batch_seed(&state->fill_batch, seed, layer.source)
                            : paint_batch_seed_resized(&state->fill_batch, seed, layer.source, retained_overlap);
                    }
                    if (!retained_client && window_gpu_materialize(window)) usable = false;
                }
                window_gpu_release_layer(&layer);
            }
            if (usable && window == state->window && window->width == width && window->height == height &&
                window->w_sheet && window->w_sheet->width == sheet_width && window->w_sheet->height == sheet_height)
            {
                lock_sheet_manager();
                state->source = window->w_sheet;
                state->source_generation = state->source->buffer_generation;
                if (retained_client)
                    snapshot_paint_frame(state->target.buffer, state->source->buffer, sheet_width, sheet_height,
                                         retained_overlap.x, retained_overlap.y,
                                         retained_overlap.width, retained_overlap.height);
                else
                    memcpy(state->target.buffer, state->source->buffer, bytes);
                state->target.width = sheet_width;
                state->target.height = sheet_height;
                unlock_sheet_manager();
                memset(&state->target_window, 0, sizeof(state->target_window));
                state->target_window.w_sheet = &state->target;
                state->target_window.width = width;
                state->target_window.height = height;
                state->target_window.type = window->type;
                state->target_window.w_task = task;
                memset(&state->target_handle, 0, sizeof(state->target_handle));
                state->target_handle.WindowNodePtr = &state->target_window;
                state->target_handle.is_paint_surface = true;
                spin_lock(&paint_lock);
                if (!state->retired && caller_alive(task))
                {
                    state->thread = task;
                    state->token = XPAINT_HANDLE_TAG | (++paint_sequence & ~XPAINT_HANDLE_MASK);
                    state->explicit_damage = false;
                    state->frame_controls_generation = state->controls_generation;
                    state->active = true;
                    result = (int64_t)state->token;
                }
                spin_unlock(&paint_lock);
            }
            window_lifetime_unlock();
        }
    }
    if (result < 0) paint_batch_discard(state->fill_batch);
    spin_lock(&paint_lock);
    state->preparing = false;
    spin_unlock(&paint_lock);
    release_state(state);
    return result;
}

static int64_t finish_paint(uint64_t handle, uint64_t token, bool commit)
{
    PaintState *state = acquire_surface(token);
    if (!state) return -EBADF;
    if (state->user_window != handle)
    {
        release_state(state);
        return -EBADF;
    }
    int64_t result = commit ? -EAGAIN : 0;
    int bx = 0, by = 0, x1 = 0, y1 = 0, x2 = 0, y2 = 0;
    GfxRetainedImage *image = nullptr, *retired_image = nullptr;
    if (commit)
    {
        WINDOW_HANDLE *drawing = &state->target_handle;
        x1 = state->explicit_damage ? state->x1 : drawing->dirty_x1;
        y1 = state->explicit_damage ? state->y1 : drawing->dirty_y1;
        x2 = state->explicit_damage ? state->x2 : drawing->dirty_x2;
        y2 = state->explicit_damage ? state->y2 : drawing->dirty_y2;
        const int left = (state->target_window.type == XWIN_NORMAL) ? 12 : 0;
        const int top = (state->target_window.type == XWIN_NORMAL) ? 27 : 0;
        const int right = left + int(state->target_window.width);
        const int bottom = top + int(state->target_window.height);
        if (x1 < left) x1 = left;
        if (y1 < top) y1 = top;
        if (x2 > right) x2 = right;
        if (y2 > bottom) y2 = bottom;
        bool ready = true;
        // A partial device publication inherits the old immutable image and
        // clips every recorded write to exactly the selected damage. Private
        // drawing outside that rectangle must remain unpublished.
        if (!state->controls && x1 < x2 && y1 < y2)
        {
            G2DSurface *completed = nullptr;
            const bool    full      = x1 == left && y1 == top && x2 == right && y2 == bottom;
            const G2DRect publication{x1, y1, uint32_t(x2 - x1), uint32_t(y2 - y1)};
            if (paint_batch_complete_device(state->fill_batch, paint_view(state), &completed,
                                            full ? nullptr : &publication) == G2D_OK)
            {
                ready = gfx_retained_image_from_surface(completed, &image) == G2D_OK;
                g2d_surface_release(completed);
                if (!ready) result = -ENOMEM;
            }
        }
        // No metadata lock or window gate spans a fence, snapshot allocation,
        // readback or replay. A lost GPU seed fails closed instead of exposing
        // the stale CPU sheet as a supposedly successful new frame.
        if (ready && !image && !paint_batch_flush(state->fill_batch, paint_view(state)))
        {
            ready = false;
            result = -EIO;
        }
        window_lifetime_lock();
        WINDOWLS *window = owned_window(handle, state->owner);
        spin_lock(&paint_lock);
        bool controls_current = !state->retired && state->controls_generation == state->frame_controls_generation;
        spin_unlock(&paint_lock);
        if (ready && window == state->window && window->w_sheet == state->source && controls_current)
        {
            uint64_t expected_generation = state->source_generation;
            lock_sheet_manager();
            const bool current = window->w_sheet->buffer_generation == expected_generation;
            unlock_sheet_manager();
            if (!image && current)
            {
                // A partial CPU commit must preserve the previous image's
                // untouched client pixels before retiring its GPU layer. The
                // private target may contain drawing outside explicit damage.
                if (window_gpu_materialize(window))
                {
                    ready = false;
                    result = -EIO;
                }
                else expected_generation = window->w_sheet->buffer_generation;
            }
            lock_sheet_manager();
            SHEET *source = window->w_sheet;
            if (ready && source->buffer_generation == expected_generation && source->width == state->target.width &&
                source->height == state->target.height)
            {
                if (image)
                {
                    const WindowGpuLayer layer{image, {left, top, uint32_t(right - left), uint32_t(bottom - top)},
                                                left, top, true};
                    if (window_gpu_publish_paint_locked(source, layer, &retired_image)) result = 0;
                }
                else
                {
                    // Retire a previous native image together with the CPU
                    // pixels. An older retained scene keeps its own image pin.
                    if (x1 < x2 && y1 < y2)
                    {
                        retired_image = window_gpu_detach_locked(source);
                        if (retired_image) ++source->buffer_generation;
                    }
                    for (int y = y1; y < y2 && x1 < x2; y++)
                    {
                        size_t offset = (size_t)y * source->width + x1;
                        memcpy((SHEET_BUFFER *)source->buffer + offset, (SHEET_BUFFER *)state->target.buffer + offset,
                               (size_t)(x2 - x1) * sizeof(SHEET_BUFFER));
                    }
                    if (x1 < x2 && y1 < y2) sheet_manager_note_mutation();
                    result = 0;
                }
                bx = source->bx; by = source->by;
            }
            unlock_sheet_manager();
            if (result == 0 && state->controls)
            {
                publish_paint_controls(state->source, state->controls);
                spin_lock(&paint_lock);
                state->manages_controls = true;
                spin_unlock(&paint_lock);
                // A removed/moved dropdown retires its popup after publication,
                // outside the sheet/paint metadata locks. Identical layouts keep it open.
                reconcile_dropdown_popup();
            }
        }
        window_lifetime_unlock();
    }
    gfx_retained_image_release(retired_image);
    gfx_retained_image_release(image);
    paint_batch_discard(state->fill_batch);
    spin_lock(&paint_lock);
    PaintControls *retired_controls = state->controls;
    state->controls = NULL;
    state->active = false;
    spin_unlock(&paint_lock);
    destroy_paint_controls(retired_controls);
    if (result == 0 && commit && x1 < x2 && y1 < y2)
        refresh_part_sheet(sht_img, bx + x1, by + y1, bx + x2, by + y2);
    release_state(state);
    return result;
}

static int64_t set_paint_controls(uint64_t handle, uint64_t token, uint64_t address)
{
    PaintState *state = acquire_surface(token);
    if (!state) return -EBADF;
    if (!paint_batch_flush(state->fill_batch, paint_view(state)))
    {
        release_state(state);
        return -EIO;
    }
    int64_t result = -EINVAL;
    XPaintControls request = {};
    XPaintControl *items = NULL;
    PaintControls *prepared = NULL;
    page_directory_t *pagedir = xapi_current_pagedir();
    if (state->user_window != handle) result = -EBADF;
    else if (state->controls) result = -EBUSY;
    else if (!copy_from_user_pagedir(pagedir, &request, (void *)address, sizeof(request))) result = -EFAULT;
    else if (request.size == sizeof(request) && request.version == XPAINT_CONTROLS_VERSION &&
             !request.reserved && request.count <= XPAINT_MAX_CONTROLS)
    {
        size_t bytes = (size_t)request.count * sizeof(XPaintControl);
        items = bytes ? (XPaintControl *)malloc(bytes) : NULL;
        if (bytes && !items) result = -ENOMEM;
        else if (bytes && !copy_from_user_pagedir(pagedir, items, (void *)request.items, bytes)) result = -EFAULT;
        else
        {
            result = -EAGAIN;
            window_lifetime_lock();
            WINDOWLS *window = owned_window(handle, state->owner);
            spin_lock(&paint_lock);
            bool current = !state->retired && state->controls_generation == state->frame_controls_generation;
            spin_unlock(&paint_lock);
            if (window == state->window && window->w_sheet == state->source && current &&
                window->width == state->target_window.width && window->height == state->target_window.height &&
                window->w_sheet->buffer_generation == state->source_generation)
                result = prepare_paint_controls(window, &state->target, items, request.count, &prepared);
            window_lifetime_unlock();
            if (result == 0 && !render_paint_controls(prepared, items, request.count)) result = -ENOMEM;
            if (result == 0 && bytes && !copy_to_user_pagedir(pagedir, (void *)request.items, items, bytes))
                result = -EFAULT;
            if (result == 0)
            {
                state->controls = prepared;
                prepared = NULL;
                // Native drawing helpers do not mark a WINDOW_HANDLE dirty.
                // A caller may still select a smaller explicit damage region,
                // exactly as it can after ordinary surface drawing operations.
                WINDOW_HANDLE &drawing = state->target_handle;
                drawing.dirty = true;
                drawing.dirty_x1 = (state->target_window.type == XWIN_NORMAL) ? 12 : 0;
                drawing.dirty_y1 = (state->target_window.type == XWIN_NORMAL) ? 27 : 0;
                drawing.dirty_x2 = drawing.dirty_x1 + state->target_window.width;
                drawing.dirty_y2 = drawing.dirty_y1 + state->target_window.height;
            }
        }
    }
    destroy_paint_controls(prepared);
    free(items);
    release_state(state);
    return result;
}

int64_t window_paint_control(uint64_t operation, uint64_t handle, uint64_t first, uint64_t second)
{
    if (operation == XPAINT_BEGIN) return begin_paint(handle, first, second);
    if (operation == XPAINT_CONTROLS) return set_paint_controls(handle, first, second);
    if (operation == XPAINT_COMMIT || operation == XPAINT_CANCEL)
        return finish_paint(handle, first, operation == XPAINT_COMMIT);
    return -EINVAL;
}

static void forget_states(WINDOWLS *window, pcb_t process)
{
    PaintState *removed = NULL;
    spin_lock(&paint_lock);
    PaintState **link = &paint_states;
    while (*link)
    {
        PaintState *state = *link;
        if ((window && state->window == window) || (process && state->owner == process))
        {
            *link = state->next;
            state->retired = true;
            state->next = removed;
            removed = state;
        }
        else link = &state->next;
    }
    spin_unlock(&paint_lock);
    while (removed)
    {
        PaintState *state = removed;
        removed = state->next;
        release_state(state); // Outstanding draw calls retain their own references.
    }
}

void window_paint_forget_window(WINDOWLS *window)
{
    if (window) unregister_dropdowns(window->w_sheet);
    forget_states(window, NULL);
}
void window_paint_process_exit(pcb_t process) { forget_states(NULL, process); }
