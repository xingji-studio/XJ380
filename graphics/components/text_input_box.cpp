#include <ime_utf8.h>
#include <graphics/components/text_input_box.h>
#include <global_color.h>
#include <krlibc.h>
#include <proto.hpp>
#include <syscall/pxapi.h>
#include <ttf.h>

static text_input_box_regt_p first_text_input_box;
static text_input_box_regt_p active_text_input_box;
static uint64_t next_text_input_box_id = 1;

static text_input_box_regt_p find_text_input_box_by_id(uint64_t id)
{
    text_input_box_regt_p front_p = first_text_input_box;
    while (front_p != NULL)
    {
        if (front_p->id == id) return front_p;
        front_p = front_p->next;
    }
    return NULL;
}

static size_t next_text_input_box_character(text_input_box_regt_p box, size_t position)
{
    if (position >= box->length) return box->length;
    size_t count = ime_utf8_scalar_bytes(box->text + position, box->length - position);
    return position + (count ? count : 1);
}

static uint64_t text_input_box_span_width(text_input_box_regt_p box, size_t start, size_t end)
{
    if (start == end) return 0;
    char text[TEXT_INPUT_BOX_MAX + 1];
    memcpy(text, box->text + start, end - start);
    text[end - start] = '\0';
    return calc_ttf_length(text, 10);
}

static int layout_text_input_box(text_input_box_regt_p box, char *visible_text)
{
    uint16_t positions[TEXT_INPUT_BOX_MAX + 1] = {};
    size_t   count = 0, cursor_index = 0, start_index = 0;
    for (size_t position = 0; position < box->length;)
    {
        position = next_text_input_box_character(box, position);
        positions[++count] = (uint16_t)position;
        if (position == box->cursor) cursor_index = count;
        if (position == box->view_start) start_index = count;
    }
    if (start_index > cursor_index) start_index = cursor_index;

    // Keep the caret visible and clip text only at complete UTF-8 characters.
    uint64_t available = (uint64_t)(box->x2 - box->x1 - 11);
    while (start_index > 0 && text_input_box_span_width(box, positions[start_index - 1], box->length) <= available)
    {
        --start_index;
    }
    size_t   low = start_index, high = cursor_index;
    while (low < high)
    {
        size_t middle = (low + high) / 2;
        if (text_input_box_span_width(box, positions[middle], box->cursor) > available)
            low = middle + 1;
        else
            high = middle;
    }
    box->view_start = positions[low];

    low = cursor_index;
    high = count;
    while (low < high)
    {
        size_t middle = (low + high + 1) / 2;
        if (text_input_box_span_width(box, box->view_start, positions[middle]) > available)
            high = middle - 1;
        else
            low = middle;
    }
    size_t visible_length = positions[low] - box->view_start;
    memcpy(visible_text, box->text + box->view_start, visible_length);
    visible_text[visible_length] = '\0';
    box->cursor_x = box->x1 + 6 + (int)text_input_box_span_width(box, box->view_start, box->cursor);
    return box->cursor_x;
}

static void redraw_text_input_box(text_input_box_regt_p box, bool refresh)
{
    if (box == NULL || box->obj_sheet == NULL) return;

    char visible_text[TEXT_INPUT_BOX_MAX + 1];
    int  cursor_x = layout_text_input_box(box, visible_text);

    SHEET_BUFFER border = BGRAY;
    if (box == active_text_input_box) border = WIN_BLUE;
    draw_rect(sht_img, box->obj_sheet, box->x1, box->y1, box->x2, box->y2, WHITE);
    draw_line(sht_img, box->obj_sheet, box->x1, box->y1, box->x2, box->y1, border);
    draw_line(sht_img, box->obj_sheet, box->x1, box->y2, box->x2, box->y2, border);
    draw_line(sht_img, box->obj_sheet, box->x1, box->y1, box->x1, box->y2, border);
    draw_line(sht_img, box->obj_sheet, box->x2, box->y1, box->x2, box->y2, border);

    if (visible_text[0] != '\0')
    {
        uint32_t ignored_width = 0;
        print_box_ttfl_deferred(sht_img, box->obj_sheet, visible_text, BLACK, box->x1 + 6, box->y1 + 2, 10,
                                &ignored_width);
    }

    if (box == active_text_input_box)
    {
        draw_line(sht_img, box->obj_sheet, cursor_x, box->y1 + 4, cursor_x, box->y2 - 4, WIN_BLUE);
    }

    if (refresh)
    {
        refresh_part_sheet(sht_img, getBX(sht_img, box->obj_sheet) + box->x1,
                           getBY(sht_img, box->obj_sheet) + box->y1,
                           getBX(sht_img, box->obj_sheet) + box->x2 + 1,
                           getBY(sht_img, box->obj_sheet) + box->y2 + 1);
    }
}

static uint32_t normalize_text_input_box_width(uint32_t width)
{
    if (width == 0) width = TEXT_INPUT_BOX_DEFAULT_WIDTH;
    if (width < TEXT_INPUT_BOX_MIN_WIDTH) width = TEXT_INPUT_BOX_MIN_WIDTH;
    return width;
}

static void set_text_input_box_text(text_input_box_regt_p box, const char *text)
{
    if (box == NULL) return;
    memset(box->text, 0, sizeof(box->text));
    box->length     = 0;
    box->cursor     = 0;
    box->view_start = 0;
    if (text == NULL) return;

    size_t input_length = strlen(text);
    while (box->length < input_length)
    {
        size_t count = ime_utf8_scalar_bytes(text + box->length, input_length - box->length);
        if (count == 0 || count > TEXT_INPUT_BOX_MAX - box->length) break;
        memcpy(box->text + box->length, text + box->length, count);
        box->length += count;
    }
    box->text[box->length] = '\0';
    box->cursor           = box->length;
}

uint64_t register_text_input_box_components(SHEET *sheet, int x, int y)
{
    return register_text_input_box_components(sheet, x, y, TEXT_INPUT_BOX_DEFAULT_WIDTH);
}

uint64_t register_text_input_box_components(SHEET *sheet, int x, int y, uint32_t width)
{
    return register_text_input_box_components(sheet, x, y, width, NULL);
}

uint64_t register_text_input_box_components(SHEET *sheet, int x, int y, uint32_t width, const char *text)
{
    if (sheet == NULL) return 0;

    width = normalize_text_input_box_width(width);

    text_input_box_regt_p new_box = (text_input_box_regt_p)malloc(sizeof(text_input_box_regt));
    if (new_box == NULL) return 0;
    memset(new_box, 0, sizeof(text_input_box_regt));

    new_box->obj_sheet = sheet;
    new_box->x1        = x;
    new_box->y1        = y;
    new_box->x2        = x + (int)width;
    new_box->y2        = y + TEXT_INPUT_BOX_HEIGHT;
    new_box->id        = next_text_input_box_id++;
    if (next_text_input_box_id == 0) next_text_input_box_id = 1;
    set_text_input_box_text(new_box, text);

    text_input_box_regt_p front_p = first_text_input_box;
    if (front_p != NULL)
    {
        while (front_p->next != NULL) front_p = front_p->next;
        front_p->next = new_box;
        new_box->prev = front_p;
    }
    else
    {
        first_text_input_box = new_box;
    }

    text_input_box_regt_p old_active = active_text_input_box;
    active_text_input_box = new_box;
    if (old_active != NULL) redraw_text_input_box(old_active, old_active->obj_sheet != sheet);
    redraw_text_input_box(new_box, false);
    return new_box->id;
}

static void unlink_text_input_box(text_input_box_regt_p box)
{
    if (box == NULL) return;
    if (box == active_text_input_box) active_text_input_box = NULL;
    if (box->prev != NULL)
        box->prev->next = box->next;
    else
        first_text_input_box = box->next;
    if (box->next != NULL) box->next->prev = box->prev;
}

void unregister_text_input_box_components(SHEET *sheet)
{
    text_input_box_regt_p front_p = first_text_input_box;
    while (front_p != NULL)
    {
        text_input_box_regt_p next = front_p->next;
        if (front_p->obj_sheet == sheet)
        {
            unlink_text_input_box(front_p);
            free(front_p);
        }
        front_p = next;
    }
}

bool unregister_text_input_box_component(uint64_t id)
{
    text_input_box_regt_p box = find_text_input_box_by_id(id);
    if (box == NULL) return false;
    unlink_text_input_box(box);
    free(box);
    return true;
}

void redraw_text_input_box_components(SHEET *sheet)
{
    if (sheet == NULL) return;
    text_input_box_regt_p box = first_text_input_box;
    while (box != NULL)
    {
        if (box->obj_sheet == sheet) redraw_text_input_box(box, false);
        box = box->next;
    }
}

bool get_text_input_box_text(uint64_t id, char *buffer, size_t buffer_size)
{
    if (buffer == NULL || buffer_size == 0) return false;

    text_input_box_regt_p box = find_text_input_box_by_id(id);
    if (box == NULL) return false;

    size_t copy_len = box->length;
    if (copy_len >= buffer_size) copy_len = buffer_size - 1;
    memcpy(buffer, box->text, copy_len);
    buffer[copy_len] = '\0';
    return true;
}

void process_text_input_box_click_event(SHEET *current_sht, int x, int y)
{
    text_input_box_regt_p front_p = first_text_input_box;
    text_input_box_regt_p old_active = active_text_input_box;
    active_text_input_box = NULL;

    while (front_p != NULL)
    {
        if (front_p->obj_sheet == current_sht && x >= front_p->x1 && x <= front_p->x2 &&
            y >= front_p->y1 && y <= front_p->y2)
        {
            active_text_input_box = front_p;
            break;
        }
        front_p = front_p->next;
    }

    if (old_active != active_text_input_box)
    {
        redraw_text_input_box(old_active, true);
        redraw_text_input_box(active_text_input_box, true);
    }
}

bool process_text_input_box_key_event(SHEET *current_sht, uint64_t msg_type, uint64_t value)
{
    if (active_text_input_box == NULL || active_text_input_box->obj_sheet != current_sht)
    {
        return false;
    }

    text_input_box_regt_p box     = active_text_input_box;
    bool                 changed = false;
    if (msg_type == MSG_KEYDOWN)
    {
        if (value == KEY_LEFT && box->cursor > 0)
        {
            box->cursor = ime_utf8_previous(box->text, box->cursor);
            changed = true;
        }
        else if (value == KEY_RIGHT && box->cursor < box->length)
        {
            box->cursor = next_text_input_box_character(box, box->cursor);
            changed = true;
        }
        else if (value == KEY_HOME || value == KEY_END)
        {
            size_t position = value == KEY_HOME ? 0 : box->length;
            changed     = box->cursor != position;
            box->cursor = position;
        }
        else if ((value == '\b' || value == KEY_BACKSPACE) && box->cursor > 0)
        {
            size_t previous = ime_utf8_previous(box->text, box->cursor);
            memmove(box->text + previous, box->text + box->cursor, box->length - box->cursor + 1);
            box->length -= box->cursor - previous;
            box->cursor = previous;
            changed = true;
        }
        else if (value == KEY_DELETE && box->cursor < box->length)
        {
            size_t next = next_text_input_box_character(box, box->cursor);
            memmove(box->text + box->cursor, box->text + next, box->length - next + 1);
            box->length -= next - box->cursor;
            changed = true;
        }
    }
    else if (msg_type == MSG_CHAR)
    {
        char bytes[8];
        memcpy(bytes, &value, sizeof(bytes));
        size_t count = ime_utf8_scalar_bytes(bytes, 4);
        if (count && (unsigned char)bytes[0] >= ' ' && box->length + count <= TEXT_INPUT_BOX_MAX)
        {
            memmove(box->text + box->cursor + count, box->text + box->cursor, box->length - box->cursor + 1);
            memcpy(box->text + box->cursor, bytes, count);
            box->length += count;
            box->cursor += count;
            changed = true;
        }
    }

    if (changed) redraw_text_input_box(box, true);
    return changed;
}

void put_text_input_box_theme(WINDOWLS *windowls, int x, int y)
{
    put_text_input_box_theme(windowls, x, y, TEXT_INPUT_BOX_DEFAULT_WIDTH);
}

void put_text_input_box_theme(WINDOWLS *windowls, int x, int y, uint32_t width)
{
    if (windowls == NULL) return;
    SHEET *sheet = found_sheet_byid(sht_img, windowls->w_sheet);
    if (sheet == NULL) return;

    width = normalize_text_input_box_width(width);

    draw_rect(sht_img, sheet, x, y, x + (int)width, y + TEXT_INPUT_BOX_HEIGHT, WHITE);
    draw_line(sht_img, sheet, x, y, x + (int)width, y, BGRAY);
    draw_line(sht_img, sheet, x, y + TEXT_INPUT_BOX_HEIGHT, x + (int)width,
              y + TEXT_INPUT_BOX_HEIGHT, BGRAY);
    draw_line(sht_img, sheet, x, y, x, y + TEXT_INPUT_BOX_HEIGHT, BGRAY);
    draw_line(sht_img, sheet, x + (int)width, y, x + (int)width,
              y + TEXT_INPUT_BOX_HEIGHT, BGRAY);
}

uint64_t text_input_box_ime_context(SHEET *sheet, int *x, int *y)
{
    if (!active_text_input_box || active_text_input_box->obj_sheet != sheet) return 0;
    *x = active_text_input_box->cursor_x;
    *y = active_text_input_box->y2 + 4;
    return active_text_input_box->id;
}
