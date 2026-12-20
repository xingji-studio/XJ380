#include <errno.h>
#include <ime_utf8.h>
#include <xdevices.h>
#include <xj380_i18n.h>
#include <xtext_layout.h>

namespace {
enum Group
{
    Network,
    Display,
    Storage,
    Audio,
    Usb,
    Input,
    System,
    Other,
    Groups
};
constexpr int      Top = 60, RowHeight = 32, Footer = 34;
constexpr unsigned Ink = 0x192f43ff, Muted = 0x536b80ff, Blue = 0x1266adff, Line = 0xd7e2ebff;
constexpr unsigned White = 0xffffffff, Paper = 0xf5f8fbff, Highlight = 0xe0efffff;
const char *const  groupKeys[] = {"devices.network", "devices.display", "devices.storage", "devices.audio",
                                  "devices.usb",     "devices.input",   "devices.system",  "devices.other"};

HDLE            window;
int             language, width = 920, height = 584;
bool            folded[Groups];
int             totals[Groups], first, selected, rows, pciCount, deviceCount, error;
char            query[40];
XapiPciDevice  *pci;
XapiDeviceInfo *devices;

// Non-negative indices refer to PCI first, then device registrations.
// Negative indices are category headers and never refer to snapshot memory.
int *tree;

const char *tr(const char *key)
{
    return xapi_Translate(language, key, key);
}

Group category(int index)
{
    if (index < 0) return Group(-1 - index);
    if (index < pciCount)
    {
        unsigned code = pci[index].class_code;
        if ((code >> 8) == 0x0c03) return Usb;
        switch (code >> 16)
        {
        case 1: return Storage;
        case 2:
        case 0x0d: return Network;
        case 3: return Display;
        case 4: return Audio;
        case 5:
        case 6:
        case 8:
        case 0x0b: return System;
        case 9: return Input;
        default: return Other;
        }
    }
    const auto &d = devices[index - pciCount];
    switch (d.kind)
    {
    case XDEVICE_USB: return d.device_class == 3 ? Input : Usb;
    case XDEVICE_NETWORK: return Network;
    case XDEVICE_FRAMEBUFFER: return Display;
    case XDEVICE_DISK:
    case XDEVICE_PARTITION:
    case XDEVICE_OPTICAL: return Storage;
    default: return Other;
    }
}

const char *model(const XapiPciDevice &p)
{
    switch ((uint32_t(p.vendor_id) << 16) | p.device_id)
    {
    case 0x8086100e: return "Intel 82540EM (E1000)";
    case 0x8086100f: return "Intel 82545EM (E1000)";
    case 0x808610d3: return "Intel 82574L (E1000E)";
    case 0x15ad07b0: return "VMware VMXNET3";
    case 0x10222000: return "AMD PCnet";
    case 0x10ec8139: return "Realtek RTL8139";
    case 0x1af41000:
    case 0x1af41041: return "VirtIO Net";
    case 0x15ad0405: return "VMware SVGA";
    default: return p.name;
    }
}

const char *kind(const XapiDeviceInfo &d)
{
    switch (d.kind)
    {
    case XDEVICE_DISK: return tr("devices.disk");
    case XDEVICE_OPTICAL: return tr("devices.optical");
    case XDEVICE_PARTITION: return tr("devices.partition");
    case XDEVICE_NETWORK: return tr("devices.interface");
    case XDEVICE_FRAMEBUFFER: return tr("devices.framebuffer");
    case XDEVICE_USB:
        if (d.device_class == 9) return "USB Hub";
        if (d.device_class == 8) return tr("devices.usb_storage");
        if (d.device_class == 3)
        {
            if (d.protocol == 1) return tr("devices.keyboard");
            if (d.protocol == 2) return tr("devices.mouse");
            return "USB HID";
        }
        return tr("devices.usb_device");
    default: return tr("devices.stream");
    }
}

void label(int index, char *title, char *code)
{
    if (index < pciCount)
    {
        const auto &p = pci[index];
        snprintf(title, 128, "%s", model(p));
        snprintf(code, 32, "%04x:%04x", p.vendor_id, p.device_id);
    }
    else
    {
        const auto &d = devices[index - pciCount];
        if (d.kind == XDEVICE_USB)
        {
            snprintf(title, 128, "%s  %s", kind(d), d.name);
            snprintf(code, 32, "%04x:%04x", d.vendor_id, d.product_id);
        }
        else
        {
            snprintf(title, 128, "%s  %s", kind(d), d.name);
            snprintf(code, 32, "#%u", d.id);
        }
    }
}

char lower(char c)
{
    return c >= 'A' && c <= 'Z' ? c + 32 : c;
}

bool matches(int index)
{
    if (!query[0]) return true;
    char title[128], code[32], text[320];
    label(index, title, code);
    if (index < pciCount)
    {
        const auto &p = pci[index];
        snprintf(text, sizeof(text), "%s %s PCI %04x:%02x:%02x.%u %06x %s", title, code, p.segment, p.bus, p.slot,
                 p.function, p.class_code, p.name);
    }
    else
    {
        const auto &d = devices[index - pciCount];
        if (d.kind == XDEVICE_USB || (d.kind == XDEVICE_NETWORK && d.vendor_id))
            snprintf(text, sizeof(text), "%s %s %s %04x:%04x %04x:%02x:%02x.%u", title, code,
                     d.kind == XDEVICE_USB ? "USB" : "PCI", d.vendor_id, d.product_id, d.segment, d.bus, d.slot,
                     d.function);
        else
            snprintf(text, sizeof(text), "%s %s", title, code);
    }
    for (const char *s = text; *s; ++s)
    {
        int i = 0;
        while (query[i] && lower(query[i]) == lower(s[i]))
            ++i;
        if (!query[i]) return true;
    }
    return false;
}

int visible()
{
    int n = (height - Top - Footer) / RowHeight;
    return n > 0 ? n : 1;
}

void clamp(bool follow)
{
    if (selected >= rows) selected = rows - 1;
    if (selected < 0) selected = 0;
    if (follow && first > selected) first = selected;
    if (follow && selected >= first + visible()) first = selected - visible() + 1;
    if (first > rows - visible()) first = rows - visible();
    if (first < 0) first = 0;
}

void rebuild(int keep)
{
    rows = selected = 0;
    int firstDevice = -1, found = -1;
    for (int group = 0; group < Groups; ++group)
    {
        totals[group] = 0;
        for (int i = 0; i < pciCount + deviceCount; ++i)
        {
            if (category(i) != group || !matches(i)) continue;
            if (!totals[group]++)
            {
                if (keep == -1 - group) found = rows;
                tree[rows++] = -1 - group;
            }
            if (!folded[group])
            {
                if (keep == i) found = rows;
                if (firstDevice < 0) firstDevice = rows;
                tree[rows++] = i;
            }
        }
    }
    selected = found >= 0 ? found : firstDevice;
    clamp(true);
}

template <typename T>
int snapshot(int64_t (*list)(T *, uint64_t), T **out)
{
    // A USB hotplug may change the count between the two syscalls. One spare
    // entry lets a full buffer signal that we should repeat the count query.
    for (int attempt = 0; attempt < 3; ++attempt)
    {
        int64_t count = list(nullptr, 0);
        if (count < 0) return count;
        if (count >= 0x7fffffff / int(sizeof(T))) return -ENOMEM;
        auto *copy = static_cast<T *>(malloc((count + 1) * sizeof(T)));
        if (!copy) return -ENOMEM;
        int64_t n = list(copy, count + 1);
        if (n >= 0 && n <= count)
        {
            *out = copy;
            return n;
        }
        free(copy);
        if (n < 0) return n;
    }
    return -EAGAIN;
}

void refresh()
{
    XapiPciDevice  *newPci     = nullptr;
    XapiDeviceInfo *newDevices = nullptr;
    int             n          = snapshot(xapi_ListPCI, &newPci);
    int             m          = snapshot(xapi_ListDevices, &newDevices);
    int            *newTree    = n < 0 || m < 0 ? nullptr : static_cast<int *>(malloc((n + m + Groups) * sizeof(int)));
    if (!newTree)
    {
        error = n < 0 ? n : (m < 0 ? m : -ENOMEM);
        free(newPci);
        free(newDevices);
        return;
    }
    // PCI indices are immutable for this boot. Match hotplug rows by identity,
    // so reusing a list position cannot silently select another device.
    int keep = rows ? tree[selected] : -1 - Groups;
    if (keep >= pciCount)
    {
        const auto &old = devices[keep - pciCount];
        keep            = -1 - Groups;
        for (int i = 0; i < m; ++i)
            if (memcmp(&old, newDevices + i, sizeof(old)) == 0) keep = n + i;
    }
    free(tree);
    free(pci);
    free(devices);
    tree        = newTree;
    pci         = newPci;
    devices     = newDevices;
    pciCount    = n;
    deviceCount = m;
    error       = 0;
    rebuild(keep);
}

int split()
{
    return width * 53 / 100;
}

void rect(int x, int y, int w, int h, unsigned color, bool filled = true)
{
    if (w > 0 && h > 0) xapi_DrawRect(window, x, y, x + w - 1, y + h - 1, color, filled);
}

void text(int x, int y, int w, int h, const char *value, unsigned color = Ink, unsigned size = 11,
          XTextHorizontalAlignment alignment = XTEXT_ALIGN_LEFT)
{
    xtext_draw_ui_rect(window, x, y, w, h, value, size, color, alignment, 9);
}

void line(int x, int y, int endX, int endY, unsigned color)
{
    xapi_DrawLine(window, x, y, endX, endY, color);
}

// Small line icons use the same grid for the tree and inspector.
void icon(Group group, int x, int y)
{
    auto stroke = [=](int a, int b, int c, int d) { line(x + a, y + b, x + c, y + d, Blue); };
    switch (group)
    {
    case Network:
        rect(x + 5, y, 7, 5, Blue, false);
        stroke(8, 5, 8, 8);
        stroke(3, 8, 13, 8);
        stroke(3, 8, 3, 11);
        stroke(13, 8, 13, 11);
        rect(x, y + 11, 7, 5, Blue, false);
        rect(x + 10, y + 11, 7, 5, Blue, false);
        break;
    case Display:
        rect(x, y + 1, 17, 11, Blue, false);
        stroke(8, 12, 8, 15);
        stroke(4, 15, 12, 15);
        break;
    case Storage:
        for (int dy = 2; dy <= 10; dy += 8)
        {
            rect(x, y + dy, 17, 6, Blue, false);
            stroke(11, dy + 3, 13, dy + 3);
        }
        break;
    case Audio:
        stroke(2, 6, 2, 11);
        stroke(2, 6, 8, 1);
        stroke(2, 11, 8, 16);
        stroke(8, 1, 8, 16);
        stroke(12, 4, 16, 8);
        stroke(16, 8, 12, 12);
        break;
    case Usb:
        stroke(8, 0, 8, 15);
        stroke(5, 3, 8, 0);
        stroke(8, 0, 11, 3);
        stroke(3, 9, 8, 13);
        stroke(3, 6, 3, 9);
        stroke(8, 10, 14, 6);
        rect(x + 12, y + 4, 4, 4, Blue);
        rect(x + 6, y + 13, 5, 4, Blue);
        break;
    case Input:
        rect(x, y + 3, 17, 12, Blue, false);
        for (int dx = 3; dx < 16; dx += 3)
            stroke(dx, 6, dx, 8);
        stroke(5, 11, 11, 11);
        break;
    default:
        rect(x + 3, y + 3, 11, 11, Blue, false);
        for (int t = 5; t < 14; t += 3)
        {
            stroke(t, 0, t, 3);
            stroke(t, 13, t, 16);
            stroke(0, t, 3, t);
            stroke(13, t, 16, t);
        }
    }
}

void details(int index)
{
    int  x = split() + 26, span = width - x - 22;
    char title[128], value[128], code[32];
    icon(category(index), x, Top + 24);
    text(x + 27, Top + 15, span - 27, 34, tr(groupKeys[category(index)]), Blue);
    if (index < 0)
    {
        text(x, Top + 65, span, 36, tr(folded[category(index)] ? "devices.expand" : "devices.collapse"));
        return;
    }
    label(index, title, code);
    xtext_draw_ui_wrapped_rect(window, x, Top + 52, span, 66, title, 15, Ink);
    int  y     = Top + 132;
    auto field = [&](const char *key, const char *data) {
        text(x, y, span, 21, tr(key), Muted, 10);
        text(x, y + 21, span, 27, data, Ink, 12);
        y += 56;
    };
    if (index < pciCount)
    {
        const auto &p = pci[index];
        field("devices.type", p.name);
        field("devices.pci_id", code);
        snprintf(value, sizeof(value), "%04x:%02x:%02x.%u", p.segment, p.bus, p.slot, p.function);
        field("devices.address", value);
        snprintf(value, sizeof(value), "%02x / %02x / %02x", p.class_code >> 16, (p.class_code >> 8) & 255,
                 p.class_code & 255);
        field("devices.class", value);
        snprintf(value, sizeof(value), "%02x / %02x", p.revision_id, p.header_type);
        field("devices.revision", value);
    }
    else
    {
        const auto &d = devices[index - pciCount];
        field("devices.type", kind(d));
        if (d.kind == XDEVICE_USB || (d.kind == XDEVICE_NETWORK && d.vendor_id))
        {
            snprintf(value, sizeof(value), "%04x:%04x", d.vendor_id, d.product_id);
            field(d.kind == XDEVICE_USB ? "devices.usb_id" : "devices.pci_id", value);
            if (d.kind == XDEVICE_USB)
                field("devices.port", d.name);
            else
                field("devices.number", code);
            snprintf(value, sizeof(value), "%04x:%02x:%02x.%u", d.segment, d.bus, d.slot, d.function);
            field("devices.controller", value);
            if (d.kind == XDEVICE_USB)
            {
                snprintf(value, sizeof(value), "%02x / %02x / %02x", d.device_class, d.subclass, d.protocol);
                field("devices.class", value);
            }
        }
        else
        {
            field("devices.number", code);
            field("devices.name", d.name);
            if (d.sector_size)
            {
                snprintf(value, sizeof(value), "%llu B  (%llu MiB)", d.size_bytes, d.size_bytes / 1048576);
                field("devices.size", value);
                snprintf(value, sizeof(value), "%u B", d.sector_size);
                field("devices.sector", value);
            }
        }
    }
}

void draw()
{
    UINT64 w, h;
    xapi_GetWindowSize(window, &w, &h);
    width  = w;
    height = h;
    clamp(false);
    rect(0, 0, width, height, Paper);
    if (width < 640 || height < 520)
    {
        text(10, 0, width - 20, height, tr("devices.enlarge"), Muted, 11, XTEXT_ALIGN_CENTER);
        xapi_RefreshWindow(window);
        return;
    }

    char      buffer[128];
    const int divider = split();
    rect(0, 0, width, Top, White);
    rect(0, Top, divider, height - Top - Footer, White);
    rect(divider, Top, 1, height - Top - Footer, Line);
    rect(0, Top - 1, width, 1, Line);
    rect(14, 12, divider - 28, 36, Paper);
    rect(14, 12, divider - 28, 36, Line, false);
    rect(27, 22, 11, 11, Muted, false);
    line(37, 32, 42, 37, Muted);
    text(54, 12, divider - 105, 36, query[0] ? query : tr("devices.search"), query[0] ? Ink : Muted);
    if (query[0])
    {
        line(divider - 38, 25, divider - 28, 35, Blue);
        line(divider - 38, 35, divider - 28, 25, Blue);
    }
    text(divider + 15, 12, width - divider - 144, 36, tr("devices.toggle"), Blue, 11, XTEXT_ALIGN_CENTER);
    rect(width - 122, 12, 106, 36, Blue);
    text(width - 119, 12, 100, 36, tr("devices.refresh"), White, 11, XTEXT_ALIGN_CENTER);

    for (int r = first; r < rows && r < first + visible(); ++r)
    {
        int y = Top + (r - first) * RowHeight;
        int i = tree[r];
        if (r == selected)
        {
            rect(0, y, divider - 6, RowHeight, Highlight);
            rect(0, y, 3, RowHeight, Blue);
        }
        if (i < 0)
        {
            int group = category(i);
            if (folded[group])
            {
                line(15, y + 11, 20, y + 16, Muted);
                line(20, y + 16, 15, y + 21, Muted);
            }
            else
            {
                line(13, y + 14, 18, y + 19, Muted);
                line(18, y + 19, 23, y + 14, Muted);
            }
            icon(Group(group), 34, y + 8);
            text(62, y, divider - 130, RowHeight, tr(groupKeys[group]), Ink, 12);
            snprintf(buffer, sizeof(buffer), "%d", totals[group]);
            text(divider - 72, y, 48, RowHeight, buffer, Muted, 10, XTEXT_ALIGN_RIGHT);
        }
        else
        {
            char title[128], code[32];
            label(i, title, code);
            rect(42, y, 1, RowHeight, Line);
            rect(42, y + 16, 10, 1, Line);
            text(62, y, divider - 192, RowHeight, title, r == selected ? Blue : Ink);
            text(divider - 126, y, 102, RowHeight, code, r == selected ? Blue : Muted, 10, XTEXT_ALIGN_RIGHT);
        }
    }
    if (rows > visible())
    {
        int track = height - Top - Footer;
        int thumb = track * visible() / rows;
        if (thumb < 18) thumb = 18;
        rect(divider - 6, Top + (track - thumb) * first / (rows - visible()), 5, thumb, 0xa1bacfff);
    }
    if (rows)
        details(tree[selected]);
    else
        text(12, Top + 16, divider - 24, 48, tr(error ? "devices.failed" : "devices.empty"), Muted, 11,
             XTEXT_ALIGN_CENTER);

    int matches = 0;
    for (int count : totals)
        matches += count;
    rect(0, height - Footer, width, 1, Line);
    if (error)
        snprintf(buffer, sizeof(buffer), "%s (%d)", tr("devices.failed"), error);
    else
        snprintf(buffer, sizeof(buffer), "%s  %d / %d     PCI  %d", tr("devices.count"), matches,
                 pciCount + deviceCount, pciCount);
    text(16, height - Footer, divider - 25, Footer, buffer, error ? 0xb3261eff : Muted, 10);
    text(divider + 10, height - Footer, width - divider - 26, Footer, tr("devices.hint"), Muted, 10, XTEXT_ALIGN_RIGHT);
    xapi_RefreshWindow(window);
}

void reset_filter()
{
    first = 0;
    memset(folded, 0, sizeof(folded));
    rebuild(-1 - Groups);
}

void toggle()
{
    if (!rows || tree[selected] >= 0) return;
    int group     = category(tree[selected]);
    folded[group] = !folded[group];
    rebuild(-1 - group);
}

bool input(UINT64 type, int x, int y)
{
    if (type == MSG_RESIZE) return true;
    if (type == MSG_LBUTTON)
    {
        if (y >= 12 && y < 48)
        {
            if (x >= width - 122 && x < width - 16)
                refresh();
            else if (x >= split() && x < width - 122)
            {
                bool collapse = false;
                for (int i = 0; i < Groups; ++i)
                    if (totals[i] && !folded[i]) collapse = true;
                for (bool &flag : folded)
                    flag = collapse;
                rebuild(-1 - Groups);
            }
            else if (x >= split() - 52 && x < split() - 14)
            {
                query[0] = 0;
                reset_filter();
            }
        }
        else if (x < split() && y >= Top && y < height - Footer)
        {
            int row = (y - Top) / RowHeight;
            if (x >= split() - 10 && rows > visible())
            {
                first = (y - Top) * rows / (height - Top - Footer) - visible() / 2;
                clamp(false);
            }
            else if (row < visible() && row + first < rows)
            {
                selected = row + first;
                toggle();
            }
        }
        return true;
    }
    if (type == MSG_ROLLER)
    {
        first += x > 0 ? -3 : 3;
        clamp(false);
        return true;
    }
    if (type == MSG_CHAR)
    {
        char scalar[4];
        memcpy(scalar, &y, sizeof(scalar));
        size_t bytes = ime_utf8_scalar_bytes(scalar, sizeof(scalar));
        size_t n     = strlen(query);
        if (!bytes || uint8_t(scalar[0]) < 32 || scalar[0] == 127 || n + bytes >= sizeof(query)) return false;
        memcpy(query + n, scalar, bytes);
        query[n + bytes] = 0;
        reset_filter();
        return true;
    }
    // The keyboard sends both a raw key event and a normalized special
    // character. Handle editing once, irrespective of the PS/2 or USB keycode.
    if (type == MSG_SPCHAR)
    {
        if (y == '\b')
        {
            query[ime_utf8_previous(query, strlen(query))] = 0;
            reset_filter();
        }
        else if (y == '\n' || y == '\r')
            toggle();
        else
            return false;
        return true;
    }
    if (type != MSG_KEYDOWN) return false;
    switch (y)
    {
    case XKEY_F5: refresh(); break;
    case XKEY_ESC:
        query[0] = 0;
        reset_filter();
        break;
    case XKEY_UP: --selected; break;
    case XKEY_DOWN: ++selected; break;
    case XKEY_PAGE_UP: selected -= visible(); break;
    case XKEY_PAGE_DOWN: selected += visible(); break;
    case XKEY_HOME: selected = 0; break;
    case XKEY_END: selected = rows - 1; break;
    default: return false;
    }
    clamp(true);
    return true;
}

// Keep snapshot changes and painting on the UI loop, outside the message callback.
struct Event
{
    UINT64 type;
    int    x, y;
};
Event    events[64];
unsigned readIndex, writeIndex;

void message(UINT64 type, UINT64 x, UINT64 y)
{
    if (type != MSG_LBUTTON && type != MSG_ROLLER && type != MSG_RESIZE && type != MSG_CHAR && type != MSG_SPCHAR &&
        type != MSG_KEYDOWN)
        return;
    unsigned next = (writeIndex + 1) % 64;
    if (next == __atomic_load_n(&readIndex, __ATOMIC_ACQUIRE)) return;
    events[writeIndex] = {type, int(x), int(y)};
    __atomic_store_n(&writeIndex, next, __ATOMIC_RELEASE);
}
} // namespace

extern "C" int main(int, char **, char **)
{
    language       = xj380_read_language();
    XWINDOW config = {};
    config.title   = (char *)tr("devices.title");
    config.width   = width;
    config.height  = height;
    config.sets    = XWIN_NORMAL | XWIN_SUPPORT_RESIZEABLE;
    xapi_CreateWindow(&window, &config);
    xapi_SetIcon(window, "/system/resources/icon/d_system.png");
    SetMsgPrcor(window, message);
    XImeContext ime = {};
    ime.size        = sizeof(ime);
    ime.version     = XIME_ABI_VERSION;
    ime.window      = window;
    ime.control     = 1;
    ime.flags       = XIME_CONTEXT_ENABLED;
    ime.caret_x     = 54;
    ime.caret_y     = 48;
    xapi_ImeSetContext(&ime);
    refresh();
    draw();
    for (;;)
    {
        bool dirty = false;
        while (readIndex != __atomic_load_n(&writeIndex, __ATOMIC_ACQUIRE))
        {
            Event event = events[readIndex];
            __atomic_store_n(&readIndex, (readIndex + 1) % 64, __ATOMIC_RELEASE);
            if (input(event.type, event.x, event.y)) dirty = true;
        }
        if (dirty) draw();
        xapi_Sleep(20);
    }
}
