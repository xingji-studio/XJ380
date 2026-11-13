"""Exercise the keyboard shortcut state machine and deferred launch on the host."""

import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]

HARNESS = r"""
#include <cassert>
#include <cstdint>
#include <cstddef>
#include <cstring>

struct { bool shift, ctrl, alt, win; } kb_fifo;
enum { XUT_Root, XUT_User };
struct { int user_type; } user = {XUT_User};
static auto *current_user = &user;
static bool session_ready = true;
static bool user_session_is_ready() { return session_ready; }
static bool permission_modal;
static bool in_worker;
struct spin_t { bool held; };
#define SPIN_INIT spin_t{}
static void spin_lock(spin_t *lock) { assert(!lock->held); lock->held = true; }
static void spin_unlock(spin_t *lock) { assert(lock->held); lock->held = false; }
static bool graphics_permissions_active() { return permission_modal; }
static void *xwmii, *sht_img;
static int launches, run_dialogs, desktops, launchers, screenshots, switches;
static bool overlay_available = true;
static unsigned overlay_requests;
static bool serial_overlay_request_toggle()
{
    if (!overlay_available) return false;
    ++overlay_requests;
    return true;
}
static int xj380_launch_control_center(void *parent, char **argv)
{
    assert(parent == nullptr && argv == nullptr);
    return ++launches;
}
static void create_user_process_from_file(char *, void *, char **);
static bool focus_window_by_exe_path(void *, void *, const char *);
static void create_user_process_singleton_from_file(char *, void *, char **);
static void alt_tab_preview_next(void *, void *) { ++switches; }
static void toggle_show_desktop(void *, void *);
"""

WORKER_STUBS = r"""
static void worker_only() { assert(in_worker && !kb_action_lock.held); }
static void create_user_process_from_file(char *, void *, char **) { worker_only(); ++run_dialogs; }
static bool focus_window_by_exe_path(void *, void *, const char *) { worker_only(); return false; }
static void create_user_process_singleton_from_file(char *path, void *, char **)
{
    worker_only();
    if (strstr(path, "launcher")) ++launchers;
    else { assert(strstr(path, "snippingtool")); ++screenshots; }
}
static void toggle_show_desktop(void *, void *) { worker_only(); ++desktops; }
"""

SCENARIOS = r"""
static bool key(bool usb, uint8_t code, bool pressed, bool extended = false)
{
    auto shortcut = usb ? keyboard_usb_global_shortcut_key(code)
                        : keyboard_ps2_global_shortcut_key(code, extended);
    return keyboard_handle_global_shortcut_key(shortcut, pressed);
}

static void check_overlay_shortcut(bool usb)
{
    uint8_t letter = usb ? KB_USB_L_USAGE : KB_PS2_L_MAKE_CODE;
    unsigned before = overlay_requests;
    // Ordinary L and incomplete combinations keep their normal down/up events.
    for (unsigned modifiers = 0; modifiers < 3; ++modifiers)
    {
        kb_fifo.ctrl = (modifiers & 1) != 0;
        kb_fifo.alt = (modifiers & 2) != 0;
        assert(!key(usb, letter, true));
        assert(!key(usb, letter, false));
    }
    kb_fifo.ctrl = kb_fifo.alt = false;
    assert(!key(usb, letter, true));
    kb_fifo.ctrl = kb_fifo.alt = true;
    assert(!key(usb, letter, true)); // Adding modifiers to a held L is not a press.
    assert(!key(usb, letter, false));
    assert(overlay_requests == before);

    assert(key(usb, letter, true));
    for (unsigned i = 0; i < 20; ++i) assert(key(usb, letter, true));
    assert(overlay_requests == before + 1);
    // Releasing modifiers first must not leak L repeats or an orphan key-up.
    kb_fifo.ctrl = kb_fifo.alt = false;
    assert(key(usb, letter, true));
    assert(key(usb, letter, false));
    assert(!key(usb, letter, true));
    assert(!key(usb, letter, false));
    assert(overlay_requests == before + 1);

    kb_fifo.ctrl = kb_fifo.alt = true;
    for (bool *extra : {&kb_fifo.shift, &kb_fifo.win})
    {
        *extra = true;
        assert(!key(usb, letter, true));
        assert(!key(usb, letter, false));
        *extra = false;
    }
    assert(overlay_requests == before + 1);

    // Separate presses remain separate requests even before the worker polls.
    for (unsigned i = 0; i < 2; ++i)
    {
        assert(key(usb, letter, true));
        assert(key(usb, letter, false));
    }
    assert(overlay_requests == before + 3);

    overlay_available = false;
    assert(!key(usb, letter, true));
    assert(!key(usb, letter, true));
    assert(!key(usb, letter, false));
    assert(overlay_requests == before + 3);
    overlay_available = true;

    // The diagnostic switch is also available on the login/installer surface.
    session_ready = false;
    user.user_type = XUT_Root;
    assert(key(usb, letter, true));
    assert(key(usb, letter, false));
    session_ready = true;
    user.user_type = XUT_User;
    assert(overlay_requests == before + 4);

    permission_modal = true;
    assert(key(usb, letter, true));
    assert(overlay_requests == before + 4);
    permission_modal = false;
    kb_fifo.ctrl = kb_fifo.alt = true;
    assert(key(usb, letter, true)); // Held across the dialog: consume, never replay.
    assert(key(usb, letter, false));
    assert(overlay_requests == before + 4);
    assert(key(usb, letter, true));
    assert(key(usb, letter, false));
    assert(overlay_requests == before + 5);
    kb_fifo.ctrl = kb_fifo.alt = false;
}

int main()
{
    for (bool usb : {false, true})
    {
        check_overlay_shortcut(usb);
        uint8_t left = usb ? KB_USB_LEFT_GUI_USAGE : KB_PS2_LEFT_WIN_MAKE_CODE;
        uint8_t right = usb ? KB_USB_RIGHT_GUI_USAGE : KB_PS2_RIGHT_WIN_MAKE_CODE;
        auto win = [&](uint8_t code, bool pressed) { assert(key(usb, code, pressed, true)); };
        auto poll = [] { in_worker = true; keyboard_service_global_shortcuts(); in_worker = false; };

        for (uint8_t code : {left, right})
        {
            int before = launches;
            win(code, true);
            for (int i = 0; i < 20; ++i) win(code, true);
            poll();
            assert(launches == before && kb_fifo.win);
            win(code, false);
            assert(launches == before && !kb_fifo.win);
            poll();
            assert(launches == before + 1);
            poll();
            win(code, false);
            poll();
            assert(launches == before + 1);
        }

        int before = launches;
        win(left, true);
        win(right, true);
        win(left, false);
        poll();
        assert(kb_fifo.win && launches == before);
        win(right, false);
        poll();
        assert(!kb_fifo.win && launches == before + 1);

        // Existing shortcuts still fire once, and their Win release does not launch.
        int codes[] = {usb ? KB_USB_R_USAGE : KB_PS2_R_MAKE_CODE,
                           usb ? KB_USB_D_USAGE : KB_PS2_D_MAKE_CODE,
                           usb ? KB_USB_SPACE_USAGE : KB_PS2_SPACE_MAKE_CODE,
                           usb ? KB_USB_S_USAGE : KB_PS2_S_MAKE_CODE};
        int *counts[] = {&run_dialogs, &desktops, &launchers, &screenshots};
        for (int i = 0; i < 4; ++i)
        {
            before = launches;
            int actions = *counts[i];
            win(left, true);
            kb_fifo.shift = i == 3;
            assert(key(usb, codes[i], true));
            assert(key(usb, codes[i], true));
            assert(*counts[i] == actions); // IRQ context cannot launch or touch windows.
            // Releasing Win first must still suppress the standalone action.
            win(left, false);
            key(usb, codes[i], false);
            kb_fifo.shift = false;
            poll();
            assert(*counts[i] == actions + 1);
            assert(launches == before);
        }

        // Distinct presses are retained even when the worker has not polled.
        int runs = run_dialogs;
        for (unsigned i = 0; i < kb_action_capacity + 2; ++i)
        {
            win(left, true);
            assert(key(usb, codes[0], true));
            key(usb, codes[0], false);
            win(left, false);
        }
        assert(run_dialogs == runs);
        poll();
        assert(run_dialogs == runs + int(kb_action_capacity));
        poll();
        assert(run_dialogs == runs + int(kb_action_capacity));

        // Any other key cancels a bare Win tap, even an unassigned combination.
        before = launches;
        win(left, true);
        assert(!key(usb, usb ? 0x04 : 0x1e, true));
        key(usb, usb ? 0x04 : 0x1e, false);
        win(left, false);
        poll();
        assert(launches == before);
        for (bool *modifier : {&kb_fifo.shift, &kb_fifo.ctrl, &kb_fifo.alt})
        {
            *modifier = true;
            win(left, true);
            win(left, false);
            *modifier = false;
            poll();
            assert(launches == before);
        }

        // Requests on the login screen are discarded, never replayed after login.
        session_ready = false;
        win(left, true);
        win(left, false);
        poll();
        session_ready = true;
        poll();
        assert(launches == before);
        user.user_type = XUT_Root;
        win(right, true);
        win(right, false);
        poll();
        user.user_type = XUT_User;
        poll();
        assert(launches == before);

        // A permission dialog consumes shortcuts, including the later Win
        // release, so consent cannot trigger an application launch underneath.
        permission_modal = true;
        int runs_before = run_dialogs;
        win(left, true);
        assert(key(usb, codes[0], true));
        key(usb, codes[0], false);
        win(left, false);
        poll();
        permission_modal = false;
        poll();
        assert(run_dialogs == runs_before && launches == before);

        win(left, true);
        win(left, false);
        poll();
        assert(launches == before + 1);
    }
    assert(keyboard_ps2_global_shortcut_key(KB_PS2_LEFT_WIN_MAKE_CODE, false)
           == KeyboardGlobalShortcutNone);
}
"""


class KeyboardShortcutTests(unittest.TestCase):
    def test_shortcuts_and_deferred_control_center(self):
        compiler = shutil.which("c++")
        if compiler is None:
            self.skipTest("A host C++ compiler is required")
        source = (ROOT / "driver/ps2/keyboard.cpp").read_text(encoding="utf-8")

        def section(start, end):
            begin = source.index(start)
            return source[begin:source.index(end, begin)]

        actual = (
            section("static bool kb_win_r_down", "static uint8_t kb_ps2_pressed_values")
            + section("#define KB_PS2_TAB_MAKE_CODE", "struct keyboard_usb_repeat_slot")
            + section('extern "C" void keyboard_service_global_shortcuts()', "static void keyboard_update_modifier_state")
            + section("static void keyboard_launch_run_dialog()", 'extern "C" void xj380_graphics_keyboard_event')
        )
        with tempfile.TemporaryDirectory(prefix="xj380-keyboard-shortcuts-") as directory:
            harness = Path(directory) / "keyboard_shortcuts.cpp"
            binary = Path(directory) / "keyboard_shortcuts"
            harness.write_text(
                "#include <initializer_list>\n" + HARNESS + actual + WORKER_STUBS + SCENARIOS,
                encoding="utf-8",
            )
            subprocess.run(
                [compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror", str(harness), "-o", str(binary)],
                check=True,
            )
            subprocess.run([str(binary)], check=True, timeout=10)


if __name__ == "__main__":
    unittest.main()
