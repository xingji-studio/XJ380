"""Verify native browser search controls and cookies in a disposable QEMU image.

The local server checks the requests produced by real GUI events, Unicode input,
kernel clipboard delivery, GET serialization, redirect cookies and link navigation.
--live additionally attempts verified HTTPS to the real Baidu site; a network
failure or a security challenge is reported independently of local test success.
--live-relay uses an optional Windows CONNECT tunnel for those same guest TLS
connections, preserving the real server certificate, SNI and HTTP response.
"""
import argparse
import html
import http.server
import json
import os
from pathlib import Path
import subprocess
import struct
import tempfile
import threading
import time
import urllib.parse

from run_browser_qemu import capture
from run_native_ext4_qemu import ROOT, ninja_command, run


QUERY = "星际工作室 +&"
SECOND_QUERY = "第二次搜索"
SNAPSHOTS = {"forms-input", "forms-results", "forms-article", "forms-page-two"}


class SearchPeer(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, *_):
        pass

    def do_GET(self):
        parsed = urllib.parse.urlsplit(self.path)
        query = urllib.parse.parse_qs(parsed.query, keep_blank_values=True)
        cookies = self.headers.get("Cookie", "")
        self.server.requests.append({"path": self.path, "query": query, "cookie": cookies,
                                     "host": self.headers.get("Host"), "method": self.command})
        headers = []
        status = 200
        if parsed.path == "/ready":
            body = "ready"
        elif parsed.path == "/":
            headers = [("Set-Cookie", "session=browser-search; Path=/; HttpOnly; SameSite=Lax"),
                       ("Set-Cookie", "not-for-search=secret; Path=/private"),
                       ("Set-Cookie", "secure-only=secret; Path=/; Secure")]
            body = search_page("", "Native search form")
        elif parsed.path == "/search":
            if "session=browser-search" not in cookies:
                status, body = 403, "Missing session cookie"
            else:
                status, body = 302, ""
                headers = [("Location", "/results?" + parsed.query),
                           ("Set-Cookie", "redirect=accepted; Path=/; HttpOnly"),
                           ("Set-Cookie", "other=second-header; Path=/; SameSite=Strict")]
        elif parsed.path == "/results":
            if "session=browser-search" not in cookies or "redirect=accepted" not in cookies:
                status, body = 403, "Missing redirect cookie"
            else:
                word = query.get("wd", [""])[0]
                page = 2 if query.get("pn") == ["10"] else 1
                next_query = urllib.parse.urlencode({"wd": word, "ie": "utf-8", "pn": "10"})
                body = search_page(word, f"Search results page {page}")
                body = body.replace("</body>", '<p><a id="result" href="/article">Open first result</a></p>'
                                    '<p><a id="next" href="/results?' + html.escape(next_query, quote=True) +
                                    '">Next page</a></p></body>')
        elif parsed.path == "/article":
            status = 200 if "session=browser-search" in cookies else 403
            body = "<!doctype html><html><body><h1>Article opened</h1><p>Search result content.</p></body></html>"
        else:
            status, body = 404, "Missing fixture"
        encoded = body.encode("utf-8")
        self.send_response(status)
        self.send_header("Content-Type", "text/html; charset=utf-8")
        self.send_header("Content-Length", str(len(encoded)))
        self.send_header("Cache-Control", "no-store")
        for name, value in headers:
            self.send_header(name, value)
        self.end_headers()
        self.wfile.write(encoded)


def search_page(value, title):
    return '''<!doctype html><html lang="zh-CN"><head><meta charset="utf-8"><title>Native search</title>
<style>body{margin:32px;background:white;color:#192842;font-size:18px}h1{font-size:26px}
input{font-size:18px}#kw{width:480px;height:38px}#su{width:130px;height:38px}</style></head><body>
<h1>''' + html.escape(title) + '''</h1><p>Chinese input, GET form and cookie regression</p>
<form id="search" action="/search?discard=old"><input type="hidden" name="ie" value="utf-8">
<input type="hidden" name="token" value="hidden +&amp;"><input disabled name="disabled" value="omit">
<input id="kw" name="wd" value="''' + html.escape(value, quote=True) + '''" maxlength="255">
<input id="su" type="submit" name="go" value="搜索"></form></body></html>'''


def verify_requests(requests):
    searches = [request for request in requests if request["path"].split("?", 1)[0] == "/search"]
    assert len(searches) == 2, searches
    for request, expected in zip(searches, (QUERY, SECOND_QUERY)):
        assert request["method"] == "GET", request
        assert request["query"].get("wd") == [expected], request
        assert request["query"].get("ie") == ["utf-8"], request
        assert request["query"].get("token") == ["hidden +&"], request
        assert request["query"].get("go") == ["搜索"], request
        assert "discard" not in request["query"] and "disabled" not in request["query"], request
        assert "session=browser-search" in request["cookie"], request
    results = [request for request in requests if request["path"].startswith("/results?")]
    assert results and any(request["query"].get("pn") == ["10"] for request in results), results
    assert all("redirect=accepted" in request["cookie"] and "other=second-header" in request["cookie"]
               for request in results), results
    assert any(request["path"] == "/article" for request in requests), requests
    assert not any("not-for-search=" in request["cookie"] or "secure-only=" in request["cookie"]
                   for request in requests), requests


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--live", action="store_true", help="also attempt real verified HTTPS Baidu browsing")
    parser.add_argument("--live-http", action="store_true", help="start the real-site test at the explicit HTTP URL")
    parser.add_argument("--live-relay", action="store_true", help="use the Windows CONNECT transport for live Baidu")
    parser.add_argument("--skip-build", action="store_true", help="use already built browser dependencies")
    args = parser.parse_args()
    args.live = args.live or args.live_relay or args.live_http
    work = Path(tempfile.mkdtemp(prefix="xj380-browser-forms-qemu-"))
    print("Browser forms QEMU workspace:", work, flush=True)
    if not args.skip_build:
        run("ninja", "-f", "build.ninja", "out/browser.elf", "out/kernel.krl", "out/graphics.sys", "-j8", cwd=ROOT)
    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), SearchPeer)
    server.daemon_threads = True
    server.requests = []
    threading.Thread(target=server.serve_forever, daemon=True).start()
    relay = None
    try:
        if args.live_relay:
            from browser_tls_relay import VerifiedTlsRelay
            relay = VerifiedTlsRelay()
            command = ninja_command("out/browser/browser_http_bridge.o")
            command[command.index("-c") + 1] = str(ROOT / "tests/browser_forms_tls_transport.cpp")
            command[command.index("-o") + 1] = str(work / "transport.o")
            command[command.index("-MF") + 1] = str(work / "transport.d")
            run(*command, f"-DBROWSER_FORMS_TLS_RELAY_PORT={relay.port}", cwd=ROOT)
        command = ninja_command("out/browser/browser_app.o")
        command[command.index("-c") + 1] = str(ROOT / "tests/browser_forms_runtime_probe.cpp")
        command[command.index("-o") + 1] = str(work / "probe.o")
        command[command.index("-MF") + 1] = str(work / "probe.d")
        defines = [f"-DBROWSER_FORMS_PORT={server.server_port}"] + (["-DBROWSER_FORMS_LIVE=1"] if args.live else [])
        if args.live_http: defines += ["-DBROWSER_FORMS_LIVE_HTTP=1"]
        run(*command, *defines, cwd=ROOT)
        command = ninja_command("out/browser.elf")
        command[command.index("-o") + 1] = str(work / "probe.elf")
        command[command.index("out/browser/browser_app.o")] = str(work / "probe.o")
        command += ["--wrap=xapi_ImeSetContext"]
        if relay is not None:
            command += ["--wrap=xapi_NetConnect", str(work / "transport.o")]
        if "$(cat" in command:
            index = command.index("$(cat")
            assert command[index + 1] == "out/browser-builtins.path)"
            command[index:index + 2] = [(ROOT / "out/browser-builtins.path").read_text().strip()]
        run(*command, cwd=ROOT)
        disk = work / "system.img"
        run("cp", "--reflink=auto", "--sparse=always", "--", ROOT / "XJ380.img", disk)
        image = str(disk) + "@@1048576"
        # Match the x86_64 UserInfo ABI in include/user/user.h. Only the clone
        # receives these disposable accounts; authenticate through the real API.
        def account(name, user_type, password):
            return struct.pack("<64si7?5xQQi64s4x", name.encode(), user_type, *([True] * 7),
                               0, 0, 0, password.encode())

        registry = work / "usereg.dat"
        registry.write_bytes(struct.pack("<i4x", 2) + account("Root", 0, "") +
                             account("browserprobe", 2, "FormsProbe123") + bytes(168 * 126))
        assert registry.stat().st_size == 8 + 168 * 128
        for source, target in ((ROOT / "out/kernel.krl", "::/system/kernel.krl"),
                               (work / "probe.elf", "::/apps/system/login/login.elf"),
                               (ROOT / "graphics/icon/browser.png", "::/system/resources/icon/browser.png"),
                               (registry, "::/system/config/usereg.dat")):
            run("mcopy", "-o", "-i", image, source, target)
        if args.live:
            trust = Path("/etc/ssl/certs/ca-certificates.crt")
            if not trust.is_file():
                raise AssertionError("Live HTTPS verification requires the host system CA bundle")
            run("mcopy", "-o", "-i", image, trust, "::/etc/ssl/certs/ca-certificates.crt")
        for module in sorted((ROOT / "out").glob("*.sys")):
            run("mcopy", "-o", "-i", image, module, "::/system/mod/" + module.name)
        serial = work / "serial.log"
        command = ["qemu-system-x86_64", "-machine", "q35", "-cpu", "max", "-m", "1024", "-smp", "4",
                   "-bios", str(ROOT / "OVMF.fd"), "-display", "none", "-monitor", "stdio", "-no-reboot",
                   "-serial", "file:" + str(serial), "-nic", "user,model=e1000",
                   "-drive", f"if=none,id=system,format=raw,file={disk},cache=writeback",
                   "-device", "ahci,id=ahci", "-device", "ide-hd,bus=ahci.0,drive=system,bootindex=0"]
        (work / "command.json").write_text(json.dumps(command, indent=2) + "\n")
        snapshots = set()
        with (work / "qemu.log").open("w") as output:
            process = subprocess.Popen(command, stdin=subprocess.PIPE, stdout=output, stderr=output, text=True,
                                       cwd=ROOT, env={**os.environ, "TMPDIR": str(work)})
            start, entered = time.monotonic(), False
            try:
                while process.poll() is None and time.monotonic() - start < (480 if args.live else 240):
                    content = serial.read_text(errors="replace") if serial.exists() else ""
                    assert "Page fault virtual address (cr2)" not in content, content[-14000:]
                    assert "sys_exit: Thread login exit with code 134." not in content, content[-14000:]
                    assert "Failed to load kernel module: graphics" not in content, content[-14000:]
                    if not entered and time.monotonic() - start > 8:
                        process.stdin.write("sendkey ret\n"); process.stdin.flush(); entered = True
                    for line in content.splitlines():
                        if "BROWSER_FORMS SNAPSHOT " in line:
                            name = line.split("BROWSER_FORMS SNAPSHOT ", 1)[1].strip()
                            if name not in snapshots:
                                time.sleep(0.2)
                                capture(process, work, name)
                                snapshots.add(name)
                    if "BROWSER_FORMS COMPLETE" in content:
                        break
                    time.sleep(0.1)
                else:
                    raise AssertionError("Browser forms probe did not finish: " + str(serial))
                assert "BROWSER_FORMS COMPLETE failures=0" in content, content[-24000:]
                assert "BROWSER_FORMS FAIL" not in content, content[-24000:]
                assert SNAPSHOTS <= snapshots, snapshots
                verify_requests(server.requests)
                process.stdin.write("quit\n"); process.stdin.flush(); process.wait(timeout=10)
                assert process.returncode == 0
            finally:
                if process.poll() is None:
                    process.kill(); process.wait(timeout=5)
        live = [line.split("BROWSER_FORMS LIVE ", 1)[1] for line in content.splitlines()
                if "BROWSER_FORMS LIVE " in line]
        result = {"result": "PASS", "scope": "local search, Unicode controls, clipboard, cookies and navigation",
                  "passes": content.count("BROWSER_FORMS PASS"), "failures": 0,
                  "requests": len(server.requests), "serial": str(serial), "snapshots": sorted(snapshots),
                  "live_baidu": {"requested": args.live, "complete": "complete" in live,
                                 "entry_url": "http://www.baidu.com/" if args.live_http else "https://www.baidu.com/",
                                 "transport": "Windows loopback CONNECT, guest-verified TLS" if relay else "direct",
                                 "observations": live}, "stopped_via_host_quit": True}
        (work / "result.json").write_text(json.dumps(result, ensure_ascii=False, indent=2) + "\n")
        print(json.dumps(result, ensure_ascii=False, indent=2), flush=True)
    finally:
        (work / "requests.json").write_text(json.dumps(server.requests, ensure_ascii=False, indent=2) + "\n")
        server.shutdown()
        server.server_close()
        if relay is not None:
            relay.close()
            (work / "relay-events.json").write_text(json.dumps(relay.events, indent=2) + "\n")


if __name__ == "__main__":
    main()
