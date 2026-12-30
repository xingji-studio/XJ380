"""Pass Workstation's current Windows console size to a powered-off XJ380 VM."""

import argparse
import ctypes
from ctypes import wintypes
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile


def console_size():
    user = ctypes.windll.user32
    user.SetProcessDPIAware()
    callback = ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)
    user.EnumWindows.argtypes = [callback, wintypes.LPARAM]
    user.EnumChildWindows.argtypes = [wintypes.HWND, callback, wintypes.LPARAM]
    user.GetClassNameW.argtypes = user.GetWindowTextW.argtypes = [wintypes.HWND, wintypes.LPWSTR, ctypes.c_int]
    user.GetClientRect.argtypes = [wintypes.HWND, ctypes.POINTER(wintypes.RECT)]
    user.IsWindowVisible.argtypes = [wintypes.HWND]
    sizes = []

    @callback
    def pane(hwnd, _):
        # GuestWindow and MKSEmbedded only cover the existing guest image.
        # The containing ActiveX pane includes the usable letterbox area.
        # Powered-off tabs allocate that same rectangle to the status pane.
        name = ctypes.create_unicode_buffer(256)
        user.GetClassNameW(hwnd, name, len(name))
        if (name.value.startswith("AtlAxWin") or name.value == "CVMUIStatusPane") and user.IsWindowVisible(hwnd):
            rect = wintypes.RECT()
            if user.GetClientRect(hwnd, ctypes.byref(rect)) and 0 < rect.right <= 16384 and 0 < rect.bottom <= 16384:
                sizes.append((rect.right, rect.bottom))
        return True

    @callback
    def window(hwnd, _):
        if user.IsWindowVisible(hwnd):
            title = ctypes.create_unicode_buffer(512)
            user.GetWindowTextW(hwnd, title, len(title))
            if title.value.endswith("VMware Workstation"):
                user.EnumChildWindows(hwnd, pane, 0)
        return not sizes

    user.EnumWindows(window, 0)
    return max(sizes, key=lambda size: size[0] * size[1], default=None)


def update_viewport(vmx, size):
    # Preserve the original encoding and all adapter, disk and identity fields.
    # A missing console removes the previous measurement on the next launch.
    if vmx.suffix.lower() != ".vmx" or vmx.is_symlink():
        raise ValueError("Expected a local .vmx file")

    def check_idle():
        if any(vmx.parent.glob("*.lck")) or any(vmx.parent.glob("*.vmss")):
            raise RuntimeError("The VM is locked or suspended. Power it off before measuring again.")

    check_idle()
    original = vmx.read_bytes()
    content = re.sub(rb"(?im)^[ \t]*guestinfo\.xj380\.viewport[ \t]*=.*(?:\n|$)", b"", original)
    if size:
        newline = b"\r\n" if b"\r\n" in original else b"\n"
        if content and not content.endswith(b"\n"):
            content += newline
        content += b'guestinfo.xj380.viewport = "%dx%d"' % size + newline
    if content == original:
        return
    with tempfile.NamedTemporaryFile(dir=vmx.parent, delete=False) as temp:
        temp.write(content)
    try:
        check_idle()
        if vmx.read_bytes() != original:
            raise RuntimeError("The VM configuration changed during measurement.")
        os.replace(temp.name, vmx)
    finally:
        Path(temp.name).unlink(missing_ok=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("vmx", type=Path, nargs="?", help="omit to measure without editing a VM")
    parser.add_argument("--start", action="store_true", help="start this VM in the Workstation GUI after updating")
    args = parser.parse_args()
    if os.name != "nt" or (args.start and not args.vmx):
        parser.error("Run with Windows Python and supply a VMX when using --start")
    size = console_size()
    print("Workstation console %dx%d" % size if size else "No console found. Using guest detection.")
    if args.vmx:
        update_viewport(args.vmx, size)
        if args.start:
            vmrun = shutil.which("vmrun.exe") or (
                Path(os.environ["ProgramFiles(x86)"]) / "VMware/VMware Workstation/vmrun.exe"
            )
            subprocess.run([vmrun, "-T", "ws", "start", args.vmx.resolve(), "gui"], check=True)


if __name__ == "__main__":
    main()
