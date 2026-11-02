"""Exercise the production graphics worker's raw-input dispatch and focus binding."""

from pathlib import Path
import os
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class GraphicsInputDispatchTests(unittest.TestCase):
    def test_ordered_focus_security_and_resync(self):
        source = (ROOT / "kmod/graphics/graphics.cpp").read_text()
        start = source.index("static void graphics_dispatch_input()")
        opening = source.index("{", start)
        depth = 1
        end = opening + 1
        while depth:
            depth += (source[end] == "{") - (source[end] == "}")
            end += 1
        dispatch = source[start:end]
        with tempfile.TemporaryDirectory(prefix="xj380-graphics-dispatch-") as directory:
            work = Path(directory)
            (work / "include/graphics").mkdir(parents=True)
            (work / "include/graphics/raw_input.h").symlink_to(ROOT / "include/graphics/raw_input.h")
            (work / "include/cpu").mkdir()
            (work / "include/cpu/lock.h").write_text("""#pragma once
#include <mutex>
struct spin_t { std::mutex gate; };
#define SPIN_INIT {}
inline void spin_lock(spin_t *lock) { lock->gate.lock(); }
inline void spin_unlock(spin_t *lock) { lock->gate.unlock(); }
""")
            harness = work / "dispatch.cpp"
            harness.write_text(r'''#include <graphics/raw_input.h>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <vector>
#include <string>
struct MouseState { int btn; void *sht_now; } ms_dec {};
struct Delivery { uint64_t value, sheet; };
static std::vector<Delivery> attempts, delivered;
static std::vector<std::string> trace;
static uint8_t buttons[2];
static bool permission_active, permission_transition;
static unsigned ime_resets, ime_polls, button_edges, resyncs, shortcut_services;
static uint64_t sheet() { return reinterpret_cast<uintptr_t>(ms_dec.sht_now); }
static void focus(uint64_t id) { ms_dec.sht_now = reinterpret_cast<void *>(static_cast<uintptr_t>(id)); }
static void graphics_permissions_poll()
{
    if (permission_transition) { graphics_input_reset(); permission_transition = false; }
}
static bool graphics_permissions_active() { return permission_active; }
static void keyboard_service_global_shortcuts() { ++shortcut_services; }
static unsigned char get_keyboard_input() { return 0; }
static void ime_reset_input() { ++ime_resets; }
static void graphics_ime_poll() { ++ime_polls; }
static void write_serial_fmt(const char *, ...) {}

// Hit testing and UI effects are dependencies of the worker, not part of this
// test. A mouse x value names its resolved sheet; modal UI consumes its clicks.
static void mouse_apply_input(const GraphicsRawInput &event)
{
    if (event.kind == GraphicsRawInputKind::Resync)
    {
        ++resyncs;
        buttons[0] = event.source_buttons[0]; buttons[1] = event.source_buttons[1];
        ms_dec.btn = buttons[0] | buttons[1];
        trace.push_back("resync");
        return;
    }
    const auto before = ms_dec.btn;
    buttons[event.source] = event.buttons;
    ms_dec.btn = buttons[0] | buttons[1];
    if (before != ms_dec.btn) ++button_edges;
    if (event.dx && ms_dec.btn && !permission_active) focus(event.dx);
    trace.push_back("mouse:" + std::to_string(sheet()));
}

// Match the real IME's stale-window gate. Record every worker submission so
// rejection cannot be mistaken for a silently retargeted delivery.
static void graphics_ime_dispatch_key(const ImeRawKey &key)
{
    attempts.push_back({key.value, key.sheet});
    if (!permission_active && key.sheet == sheet())
    {
        delivered.push_back({key.value, key.sheet});
        trace.push_back("key:" + std::to_string(key.value) + ":" + std::to_string(key.sheet));
    }
}
''' + dispatch + r'''
static void reset(uint64_t initial)
{
    permission_active = false; permission_transition = false;
    graphics_input_publish_mouse(0, 0, 0, 0, 0, initial);
    graphics_input_publish_mouse(0, 0, 0, 0, 1, initial);
    graphics_input_reset();
    focus(initial);
    graphics_dispatch_input();
    attempts.clear(); delivered.clear(); trace.clear();
}
static void key(uint64_t value, uint64_t captured)
{
    graphics_input_publish_key({1, value, captured, 0});
}
static void click(uint64_t target, uint64_t captured)
{
    graphics_input_publish_mouse(target, 0, 1, 0, 0, captured);
    graphics_input_publish_mouse(0, 0, 0, 0, 0, captured);
}
int main()
{
    reset(10);
    click(20, 10); key('a', 10); click(30, 10); key('b', 10);
    graphics_dispatch_input();
    assert(delivered.size() == 2 && delivered[0].sheet == 20 && delivered[1].sheet == 30);
    assert(delivered[0].value == 'a' && delivered[1].value == 'b');

    reset(10);
    key('c', 10); click(20, 10); key('d', 10);
    graphics_dispatch_input();
    assert(delivered.size() == 2 && delivered[0].sheet == 10 && delivered[1].sheet == 20);
    assert(trace.front() == "key:99:10"); // A later click cannot overtake an earlier key.

    reset(10);
    click(20, 10); graphics_dispatch_input();
    key('e', 10); focus(30); // An unrelated activation is not the earlier pointer transition.
    graphics_dispatch_input();
    assert(delivered.empty() && attempts.size() == 1 && attempts[0].sheet == 10);
    key('f', 30); graphics_dispatch_input();
    assert(delivered.size() == 1 && delivered[0].sheet == 30);

    reset(10);
    click(20, 10); graphics_dispatch_input();
    const unsigned old_resyncs = resyncs;
    graphics_input_publish_mouse(0, 0, 1, 0, 0, 10);
    graphics_input_reset(); key('g', 10);
    const unsigned old_edges = button_edges;
    graphics_dispatch_input();
    assert(resyncs == old_resyncs + 1 && button_edges == old_edges && ms_dec.btn == 1);
    assert(delivered.empty() && attempts.size() == 1 && attempts[0].sheet == 10);
    assert(sheet() == 20); // Resync updates levels without creating a focus-changing click.

    reset(10);
    const unsigned before_ime = ime_polls;
    const unsigned before_shortcuts = shortcut_services;
    click(20, 10); key('h', 10);
    permission_active = permission_transition = true;
    graphics_dispatch_input();
    assert(delivered.empty() && attempts.empty() && sheet() == 10 && ime_polls == before_ime);
    assert(shortcut_services == before_shortcuts);
    click(20, 10); key('i', 10); graphics_dispatch_input();
    assert(delivered.empty() && attempts.empty() && sheet() == 10 && ime_polls == before_ime);
    assert(shortcut_services == before_shortcuts);
    key('j', 10);
    permission_active = false; permission_transition = true;
    graphics_dispatch_input();
    assert(delivered.empty() && attempts.empty());
    assert(shortcut_services == before_shortcuts + 1);
    key('k', 10); graphics_dispatch_input();
    assert(delivered.size() == 1 && delivered[0].value == 'k');

    reset(10);
    graphics_input_publish_mouse(20, 0, 1, 0, 0, 10);
    graphics_input_publish_mouse(0, 0, 1, 0, 1, 10); // Same aggregate level, no new pointer epoch.
    key('l', 10);
    graphics_input_publish_mouse(0, 0, 0, 0, 0, 10);
    graphics_input_publish_mouse(0, 0, 0, 0, 1, 10);
    key('m', 10); graphics_dispatch_input();
    assert(delivered.size() == 2 && delivered[0].sheet == 20 && delivered[1].sheet == 20);
    std::puts("Ordered worker focus mapping, stale gating, resync and modal isolation PASS");
}
''')
            executable = work / "dispatch"
            subprocess.run([os.environ.get("CXX", "g++"), "-std=c++17", "-O1", "-g", "-pthread",
                            "-fno-pie", "-no-pie", "-fsanitize=address,undefined", "-fno-omit-frame-pointer",
                            "-I" + str(work / "include"), str(harness), str(ROOT / "graphics/raw_input.cpp"),
                            "-o", str(executable)], check=True, timeout=45)
            subprocess.run([str(executable)], check=True, timeout=15, env={**os.environ,
                           "ASAN_OPTIONS": "detect_leaks=0:halt_on_error=1",
                           "UBSAN_OPTIONS": "halt_on_error=1:print_stacktrace=1"})


if __name__ == "__main__":
    unittest.main()
