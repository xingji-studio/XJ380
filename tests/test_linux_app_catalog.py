#!/usr/bin/env python3
import ctypes
import os
from pathlib import Path
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]


class LinuxApp(ctypes.Structure):
    _fields_ = [("path", ctypes.c_char * 256), ("name", ctypes.c_char * 512),
                ("default_name", ctypes.c_char * 512), ("keywords", ctypes.c_char * 1024)]


class LinuxCatalogTests(unittest.TestCase):
    def test_catalog_xdg_precedence_visibility_and_icons(self):
        with tempfile.TemporaryDirectory(prefix="xj380-catalog-") as temporary:
            folder = Path(temporary)
            shared = folder / "catalog.so"
            subprocess.run(["c++", "-std=c++11", "-shared", "-fPIC", "-o", shared,
                            ROOT / "user/launcher/linux_apps.cpp"], check=True)
            catalog = ctypes.CDLL(str(shared))
            scan = catalog.launcher_linux_apps
            scan.argtypes = [ctypes.c_char_p] * 4 + [ctypes.c_int, ctypes.POINTER(ctypes.c_size_t)]
            scan.restype = ctypes.POINTER(LinuxApp)
            icon = catalog.launcher_linux_icon
            icon.argtypes = [ctypes.c_size_t]
            icon.restype = ctypes.c_char_p
            user, local, system = folder / "home", folder / "custom", folder / "system"
            data = user / ".local/share"

            def entry(root, name, options):
                file = root / "applications" / (name + ".desktop")
                file.parent.mkdir(parents=True, exist_ok=True)
                file.write_text("[Desktop Entry]\n" + options, encoding="utf-8")

            valid = "Type=Application\nName=Early\nExec=/bin/sh %f\n"
            entry(system, "same", valid)
            entry(data, "same", "Hidden=true\n")
            entry(system, "nested/test", valid)
            entry(local, "nested-test", valid.replace("Early", "Deferred") +
                  "Name[zh]=工具\nName[zh_CN]=桌面工具\nName[zh_TW]=桌面程式\n"
                  "Keywords=probe;\nKeywords[zh]=工具;\nIcon=catalog-icon\nTryExec=sh\n")
            entry(local, "badescape", valid + "Name[zh]=工具\nName[zh_CN]=wrong\\q\n")
            entry(system, "none", valid + "NoDisplay=true\n")
            entry(system, "other", valid + "OnlyShowIn=GNOME;\n")
            entry(system, "ours", valid + "OnlyShowIn=GNOME;XJ380;\n")
            entry(system, "notours", valid + "NotShowIn=XJ380;\n")
            entry(system, "dbus", valid + "DBusActivatable=true\n")
            entry(system, "missing", valid + "TryExec=/does/not/exist\n")
            entry(system, "badexec", valid.replace("%f", "%Z"))
            entry(system, "toolarge", valid + "#" * 16384)
            os.mkfifo(system / "applications/fifo.desktop")
            (system / "applications/loop").symlink_to(system / "applications", target_is_directory=True)
            (system / "applications/linked.desktop").symlink_to(system / "applications/ours.desktop")
            icon_file = system / "icons/hicolor/32x32/apps/catalog-icon.png"
            icon_file.parent.mkdir(parents=True)
            icon_file.write_bytes(bytes.fromhex("89504e470d0a1a0a0000000d494844520000002000000020") + bytes(9))
            count = ctypes.c_size_t()
            apps = scan(os.fsencode(user), b"relative-dir", os.fsencode(f"relative:{local}:{system}:{system}/"),
                        b"/bin", 0, ctypes.byref(count))
            found = {Path(os.fsdecode(apps[i].path)).name: i for i in range(count.value)}
            self.assertEqual(set(found), {"nested-test.desktop", "badescape.desktop", "ours.desktop", "linked.desktop"})
            selected = apps[found["nested-test.desktop"]]
            self.assertEqual(selected.name.decode(), "桌面工具")
            self.assertEqual(selected.default_name, b"Deferred")
            self.assertEqual(selected.keywords.decode(), "工具;")
            self.assertEqual(apps[found["badescape.desktop"]].name.decode(), "工具")
            self.assertEqual(icon(found["nested-test.desktop"]), os.fsencode(icon_file))
            self.assertIsNone(icon(found["ours.desktop"]))

            override = folder / "new-data-home"
            entry(override, "personal", valid)
            apps = scan(os.fsencode(user), os.fsencode(override), os.fsencode(system), b"/bin", 1,
                        ctypes.byref(count))
            self.assertIn(b"personal.desktop", [apps[i].path.split(b"/")[-1] for i in range(count.value)])
            self.assertIn(b"same.desktop", [apps[i].path.split(b"/")[-1] for i in range(count.value)])
