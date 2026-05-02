#include <proto.hpp>
#include <dlinker.h>
#include <syscall/syscall.h>
extern mouse_dec ms_dec;

struct keyboard_buf kb_fifo;
static volatile bool kb_fifo_ready = false;
static uint8_t kb_synth_buf[KB_BUF_SIZE];
static uint8_t *kb_synth_head = kb_synth_buf;
static uint8_t *kb_synth_tail = kb_synth_buf;
static volatile uint32_t kb_synth_lock = 0;

#define KB_USB_REPEAT_SLOTS 6
#define KB_USB_REPEAT_DELAY_NS 500000000ULL
#define KB_USB_REPEAT_INTERVAL_NS 25000000ULL

struct keyboard_usb_repeat_slot
{
    bool active;
    uint8_t usage;
    uint8_t value;
    uint64_t next_repeat_ns;
};

static keyboard_usb_repeat_slot kb_usb_repeat[KB_USB_REPEAT_SLOTS];

static void kb_synth_lock_acquire()
{
    while (__sync_lock_test_and_set(&kb_synth_lock, 1) != 0)
    {
        while (kb_synth_lock != 0) { __asm__ volatile("pause"); }
    }
}

static void kb_synth_lock_release()
{
    __sync_lock_release(&kb_synth_lock);
}

static bool kb_value_repeatable(uint8_t value)
{
    return value == '\b' || value == '\n' || value == KEY_UP || value == KEY_DOWN ||
           value == KEY_LEFT || value == KEY_RIGHT || (value >= 32 && value < 127);
}

static void kb_synth_enqueue_locked(uint8_t value)
{
    if (value == 0) return;

    uint8_t *next = kb_synth_head + 1;
    if (next == kb_synth_buf + KB_BUF_SIZE) { next = kb_synth_buf; }

    if (next == kb_synth_tail) { return; }

    *kb_synth_head = value;
    kb_synth_head  = next;
}

static void keyboard_prepare_fifo()
{
    if (kb_fifo_ready) return;

    kb_fifo.p_head = kb_fifo.buf;
    kb_fifo.p_tail = kb_fifo.buf;
    kb_fifo.count  = 0;
    kb_fifo.ctrl   = false;
    kb_fifo.shift  = false;
    kb_fifo.alt    = false;
    kb_fifo.caps   = false;
    kb_fifo.e0_prefix = false;
    memset(kb_fifo.buf, 0, KB_BUF_SIZE);
    kb_synth_head  = kb_synth_buf;
    kb_synth_tail  = kb_synth_buf;
    memset(kb_synth_buf, 0, sizeof(kb_synth_buf));
    memset(kb_usb_repeat, 0, sizeof(kb_usb_repeat));
    kb_fifo_ready = true;
}

static void kb_synth_enqueue(uint8_t value)
{
    kb_synth_lock_acquire();
    kb_synth_enqueue_locked(value);
    kb_synth_lock_release();
}

static uint8_t kb_synth_dequeue()
{
    uint8_t value = 0;

    kb_synth_lock_acquire();
    if (kb_synth_tail != kb_synth_head)
    {
        value = *kb_synth_tail;
        kb_synth_tail++;
        if (kb_synth_tail == kb_synth_buf + KB_BUF_SIZE) {
            kb_synth_tail = kb_synth_buf;
        }
    }
    kb_synth_lock_release();
    return value;
}

static void kb_usb_repeat_service()
{
    uint64_t now = nanoTime();
    if (now == 0) return;

    kb_synth_lock_acquire();
    for (size_t i = 0; i < KB_USB_REPEAT_SLOTS; ++i)
    {
        keyboard_usb_repeat_slot *slot = &kb_usb_repeat[i];
        if (!slot->active || now < slot->next_repeat_ns) { continue; }

        kb_synth_enqueue_locked(slot->value);
        slot->next_repeat_ns = now + KB_USB_REPEAT_INTERVAL_NS;
    }
    kb_synth_lock_release();
}

uint8_t keyboard_code[256] = {
    0, KEY_ESC, '1', '2', '3', '4', '5', '6', '7', '8', '9', '0', '-', '=', '\b',
    KEY_TAB, 'q', 'w', 'e', 'r', 't', 'y', 'u', 'i', 'o', 'p', '[', ']', '\n',
    KEY_CTRL, 'a', 's', 'd', 'f', 'g', 'h', 'j', 'k', 'l', ';', '\'', '`',
    KEY_SHIFT, '\\', 'z', 'x', 'c', 'v', 'b', 'n', 'm', ',', '.', '/', KEY_SHIFT,
    '*', KEY_ALT, ' ', KEY_CAPS, KEY_F1, KEY_F2, KEY_F3, KEY_F4, KEY_F5, KEY_F6, KEY_F7, KEY_F8, KEY_F9, KEY_F10,
    KEY_NUML, KEY_SCROLL, '7', '8', '9', '-', '4', '5', '6', '+', '1', '2', '3', '0', '.', 0, 0, 0, KEY_F11, KEY_F12}; // +0x80 = 释放状态
uint8_t keyboard_code1[256] = {                                                                                          // 按下Shift
    0, KEY_ESC, '!', '@', '#', '$', '%', '^', '&', '*', '(', ')', '_', '+', '\b',
    KEY_TAB, 'Q', 'W', 'E', 'R', 'T', 'Y', 'U', 'I', 'O', 'P', '{', '}', '\n',
    KEY_CTRL, 'A', 'S', 'D', 'F', 'G', 'H', 'J', 'K', 'L', ':', '\"', '~',
    KEY_SHIFT, '|', 'Z', 'X', 'C', 'V', 'B', 'N', 'M', '<', '>', '?', KEY_SHIFT,
    '*', KEY_ALT, ' ', KEY_CAPS, KEY_F1, KEY_F2, KEY_F3, KEY_F4, KEY_F5, KEY_F6, KEY_F7, KEY_F8, KEY_F9, KEY_F10,
    KEY_NUML, KEY_SCROLL, '7', '8', '9', '-', '4', '5', '6', '+', '1', '2', '3', '0', '.', 0, 0, 0, KEY_F11, KEY_F12};

static uint8_t kb_translate_scan_code(uint8_t scan, bool shift, bool caps)
{
    uint8_t value = keyboard_code[scan];
    if (value == 0)
    {
        return 0;
    }

    if (value >= 'a' && value <= 'z')
    {
        return (shift ^ caps) ? keyboard_code1[scan] : value;
    }

    return shift ? keyboard_code1[scan] : value;
}

extern "C" void c_keyboard_handler(void *regs_ptr, uint64_t error_code)
{
    keyboard_prepare_fifo();
    (void)regs_ptr;
    (void)error_code;

    uint8_t x = inb(0x60);

    if (kb_fifo.p_head == kb_fifo.buf + KB_BUF_SIZE) { kb_fifo.p_head = kb_fifo.buf; }
    if (kb_fifo.count >= KB_BUF_SIZE) {
        kb_fifo.p_tail++;
        if (kb_fifo.p_tail == kb_fifo.buf + KB_BUF_SIZE) { kb_fifo.p_tail = kb_fifo.buf; }
        kb_fifo.count = KB_BUF_SIZE - 1;
    }
    *kb_fifo.p_head = x;

    kb_fifo.count++;
    kb_fifo.p_head++;
    send_eoi();
}

uint8_t get_keyboard_input()
{
    keyboard_prepare_fifo();
    kb_usb_repeat_service();

    uint8_t synthetic = kb_synth_dequeue();
    if (synthetic != 0) {
        return synthetic;
    }

    while (kb_fifo.count > 0)
    {
        if (kb_fifo.p_tail == kb_fifo.buf + KB_BUF_SIZE) { kb_fifo.p_tail = kb_fifo.buf; }
        uint8_t raw = *kb_fifo.p_tail;
        kb_fifo.p_tail++;
        kb_fifo.count--;

        if (raw == 0xe0)
        {
            kb_fifo.e0_prefix = true;
            continue;
        }

        bool release = (raw & 0x80) != 0;
        uint8_t scan = raw & 0x7f;
        uint8_t temp = 0;

        if (kb_fifo.e0_prefix)
        {
            kb_fifo.e0_prefix = false;
            switch (scan)
            {
            case 0x1d:
                kb_fifo.ctrl = !release;
                if (!release) temp = KEY_CTRL;
                break;
            case 0x38:
                kb_fifo.alt = !release;
                if (!release) temp = KEY_ALT;
                break;
            case 0x48:
                if (!release) temp = KEY_UP;
                break;
            case 0x50:
                if (!release) temp = KEY_DOWN;
                break;
            case 0x4b:
                if (!release) temp = KEY_LEFT;
                break;
            case 0x4d:
                if (!release) temp = KEY_RIGHT;
                break;
            default:
                break;
            }
        }
        else
        {
            switch (scan)
            {
            case 0x2a:
            case 0x36:
                kb_fifo.shift = !release;
                if (!release) temp = KEY_SHIFT;
                break;
            case 0x1d:
                kb_fifo.ctrl = !release;
                if (!release) temp = KEY_CTRL;
                break;
            case 0x38:
                kb_fifo.alt = !release;
                if (!release) temp = KEY_ALT;
                break;
            case 0x3a:
                if (!release)
                {
                    kb_fifo.caps = kb_fifo.caps ^ 1;
                    temp = KEY_CAPS;
                }
                break;
            default:
                if (!release)
                {
                    temp = kb_translate_scan_code(scan, kb_fifo.shift, kb_fifo.caps);
                }
                break;
            }
        }

        if (temp != 0)
        {
            return temp;
        }
    }
    return NULL;
}

void wait_ps2_write()
{
    for (size_t i = 0; i < MAX_WAIT_INDEX; ++i)
    {
        if (!(inb(PS2_CMD_PORT) & KB_STATUS_IBF)) return;
    }
}

void wait_ps2_read()
{
    for (size_t i = 0; i < MAX_WAIT_INDEX; ++i)
    {
        if (!(inb(PS2_CMD_PORT) & KB_STATUS_OBF)) return;
    }
}

void keyboard_init()
{
    keyboard_prepare_fifo();
    wait_ps2_write();
    outb(PORT_KB_CMD, KBCMD_WRITE_CMD);
    wait_ps2_read();
    outb(PORT_KB_DATA, KB_INIT_MODE);
}

extern "C" void keyboard_push_input(uint8_t value)
{
    kb_synth_enqueue(value);
}

extern "C" void keyboard_usb_key_event(uint8_t usage, uint8_t value, uint8_t pressed)
{
    keyboard_prepare_fifo();

    kb_synth_lock_acquire();
    keyboard_usb_repeat_slot *free_slot = NULL;
    keyboard_usb_repeat_slot *match = NULL;

    for (size_t i = 0; i < KB_USB_REPEAT_SLOTS; ++i)
    {
        keyboard_usb_repeat_slot *slot = &kb_usb_repeat[i];
        if (slot->active && slot->usage == usage) { match = slot; }
        else if (!slot->active && free_slot == NULL) { free_slot = slot; }
    }

    if (pressed)
    {
        kb_synth_enqueue_locked(value);
        if (kb_value_repeatable(value))
        {
            keyboard_usb_repeat_slot *slot = match ? match : free_slot;
            if (slot != NULL)
            {
                uint64_t now = nanoTime();
                slot->active = true;
                slot->usage = usage;
                slot->value = value;
                slot->next_repeat_ns = now ? now + KB_USB_REPEAT_DELAY_NS : 0;
            }
        }
    }
    else if (match != NULL)
    {
        match->active = false;
    }

    kb_synth_lock_release();
}

EXPORT_SYMBOL(keyboard_push_input);
EXPORT_SYMBOL(keyboard_usb_key_event);
