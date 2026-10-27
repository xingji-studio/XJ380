#include <graphics/window/paint.h>
#include <errno.h>
#include <krlibc.h>
#include <cpu/lock.h>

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
        free(state->target.buffer);
        free(state);
    }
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

WINDOW_HANDLE *window_paint_resolve(uint64_t handle)
{
    // The graphics syscall guard pins the state until the entire draw returns,
    // including image decoding and text rendering outside all metadata locks.
    PaintState *state = acquire_surface(handle);
    if (!state) return NULL;
    WINDOW_HANDLE *result = &state->target_handle;
    release_state(state);
    return result;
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
            window_lifetime_lock();
            window = owned_window(handle, task->parent_group);
            spin_lock(&paint_lock);
            bool usable = !state->retired && caller_alive(task);
            spin_unlock(&paint_lock);
            if (usable && window == state->window && window->width == width && window->height == height &&
                window->w_sheet && window->w_sheet->width == sheet_width && window->w_sheet->height == sheet_height)
            {
                lock_sheet_manager();
                state->source = window->w_sheet;
                state->source_generation = state->source->buffer_generation;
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
                    state->active = true;
                    result = (int64_t)state->token;
                }
                spin_unlock(&paint_lock);
            }
            window_lifetime_unlock();
        }
    }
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
    if (commit)
    {
        window_lifetime_lock();
        WINDOWLS *window = owned_window(handle, state->owner);
        if (window == state->window && window->w_sheet == state->source)
        {
            lock_sheet_manager();
            SHEET *source = window->w_sheet;
            if (source->buffer_generation == state->source_generation && source->width == state->target.width &&
                source->height == state->target.height)
            {
                WINDOW_HANDLE *drawing = &state->target_handle;
                x1 = state->explicit_damage ? state->x1 : drawing->dirty_x1;
                y1 = state->explicit_damage ? state->y1 : drawing->dirty_y1;
                x2 = state->explicit_damage ? state->x2 : drawing->dirty_x2;
                y2 = state->explicit_damage ? state->y2 : drawing->dirty_y2;
                int left = window->type == XWIN_NORMAL ? 12 : 0;
                int top = window->type == XWIN_NORMAL ? 27 : 0;
                int right = left + (int)window->width, bottom = top + (int)window->height;
                if (x1 < left) x1 = left;
                if (y1 < top) y1 = top;
                if (x2 > right) x2 = right;
                if (y2 > bottom) y2 = bottom;
                // Pixel copy is the publication boundary, just like compositor
                // snapshot capture. No rendering, allocation or VFS under this lock.
                for (int y = y1; y < y2 && x1 < x2; y++)
                {
                    size_t offset = (size_t)y * source->width + x1;
                    memcpy((SHEET_BUFFER *)source->buffer + offset, (SHEET_BUFFER *)state->target.buffer + offset,
                           (size_t)(x2 - x1) * sizeof(SHEET_BUFFER));
                }
                bx = source->bx; by = source->by;
                if (x1 < x2 && y1 < y2) sheet_manager_note_mutation();
                result = 0;
            }
            unlock_sheet_manager();
        }
        window_lifetime_unlock();
    }
    spin_lock(&paint_lock);
    state->active = false;
    spin_unlock(&paint_lock);
    if (result == 0 && commit && x1 < x2 && y1 < y2)
        refresh_part_sheet(sht_img, bx + x1, by + y1, bx + x2, by + y2);
    release_state(state);
    return result;
}

int64_t window_paint_control(uint64_t operation, uint64_t handle, uint64_t first, uint64_t second)
{
    if (operation == XPAINT_BEGIN) return begin_paint(handle, first, second);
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

void window_paint_forget_window(WINDOWLS *window) { forget_states(window, NULL); }
void window_paint_process_exit(pcb_t process) { forget_states(NULL, process); }
