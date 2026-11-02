"""Exercise desktop click/drag handlers with slow settings I/O and a fake clock."""

from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]


def function(source, signature):
    start = source.index(signature)
    end = source.index("{", start) + 1
    depth = 1
    while depth:
        depth += (source[end] == "{") - (source[end] == "}")
        end += 1
    return source[start:end]


PREFIX = r"""
#include <cassert>
#include <cstdint>
#include <ctime>
#include "include/user/settings.h"
using UINT64 = uint64_t;
enum { MSG_LBUTTON, MSG_RBUTTON, MSG_CRL, MSG_LBUTTON_PRESS, MSG_MOVE };
static int g_last_click_icon = -1;
static UINT64 g_last_click_ns, g_double_click_ns;
static bool g_needs_redraw, g_context_menu_open, g_dragging_icon, g_icon_drag_moved;
static int g_drag_icon = -1, g_drag_start_x, g_drag_start_y, g_drag_origin_slot, g_drag_preview_slot;
static int g_icon_count = 2, g_icon_slots[2] = {0, 1}, g_context_menu_x, g_context_menu_y;
static const int ICON_DRAG_THRESHOLD = 5;
static UINT64 now_ns = 1000000000ULL, configured_timeout = 500;
static unsigned launches, settings_reads, layout_saves;
static bool clock_failed;
static UINT64 xj380_read_setting_number(const char *, UINT64)
{
    ++settings_reads;
    // A disk read can exceed the double-click interval. It belongs outside
    // the input callback, which must remain responsive to the second click.
    now_ns += 750000000ULL;
    return configured_timeout;
}
static int test_clock_gettime(int, timespec *now)
{
    if (clock_failed) return -1;
    now->tv_sec = now_ns / 1000000000ULL;
    now->tv_nsec = now_ns % 1000000000ULL;
    return 0;
}
#define clock_gettime test_clock_gettime
static int icon_at(int x, int y)
{
    if (x < 0 || x >= 110 || y < 24 || y >= 244) return -1;
    int slot = (y - 24) / 110;
    for (int i = 0; i < g_icon_count; ++i) if (g_icon_slots[i] == slot) return i;
    return -1;
}
static void open_desktop_icon_at(int, int) { ++launches; }
static int nearest_icon_slot(int, int y) { return (y - 24) / 110; }
static void save_icon_layout() { ++layout_saves; }
static bool handle_context_menu_click(int, int)
{
    bool open = g_context_menu_open;
    g_context_menu_open = false;
    return open;
}
static bool open_widget_app_at(int, int) { return false; }
static void handle_widget_command(UINT64) {}
"""


MAIN = r"""
static void click(int x = 55, int y = 65)
{
    desktop_MessagePrcor(MSG_LBUTTON_PRESS, x, y);
    now_ns += 30000000ULL;
    desktop_MessagePrcor(MSG_LBUTTON, x, y);
}

static void reset()
{
    reset_desktop_double_click();
    g_needs_redraw = false;
    launches = layout_saves = 0;
    now_ns += 3000000000ULL;
}

int main()
{
    load_mouse_settings();
    assert(settings_reads == 1 && g_double_click_ns == 500000000ULL);
    reset();
    click();
    assert(launches == 0 && !g_needs_redraw && layout_saves == 0);
    now_ns += 120000000ULL;
    click();
    assert(launches == 1 && !g_needs_redraw && settings_reads == 1);
    now_ns += 120000000ULL;
    click();
    assert(launches == 1); // A third click starts a fresh pair.
    reset();
    click();
    now_ns += 600000000ULL;
    click();
    assert(launches == 0);
    reset();
    click();
    click(55, 175);
    assert(launches == 0); // Different icons never form a double click.
    reset();
    click();
    desktop_MessagePrcor(MSG_RBUTTON, 400, 300);
    click();
    click();
    assert(launches == 0); // Opening/dismissing a context menu resets the pair.
    reset();
    click();
    clock_failed = true;
    click();
    clock_failed = false;
    click();
    assert(launches == 0);
    reset();
    desktop_MessagePrcor(MSG_LBUTTON_PRESS, 55, 65);
    desktop_MessagePrcor(MSG_MOVE, 55, 175);
    desktop_MessagePrcor(MSG_LBUTTON, 55, 175);
    assert(layout_saves == 1 && g_needs_redraw && launches == 0);
    assert(g_icon_slots[0] == 1 && g_icon_slots[1] == 0);
    assert(!g_dragging_icon && !g_icon_drag_moved && g_drag_icon == -1);
    reset();
    click();
    // The release can be the first report past the drag threshold.
    desktop_MessagePrcor(MSG_LBUTTON_PRESS, 55, 175);
    desktop_MessagePrcor(MSG_LBUTTON, 55, 65);
    assert(layout_saves == 1 && g_needs_redraw && launches == 0);
    reset();
    click();
    assert(!g_needs_redraw && layout_saves == 0);
    reset();
    configured_timeout = 1;
    load_mouse_settings();
    assert(g_double_click_ns == XJ380_MOUSE_DOUBLE_CLICK_MIN_MS * 1000000ULL);
    configured_timeout = 99999;
    load_mouse_settings();
    assert(g_double_click_ns == XJ380_MOUSE_DOUBLE_CLICK_MAX_MS * 1000000ULL);
    configured_timeout = 900;
    load_mouse_settings();
    reset();
    click();
    now_ns += 700000000ULL;
    click();
    assert(launches == 1); // Updated user preferences still take effect.
}
"""


class DesktopClickTests(unittest.TestCase):
    def test_double_clicks_do_not_read_settings_or_repaint_and_dragging_still_works(self):
        compiler = shutil.which("g++") or shutil.which("clang++")
        if not compiler:
            self.skipTest("A host C++ compiler is required")
        source = (ROOT / "user/desktop/desktop.cpp").read_text()
        selected = (
            "static void load_mouse_settings()",
            "static void reset_desktop_double_click()",
            "static void open_desktop_icon_on_double_click(",
            "static void begin_icon_drag(",
            "static void move_icon_drag(",
            "static bool end_icon_drag(",
            "static void desktop_MessagePrcor(",
        )
        with tempfile.TemporaryDirectory(prefix="xj380-desktop-clicks-") as directory:
            tmp = Path(directory)
            harness = tmp / "desktop_clicks.cpp"
            harness.write_text(PREFIX + "\n\n".join(function(source, name) for name in selected) + MAIN)
            binary = tmp / "desktop-clicks"
            subprocess.run(
                [compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT),
                 str(harness), "-o", str(binary)], check=True,
            )
            subprocess.run([str(binary)], check=True, timeout=10)


if __name__ == "__main__":
    unittest.main()
