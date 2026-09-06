#include "../OpenXJ380/kernel/build_settings.h"
#include <serial_overlay.h>

#include <cpu/lock.h>
#include <openxj380/config.h>

#include <stdint.h>
#include <syscall/pxapi.h>

extern const uint8_t _binary___font_hankaku_bin_start;

namespace
{
constexpr int    kOverlayMargin     = 8;
constexpr int    kOverlayPadding    = 6;
constexpr int    kOverlayCharWidth  = 8;
constexpr int    kOverlayCharHeight = 16;
constexpr int    kOverlayColumns    = 48;
constexpr int    kOverlayRows       = 10;

constexpr size_t kMaxLogEntries     = 128;
constexpr size_t kMaxEntryTextLen   = 96;

struct OverlayBounds
{
    int x1;
    int y1;
    int x2;
    int y2;
    int columns;
    int rows;
};

struct LogEntry
{
    uint8_t category;
    char    text[kMaxEntryTextLen];
};

static const FrameBufferConfig *g_framebuffer = nullptr;
static spin_t                   g_overlay_lock = SPIN_INIT;

static LogEntry g_entries[kMaxLogEntries] = {};
static size_t   g_entry_head = 0;
static size_t   g_entry_count = 0;

static char   g_pending_line[kMaxEntryTextLen] = {};
static size_t g_pending_len = 0;

static uint64_t g_generation = 0;
static uint64_t g_rendered_generation = ~(uint64_t)0;

static bool     g_show_log_overlay =
#if DEVELOP_MODE_SERIAL_OUTPUT == 1
    true;
#else
    false;
#endif

static bool     g_record_logs   = true;
static uint32_t g_category_mask = (LOG_CONFIG_CAT_GRAPHICS |
                                   LOG_CONFIG_CAT_NETWORK  |
                                   LOG_CONFIG_CAT_DRIVER   |
                                   LOG_CONFIG_CAT_DEBUG    |
                                   LOG_CONFIG_CAT_KERNEL);

static bool overlay_enabled()
{
    return g_show_log_overlay;
}

static bool str_contains_nocase(const char *haystack, const char *needle)
{
    if (haystack == nullptr || needle == nullptr) return false;
    for (size_t i = 0; haystack[i] != '\0'; ++i)
    {
        size_t j = 0;
        while (needle[j] != '\0')
        {
            char h = haystack[i + j];
            if (h == '\0') return false;
            char n = needle[j];
            if (h >= 'A' && h <= 'Z') h = (char)(h - 'A' + 'a');
            if (n >= 'A' && n <= 'Z') n = (char)(n - 'A' + 'a');
            if (h != n) break;
            ++j;
        }
        if (needle[j] == '\0') return true;
    }
    return false;
}

static uint8_t classify_line(const char *line)
{
    if (line == nullptr || line[0] == '\0') return LOG_CONFIG_CAT_KERNEL;

    if (str_contains_nocase(line, "graphic") ||
        str_contains_nocase(line, "ttf")     ||
        str_contains_nocase(line, "printpic") ||
        str_contains_nocase(line, "loadpic")  ||
        str_contains_nocase(line, "picture")  ||
        str_contains_nocase(line, "stbi")     ||
        str_contains_nocase(line, "sheet")    ||
        str_contains_nocase(line, "xwm")      ||
        str_contains_nocase(line, "gop")      ||
        str_contains_nocase(line, "font"))
    {
        return LOG_CONFIG_CAT_GRAPHICS;
    }

    if (str_contains_nocase(line, "netserver") ||
        str_contains_nocase(line, "e1000")     ||
        str_contains_nocase(line, "dhcp")      ||
        str_contains_nocase(line, "etharp")    ||
        str_contains_nocase(line, "lwip")      ||
        str_contains_nocase(line, "socket")    ||
        str_contains_nocase(line, "tcp")       ||
        str_contains_nocase(line, "udp")       ||
        str_contains_nocase(line, "arp")       ||
        str_contains_nocase(line, "xbps-net"))
    {
        return LOG_CONFIG_CAT_NETWORK;
    }

    if (str_contains_nocase(line, "mouse")    ||
        str_contains_nocase(line, "keyboard") ||
        str_contains_nocase(line, "xhci")     ||
        str_contains_nocase(line, "usb")      ||
        str_contains_nocase(line, "ps2")      ||
        str_contains_nocase(line, "pci")      ||
        str_contains_nocase(line, "ahci")     ||
        str_contains_nocase(line, "ide")      ||
        str_contains_nocase(line, "acpi")     ||
        str_contains_nocase(line, "apic")     ||
        str_contains_nocase(line, "serial"))
    {
        return LOG_CONFIG_CAT_DRIVER;
    }

    if (str_contains_nocase(line, "[debug") ||
        str_contains_nocase(line, "debug"))
    {
        return LOG_CONFIG_CAT_DEBUG;
    }

    return LOG_CONFIG_CAT_KERNEL;
}

static void put_pixel(uint32_t x, uint32_t y, uint32_t color)
{
    uint8_t *pixel = g_framebuffer->frame_buffer +
                     ((uint64_t)y * g_framebuffer->pixels_per_scan_line + x) * 4;
    uint8_t red   = (uint8_t)((color >> 16) & 0xff);
    uint8_t green = (uint8_t)((color >> 8) & 0xff);
    uint8_t blue  = (uint8_t)(color & 0xff);
    if (g_framebuffer->pixel_format == PixelFormat::kRGBR)
    {
        pixel[0] = red;
        pixel[1] = green;
        pixel[2] = blue;
    }
    else
    {
        pixel[0] = blue;
        pixel[1] = green;
        pixel[2] = red;
    }
    pixel[3] = 0;
}

static bool overlay_bounds(OverlayBounds *bounds)
{
    if (g_framebuffer == nullptr || g_framebuffer->frame_buffer == nullptr || bounds == nullptr) return false;

    int available_width  = (int)g_framebuffer->horizontal_resolution - kOverlayMargin * 2;
    int available_height = (int)g_framebuffer->vertical_resolution - kOverlayMargin * 2;
    int columns = (available_width - kOverlayPadding * 2) / kOverlayCharWidth;
    int rows    = (available_height - kOverlayPadding * 2) / kOverlayCharHeight;
    if (columns <= 0 || rows <= 0) return false;
    if (columns > kOverlayColumns) columns = kOverlayColumns;
    if (rows > kOverlayRows) rows = kOverlayRows;

    int width  = columns * kOverlayCharWidth + kOverlayPadding * 2;
    int height = rows * kOverlayCharHeight + kOverlayPadding * 2;
    if (width > available_width || height > available_height) return false;

    bounds->x1 = (int)g_framebuffer->horizontal_resolution - kOverlayMargin - width;
    bounds->y1 = (int)g_framebuffer->vertical_resolution - kOverlayMargin - height;
    bounds->x2 = bounds->x1 + width;
    bounds->y2 = bounds->y1 + height;
    bounds->columns = columns;
    bounds->rows    = rows;
    return true;
}

static bool overlay_intersects(const OverlayBounds &bounds, int x1, int y1, int x2, int y2)
{
    return x1 < bounds.x2 && x2 > bounds.x1 && y1 < bounds.y2 && y2 > bounds.y1;
}

static void fill_rect(int x1, int y1, int x2, int y2, uint32_t color)
{
    for (int y = y1; y < y2; ++y)
        for (int x = x1; x < x2; ++x) put_pixel((uint32_t)x, (uint32_t)y, color);
}

static void draw_char(int x, int y, char ch, uint32_t color)
{
    const uint8_t *glyph = &_binary___font_hankaku_bin_start + (size_t)(uint8_t)ch * kOverlayCharHeight;
    for (int dy = 0; dy < kOverlayCharHeight; ++dy)
        for (int dx = 0; dx < kOverlayCharWidth; ++dx)
            if ((glyph[dy] & (0x80U >> dx)) != 0) put_pixel((uint32_t)(x + dx), (uint32_t)(y + dy), color);
}

static void clear_line(char *line, int columns)
{
    for (int i = 0; i < columns; ++i) line[i] = ' ';
}

static void advance_line(char lines[kOverlayRows][kOverlayColumns], int rows, int columns, int *line, int *column)
{
    if (*line + 1 < rows)
    {
        ++*line;
    }
    else
    {
        for (int y = 1; y < rows; ++y)
            for (int x = 0; x < columns; ++x) lines[y - 1][x] = lines[y][x];
        clear_line(lines[rows - 1], columns);
    }
    *column = 0;
}

static void append_char(char lines[kOverlayRows][kOverlayColumns], int rows, int columns, int *line, int *column,
                        char ch)
{
    if (ch == '\t')
    {
        do
        {
            append_char(lines, rows, columns, line, column, ' ');
        } while ((*column & 3) != 0);
        return;
    }
    if ((uint8_t)ch < 32 || (uint8_t)ch >= 127) return;

    lines[*line][*column] = ch;
    ++*column;
    if (*column == columns) advance_line(lines, rows, columns, line, column);
}

static void redraw_locked()
{
    if (!overlay_enabled()) return;

    OverlayBounds bounds{};
    if (!overlay_bounds(&bounds)) return;

    char lines[kOverlayRows][kOverlayColumns] = {};
    for (int y = 0; y < bounds.rows; ++y) clear_line(lines[y], bounds.columns);

    int line   = 0;
    int column = 0;
    size_t count = g_entry_count;
    size_t start = (g_entry_head + kMaxLogEntries - g_entry_count) % kMaxLogEntries;
    for (size_t i = 0; i < count; ++i)
    {
        const LogEntry &entry = g_entries[(start + i) % kMaxLogEntries];
        if ((entry.category & g_category_mask) == 0) continue;

        const char *p = entry.text;
        while (*p != '\0')
        {
            append_char(lines, bounds.rows, bounds.columns, &line, &column, *p++);
        }
        advance_line(lines, bounds.rows, bounds.columns, &line, &column);
    }

    fill_rect(bounds.x1, bounds.y1, bounds.x2, bounds.y2, 0x00121822);
    fill_rect(bounds.x1, bounds.y1, bounds.x2, bounds.y1 + 1, 0x0066bbd4);
    fill_rect(bounds.x1, bounds.y2 - 1, bounds.x2, bounds.y2, 0x0066bbd4);
    fill_rect(bounds.x1, bounds.y1, bounds.x1 + 1, bounds.y2, 0x0066bbd4);
    fill_rect(bounds.x2 - 1, bounds.y1, bounds.x2, bounds.y2, 0x0066bbd4);

    for (int y = 0; y < bounds.rows; ++y)
        for (int x = 0; x < bounds.columns; ++x)
            draw_char(bounds.x1 + kOverlayPadding + x * kOverlayCharWidth,
                      bounds.y1 + kOverlayPadding + y * kOverlayCharHeight, lines[y][x], 0x00e8f4fa);
    g_rendered_generation = g_generation;
}

static SerialOverlayClearHook g_clear_hook = nullptr;

static void clear_overlay_screen()
{
    OverlayBounds bounds{};
    if (!overlay_bounds(&bounds)) return;
    if (g_clear_hook != nullptr)
    {
        g_clear_hook(bounds.x1, bounds.y1, bounds.x2, bounds.y2);
    }
}


static void commit_pending_line_locked()
{
    while (g_pending_len > 0 &&
           (g_pending_line[g_pending_len - 1] == '\n' ||
            g_pending_line[g_pending_len - 1] == '\r' ||
            g_pending_line[g_pending_len - 1] == ' '))
    {
        g_pending_line[--g_pending_len] = '\0';
    }
    if (g_pending_len == 0) return;

    if (g_record_logs)
    {
        uint8_t cat = classify_line(g_pending_line);
        g_entries[g_entry_head].category = cat;
        size_t cap = g_pending_len < kMaxEntryTextLen - 1 ? g_pending_len : kMaxEntryTextLen - 1;
        for (size_t i = 0; i < cap; ++i)
        {
            g_entries[g_entry_head].text[i] = g_pending_line[i];
        }
        g_entries[g_entry_head].text[cap] = '\0';

        g_entry_head = (g_entry_head + 1) % kMaxLogEntries;
        if (g_entry_count < kMaxLogEntries) ++g_entry_count;
        ++g_generation;
    }
    g_pending_len = 0;
    g_pending_line[0] = '\0';
}
} // namespace

extern "C" void serial_overlay_init(const FrameBufferConfig &fbc)
{
    g_framebuffer = &fbc;
    spin_init(&g_overlay_lock);
    g_rendered_generation = ~(uint64_t)0;
    if (overlay_enabled())
    {
        serial_overlay_show_now();
    }
}

extern "C" void serial_overlay_redraw()
{
    if (!overlay_enabled()) return;
    spin_lock(&g_overlay_lock);
    redraw_locked();
    spin_unlock(&g_overlay_lock);
}

extern "C" void serial_overlay_redraw_part(int x1, int y1, int x2, int y2)
{
    if (!overlay_enabled()) return;
    spin_lock(&g_overlay_lock);
    OverlayBounds bounds{};
    if (overlay_bounds(&bounds) && overlay_intersects(bounds, x1, y1, x2, y2)) redraw_locked();
    spin_unlock(&g_overlay_lock);
}

extern "C" void serial_overlay_register_clear_hook(SerialOverlayClearHook hook)
{
    spin_lock(&g_overlay_lock);
    g_clear_hook = hook;
    spin_unlock(&g_overlay_lock);
}

extern "C" void serial_overlay_show_now()

{
    if (!overlay_enabled()) return;
    spin_lock(&g_overlay_lock);
    if (g_rendered_generation != g_generation) redraw_locked();
    spin_unlock(&g_overlay_lock);
}

extern "C" void serial_overlay_apply_config(uint64_t flags)
{
    spin_lock(&g_overlay_lock);
    bool new_show_overlay = (flags & LOG_CONFIG_OVERLAY_ENABLED) != 0;
    bool new_record_logs  = (flags & LOG_CONFIG_RECORD_LOGS) != 0;
    uint32_t new_mask     = (uint32_t)(flags & (LOG_CONFIG_CAT_GRAPHICS |
                                                LOG_CONFIG_CAT_NETWORK  |
                                                LOG_CONFIG_CAT_DRIVER   |
                                                LOG_CONFIG_CAT_DEBUG    |
                                                LOG_CONFIG_CAT_KERNEL));

    bool overlay_was_enabled = g_show_log_overlay;
    g_show_log_overlay = new_show_overlay;
    g_record_logs      = new_record_logs;
    g_category_mask    = new_mask;

    if (overlay_was_enabled && !g_show_log_overlay)
    {
        clear_overlay_screen();
    }
    else if (g_show_log_overlay)
    {
        g_rendered_generation = ~(uint64_t)0;
        redraw_locked();
    }
    spin_unlock(&g_overlay_lock);
}

extern "C" uint64_t serial_overlay_get_config()
{
    spin_lock(&g_overlay_lock);
    uint64_t flags = 0;
    if (g_show_log_overlay) flags |= LOG_CONFIG_OVERLAY_ENABLED;
    if (g_record_logs)      flags |= LOG_CONFIG_RECORD_LOGS;
    flags |= (uint64_t)g_category_mask;
    spin_unlock(&g_overlay_lock);
    return flags;
}

extern "C" bool serial_logging_allowed()
{
    return g_record_logs;
}

/* Optional hook used by the generic serial driver.  A null string means that
 * serial output is no longer being assembled under serial_lock and may be painted. */
extern "C" void serial_output_observer(const char *str)
{
    spin_lock(&g_overlay_lock);
    if (str != nullptr)
    {
        while (*str != '\0')
        {
            char ch = *str++;
            if (ch == '\n')
            {
                commit_pending_line_locked();
            }
            else if (ch == '\r')
            {
                // ignore CR
            }
            else if ((uint8_t)ch >= 32 && (uint8_t)ch < 127)
            {
                if (g_pending_len + 1 < sizeof(g_pending_line))
                {
                    g_pending_line[g_pending_len++] = ch;
                    g_pending_line[g_pending_len] = '\0';
                }
                else
                {
                    commit_pending_line_locked();
                    g_pending_line[g_pending_len++] = ch;
                    g_pending_line[g_pending_len] = '\0';
                }
            }
        }
    }
    else
    {
        if (g_pending_len > 0)
        {
            commit_pending_line_locked();
        }
        if (overlay_enabled() && g_rendered_generation != g_generation)
        {
            redraw_locked();
        }
    }
    spin_unlock(&g_overlay_lock);
}
