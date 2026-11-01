"""Exercise the real browser with local HTTP fixtures in a disposable FAT clone.

The browser's production startup, renderer, decoder, HTTP SDK and window APIs
are linked unchanged. The guest probe only drives the app's own methods. Screen
captures come from QEMU's monitor; the original disk image is never modified.
"""
import http.server
import binascii
import json
import os
from pathlib import Path
import subprocess
import struct
import tempfile
import threading
import time
import zlib

from run_native_ext4_qemu import ROOT, ninja_command, run


class BrowserPeer(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, *_):
        pass

    def do_GET(self):
        self.server.requests.append({"path": self.path, "host": self.headers.get("Host")})
        headers = {}
        status = 200
        if self.path == "/ready":
            body, content_type = b"ready", "text/plain"
        elif self.path == "/redirect":
            status = 302
            headers["Location"] = "/page?via=redirect"
            body, content_type = b"", "text/plain"
        elif self.path.startswith("/page"):
            self.server.versions += 1
            body = ("""<!doctype html><html><head><meta charset="utf-8"><title>Browser regression</title>
<base href="/assets/"><link rel="stylesheet" href="style.css"></head><body>
<h1>浏览器回归 Browser regression</h1><p>version-%d</p><img src="picture.svg" width="16" height="16">
<p>needle one</p><div style="height:300px"></div><p>needle two</p>
<div style="height:300px"></div><p>needle three</p><div style="height:300px"></div><p>needle four</p>
<div id="tail" style="height:120px;background:#00aa44">Page bottom</div>
</body></html>""" % self.server.versions).encode()
            content_type = 'text/html; charset="UTF-8"; example=quoted'
        elif self.path == "/assets/style.css":
            body = b"body{margin:0;background:white;color:#123456}h1{font-size:24px}p{font-size:16px}"
            content_type = "text/css"
        elif self.path == "/assets/picture.svg":
            body = b'<svg xmlns="http://www.w3.org/2000/svg" width="16" height="16"><rect width="16" height="16" fill="#1122cc"/></svg>'
            content_type = "image/svg+xml"
        elif self.path.startswith("/?query=one"):
            body, content_type = b"<html><body>root query</body></html>", "text/html"
        elif self.path == "/truncated":
            self.send_response(200)
            self.send_header("Content-Length", "100")
            self.send_header("Content-Type", "text/html")
            self.send_header("Connection", "close")
            self.end_headers()
            self.wfile.write(b"short")
            self.close_connection = True
            return
        elif self.path == "/slow":
            self.send_response(200)
            self.send_header("Content-Length", "100000")
            self.send_header("Content-Type", "text/html")
            self.end_headers()
            self.wfile.write(b"<html>")
            self.wfile.flush()
            time.sleep(8)
            self.close_connection = True
            return
        else:
            status, body, content_type = 404, b"missing", "text/plain"
        self.send_response(status)
        self.send_header("Content-Type", content_type)
        self.send_header("Content-Length", str(len(body)))
        for key, value in headers.items():
            self.send_header(key, value)
        self.end_headers()
        try:
            self.wfile.write(body)
            self.wfile.flush()
        except (BrokenPipeError, ConnectionResetError):
            pass


def ppm_to_png(source, destination):
    # QEMU screendump emits binary P6 with this three-line header. Keep the
    # fixture self-contained; an optional image package must not silently
    # turn a requested screenshot into an unchecked or missing artifact.
    magic, dimensions, maximum, pixels = source.read_bytes().split(b"\n", 3)
    if magic != b"P6" or maximum != b"255":
        raise ValueError("Unexpected QEMU screenshot format")
    width, height = map(int, dimensions.split())
    if len(pixels) != width * height * 3:
        raise OSError("QEMU screenshot is not complete yet")

    def chunk(kind, body):
        return struct.pack(">I", len(body)) + kind + body + struct.pack(">I", binascii.crc32(kind + body) & 0xffffffff)

    rows = b"".join(b"\0" + pixels[row * width * 3:(row + 1) * width * 3] for row in range(height))
    destination.write_bytes(
        b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)) +
        chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b""))


def capture(process, work, name):
    path = work / (name + ".ppm")
    process.stdin.write(f"screendump {path}\n")
    process.stdin.flush()
    for _ in range(40):
        if path.exists() and path.stat().st_size > 1000:
            try:
                ppm_to_png(path, work / (name + ".png"))
                return
            except OSError:
                pass
        time.sleep(0.05)
    raise AssertionError("QEMU did not produce a complete screenshot: " + str(path))


def main():
    work = Path(tempfile.mkdtemp(prefix="xj380-browser-qemu-"))
    print("Browser QEMU workspace:", work, flush=True)
    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), BrowserPeer)
    server.daemon_threads = True
    server.requests = []
    server.versions = 0
    threading.Thread(target=server.serve_forever, daemon=True).start()
    try:
        compile_command = ninja_command("out/browser/browser_app.o")
        compile_command[compile_command.index("-c") + 1] = str(ROOT / "tests/browser_runtime_probe.cpp")
        compile_command[compile_command.index("-o") + 1] = str(work / "probe.o")
        compile_command[compile_command.index("-MF") + 1] = str(work / "probe.d")
        run(*compile_command, f"-DBROWSER_PROBE_PORT={server.server_port}", cwd=ROOT)
        link_command = ninja_command("out/browser.elf")
        link_command[link_command.index("-o") + 1] = str(work / "probe.elf")
        link_command[link_command.index("out/browser/browser_app.o")] = str(work / "probe.o")
        link_command.append("--wrap=abort")
        link_command.append("--wrap=__cxa_throw")
        # Ninja's command includes a shell substitution for the builtins path;
        # ninja_command returns it tokenized, so replace that exact expression.
        if "$(cat" in link_command:
            index = link_command.index("$(cat")
            assert link_command[index + 1] == "out/browser-builtins.path)"
            link_command[index:index + 2] = [(ROOT / "out/browser-builtins.path").read_text().strip()]
        run(*link_command, cwd=ROOT)
        disk = work / "system.img"
        run("cp", "--reflink=auto", "--sparse=always", "--", ROOT / "XJ380.img", disk)
        image = str(disk) + "@@1048576"
        run("mcopy", "-o", "-i", image, ROOT / "out/kernel.krl", "::/system/kernel.krl")
        for module in sorted((ROOT / "out").glob("*.sys")):
            run("mcopy", "-o", "-i", image, module, "::/system/mod/" + module.name)
        run("mcopy", "-o", "-i", image, work / "probe.elf", "::/apps/system/login/login.elf")
        serial = work / "serial.log"
        command = ["qemu-system-x86_64", "-machine", "q35", "-cpu", "max", "-m", "1024", "-smp", "4",
                   "-bios", str(ROOT / "OVMF.fd"), "-display", "none", "-monitor", "stdio", "-no-reboot",
                   "-serial", "file:" + str(serial), "-nic", "user,model=e1000",
                   "-drive", f"if=none,id=system,format=raw,file={disk},cache=writeback",
                   "-device", "ahci,id=ahci", "-device", "ide-hd,bus=ahci.0,drive=system,bootindex=0"]
        (work / "command.json").write_text(json.dumps(command, indent=2) + "\n")
        with (work / "qemu.log").open("w") as output:
            process = subprocess.Popen(command, stdin=subprocess.PIPE, stdout=output, stderr=output, text=True,
                                       cwd=ROOT, env={**os.environ, "TMPDIR": str(work)})
            started = time.monotonic()
            entered = False
            snapshots = set()
            try:
                while process.poll() is None and time.monotonic() - started < 240:
                    content = serial.read_text(errors="replace") if serial.exists() else ""
                    assert "Page fault virtual address (cr2)" not in content, content[-12000:]
                    assert "sys_exit: Thread login exit with code 134." not in content, content[-12000:]
                    if not entered and time.monotonic() - started > 8:
                        process.stdin.write("sendkey ret\n")
                        process.stdin.flush()
                        entered = True
                    for name in ("page-top", "page-bottom", "final-page"):
                        if name not in snapshots and f"BROWSER_RUNTIME SNAPSHOT {name}" in content:
                            capture(process, work, name)
                            snapshots.add(name)
                    if "BROWSER_RUNTIME COMPLETE" in content:
                        break
                    time.sleep(0.1)
                else:
                    raise AssertionError("Browser probe did not complete: " + str(serial))
                time.sleep(2)
                content = serial.read_text(errors="replace")
                (work / "requests.json").write_text(json.dumps(server.requests, indent=2) + "\n")
                assert "BROWSER_RUNTIME COMPLETE failures=0" in content, content[-20000:]
                assert "BROWSER_RUNTIME FAIL" not in content, content[-20000:]
                assert "Page fault virtual address (cr2)" not in content, content[-12000:]
                assert len(snapshots) == 3, snapshots
                assert any(item["path"] == "/slow" for item in server.requests), server.requests
                assert all("#" not in item["path"] for item in server.requests), server.requests
                assert all(item["host"] == f"10.0.2.2:{server.server_port}" for item in server.requests), server.requests
                process.stdin.write("quit\n")
                process.stdin.flush()
                process.wait(timeout=10)
                assert process.returncode == 0
            finally:
                if process.poll() is None:
                    process.kill()
                    process.wait(timeout=5)
        result = {"result": "PASS", "passes": content.count("BROWSER_RUNTIME PASS"), "failures": 0,
                  "host_requests": len(server.requests), "serial": str(serial),
                  "snapshots": sorted(snapshots), "stopped_via_host_quit": True}
        (work / "result.json").write_text(json.dumps(result, indent=2) + "\n")
        print(json.dumps(result, indent=2), flush=True)
    finally:
        (work / "requests.json").write_text(json.dumps(server.requests, indent=2) + "\n")
        server.shutdown()
        server.server_close()


if __name__ == "__main__":
    main()
