#include <global_color.h>
#include <graphics/GOP.hpp>
#include <graphics/components/button.h>
#include <graphics/mouse.hpp>
#include <graphics/sheet.h>
#include <proto.hpp>
#include <ps2/keyboard.h>
#include <ps2/mouse.h>
#include <rtc.h>
#include <syscall/syscall.h>
#include <efi/boot.h>
#include <dlinker.h>
#include <input/evdev.h>
#include <power.h>

mouse_dec ms_dec;
int       mouse_x = 0;
int       mouse_y = 0;
int       tby;
int       tbx;
enum MouseCursorShape
{
    MouseCursorStandard = 0,
    MouseCursorHorizontal = 1,
    MouseCursorVertical = 2,
};
MouseType     type;
static void mouse_push_evdev_report()
{
    evdev_push_mouse_report(ms_dec.x, ms_dec.y, (uint8_t)ms_dec.btn, ms_dec.scroll);
}

extern EFI_SYSTEM_TABLE *EFI_ST;
extern BOOT_CONFIG *EFI_BC;

extern "C" void c_mouse_handler(void *regs_ptr, uint64_t error_code)
{
    (void)regs_ptr;
    (void)error_code;
    send_eoi();
    uint8_t data = inb(PS2_DATA_PORT);
    if (mousedecode(data))
    {
        mouse_push_evdev_report();
        ms_dec.need_flush = true;
    }
}

bool mousedecode(uint8_t data)
{
    if (ms_dec.phase == 0)
    {
        if (data == 0xfa) { ms_dec.phase = 1; }
        return false;
    }
    if (ms_dec.phase == 1)
    {
        if ((data & 0xc8) == 0x08)
        {
            ms_dec.buf[0] = data;
            ms_dec.phase  = 2;
        }
        return 0;
    }
    if (ms_dec.phase == 2)
    {
        ms_dec.buf[1] = data;
        ms_dec.phase  = 3;
        return 0;
    }
    if (ms_dec.phase == 3)
    {
        ms_dec.buf[2] = data;
        ms_dec.phase  = 1;
        ms_dec.btn    = ms_dec.buf[0] & 0x07;
        ms_dec.x      = ms_dec.buf[1];
        ms_dec.y      = ms_dec.buf[2];

        if ((ms_dec.buf[0] & 0x10) != 0) ms_dec.x |= 0xffffff00;
        if ((ms_dec.buf[0] & 0x20) != 0) ms_dec.y |= 0xffffff00;
        ms_dec.y = -ms_dec.y;
        if (type == OnlyScroll || type == FiveButton)
        {
            ms_dec.phase = 4;
            return 0;
        }
        else
        {
            return true;
        }
    }
    if (ms_dec.phase == 4)
    {
        ms_dec.buf[3]   = data;
        ms_dec.phase    = 1;
        int wheel_delta = ms_dec.buf[3];
        if (wheel_delta >= 255) wheel_delta = -1;

        ms_dec.scroll = -wheel_delta;
        // 更新鼠标位置
        return true;
    }
    return false;
}

extern "C" void mouse_inject_report(int dx, int dy, uint8_t buttons, int wheel)
{
    evdev_push_mouse_report(dx, dy, buttons, wheel);

    ms_dec.btn = buttons & 0x07;
    ms_dec.x   = dx;
    ms_dec.y   = dy;
    ms_dec.scroll += wheel;
    ms_dec.need_flush = true;
}

EXPORT_SYMBOL(mouse_inject_report);

static bool send_command(uint8_t value)
{
    wait_ps2_write();
    outb(PS2_CMD_PORT, KB_SEND2MOUSE);
    wait_ps2_write();
    outb(PS2_DATA_PORT, value);
    return inb(PS2_DATA_PORT) != 0xfa;
}

void mouse_wait(uint8_t a_type)
{
    uint64_t time_ns = nanoTime() + 1ULL * 1000000000ULL;
    if (!a_type)
    {
        while (nanoTime() < time_ns)
        {
            if (inb(PORT_KB_STATUS) & MOUSE_BBIT) break;
        }
    }
    else
    {
        while (nanoTime() < time_ns)
        {
            if (!((inb(PORT_KB_STATUS) & MOUSE_ABIT))) break;
        }
    }
}

void mouse_write(uint8_t write)
{
    mouse_wait(1);
    outb(PORT_KB_CMD, KB_SEND2MOUSE);
    mouse_wait(1);
    outb(PORT_KB_DATA, write);
}

uint8_t mouse_read()
{
    mouse_wait(0);
    char t = inb(PORT_KB_DATA);
    return t;
}

static MouseType get_mouse_type()
{
    send_command(0xf3);
    send_command(200);

    send_command(0xf3);
    send_command(100);

    send_command(0xf3);
    send_command(80);

    send_command(0xf2);
    wait_ps2_read();
    uint8_t type0 = inb(PS2_DATA_PORT);
    return type0 == 0x3 ? OnlyScroll : (type0 == 0x4 ? FiveButton : Standard);
}

// 修正后的 mouse_init()
void mouse_init()
{

    // 2. 启用辅助PS/2端口（鼠标）
    wait_KB_write();
    outb(PORT_KB_CMD, 0xA8);

    // 3. 清空输出缓冲区
    inb(PORT_KB_DATA);

    // 4. 设置控制器命令字节
    wait_KB_write();
    outb(PORT_KB_CMD, 0x60); // 写命令字节命令
    wait_KB_write();

    // 启用IRQ1（键盘）和IRQ12（鼠标），保留其他位
    uint8_t cmd_byte = 0x47; // 0110 0111
    // 位7: 保留
    // 位6: 翻译键盘扫描码
    // 位5: 禁用鼠标
    // 位4: 禁用键盘
    // 位3: 保留
    // 位2: 系统标志
    // 位1: 启用鼠标IRQ
    // 位0: 启用键盘IRQ
    outb(PORT_KB_DATA, cmd_byte);

    delay_ms(20);

    // 5. 重置鼠标
    mouse_write(0xFF); // 重置命令
    delay_ms(100);

    // 读取ACK和自检结果
    uint8_t ack = mouse_read();
    if (ack != 0xFA)
    {
        printk("Mouse reset ACK failed: 0x%x\n", ack);
        return;
    }

    delay_ms(500);
    uint8_t self_test = mouse_read();
    if (self_test != 0xAA)
    {
        printk("Mouse self-test failed: 0x%x\n", self_test);
        return;
    }

    uint8_t mouse_id = mouse_read();
    if (mouse_id != 0x00) { printk("Mouse ID: 0x%x\n", mouse_id); }

    // 6. 设置默认参数
    mouse_write(0xF6); // 设置默认参数
    delay_ms(10);
    ack = mouse_read();
    if (ack != 0xFA)
    {
        printk("Set defaults ACK failed: 0x%x\n", ack);
        return;
    }

    // 7. 设置采样率（重要！实体机需要）
    mouse_write(0xF3); // 设置采样率
    delay_ms(10);
    ack = mouse_read();
    if (ack != 0xFA) return;

    mouse_write(100); // 100采样/秒（适合大多数鼠标）
    delay_ms(10);
    ack = mouse_read();
    if (ack != 0xFA) return;

    // 8. 设置分辨率
    mouse_write(0xE8); // 设置分辨率
    delay_ms(10);
    ack = mouse_read();
    if (ack != 0xFA) return;

    mouse_write(0x03); // 8 counts/mm（中等分辨率）
    delay_ms(10);
    ack = mouse_read();
    if (ack != 0xFA) return;

    // 9. 设置缩放（1:1）
    mouse_write(0xE6); // 设置缩放1:1
    delay_ms(10);
    ack = mouse_read();
    if (ack != 0xFA) return;

    // 10. 启用数据报告
    mouse_write(0xF4);
    delay_ms(10);
    ack = mouse_read();
    if (ack != 0xFA) return;

    // 11. 识别鼠标类型（支持滚轮检测）
    mouse_write(0xF2); // 获取设备ID
    delay_ms(10);
    ack = mouse_read();
    if (ack != 0xFA) return;

    uint8_t device_id = mouse_read();
    if (device_id == 0x00)
    {
        type = Standard;
        printk("Standard PS/2 mouse detected\n");
    }
    else if (device_id == 0x03)
    {
        type = OnlyScroll;
        printk("Scroll wheel mouse detected\n");
    }
    else if (device_id == 0x04)
    {
        type = FiveButton;
        printk("5-button mouse detected\n");
    }
    else
    {
        type = Standard;
        printk("Unknown mouse ID 0x%x, assuming standard\n", device_id);
    }

    // 12. 重新启用数据报告（某些鼠标需要）
    mouse_write(0xF4);
    delay_ms(10);
    ack = mouse_read();
    if (ack != 0xFA) return;

    // 13. 清空可能的数据包
    while (inb(PORT_KB_STATUS) & 0x01)
    {
        inb(PORT_KB_DATA);
    }
    // 所有初始化命令的 ACK 都已经在 mouse_init() 内同步读走了，
    // 这里应当直接进入首字节等待状态，否则运行期数据包会被一直丢掉。
    ms_dec.phase         = 1;
    ms_dec.win_move_lock = false;
    ms_dec.win_resize_lock = false;
    ms_dec.sht_now       = NULL;
    ms_dec.need_flush    = false;
    ms_dec.first_click   = false;
    ms_dec.double_click  = false;
    ms_dec.left_release_pending = false;
    ms_dec.left          = false;
    ms_dec.left_release_window  = NULL;
    ms_dec.right         = false;
    ms_dec.center        = false;
    ms_dec.scroll        = 0;
    ms_dec.resize_edges  = 0;
    ms_dec.cursor_shape  = MouseCursorStandard;

    printk("Mouse initialized successfully, type: %d\n", type);
}