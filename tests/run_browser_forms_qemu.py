"""Verify native browser search controls and cookies in a disposable QEMU image.

The local server checks the requests produced by real GUI events, Unicode input,
kernel clipboard delivery, GET serialization, redirect cookies and link navigation.
--live additionally attempts verified HTTPS to the real Baidu site; a network
failure or a security challenge is reported independently of local test success.
--live-relay uses an optional Windows CONNECT tunnel for those same guest TLS
connections, preserving the real server certificate, SNI and HTTP response.
--live-layout also checks native XINGJI body text layout and the real SVG next
arrow. Its feature observations remain separate from successful server paging.
"""
import argparse
import html
import http.server
import json
import os
from pathlib import Path
import shutil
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
SNAPSHOTS = {"forms-input", "forms-results", "forms-article", "forms-page-two", "js-form", "js-results"}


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
        elif parsed.path == "/js":
            body = javascript_search_page()
        elif parsed.path == "/css-paint":
            body = '''<!doctype html><html><head><style>
html,body{margin:0;min-height:480px;background:#0000ff}
div{position:absolute;height:80px;width:320px}
#paint-linear{left:32px;top:32px;background:linear-gradient(90deg in srgb,#ff0000,#0000ff)}
#paint-alpha{left:32px;top:136px;background:linear-gradient(90deg,rgba(255,0,0,0),#ff0000)}
#paint-radial{left:400px;top:32px;width:120px;height:120px;background:radial-gradient(in srgb circle at center,#ff0000,#0000ff)}
#paint-conic{left:560px;top:32px;width:120px;height:120px;background:conic-gradient(from 0deg,#ff0000 0deg,#0000ff 180deg,#ff0000 360deg)}
#paint-diagonal{left:32px;top:248px;width:120px;height:120px;background:linear-gradient(45deg in srgb,#ff0000,#0000ff)}
#paint-ellipse{left:184px;top:248px;width:240px;height:120px;background:radial-gradient(in srgb ellipse 100px 40px at center,#ff0000,#0000ff)}
#paint-large{left:456px;top:248px;width:120px;height:120px;background:linear-gradient(1e30deg,#ff0000,#0000ff)}
#paint-reference{left:608px;top:248px;width:120px;height:120px;background:linear-gradient(120deg,#ff0000,#0000ff)}
#paint-repeat-zero{left:32px;top:400px;width:160px;height:80px;background:repeating-linear-gradient(90deg,red 0px,white 0px,blue 0px)}
#paint-repeat-tiny{left:224px;top:400px;width:160px;height:80px;background:repeating-linear-gradient(90deg,red 0px,white .1px,blue .2px)}
#paint-repeat-negative{left:416px;top:400px;width:160px;height:80px;background:repeating-linear-gradient(90deg,red -8px,blue 0px)}
</style></head><body><div id="paint-linear"></div><div id="paint-alpha"></div>
<div id="paint-radial"></div><div id="paint-conic"></div><div id="paint-diagonal"></div>
<div id="paint-ellipse"></div><div id="paint-large"></div><div id="paint-reference"></div>
<div id="paint-repeat-zero"></div><div id="paint-repeat-tiny"></div><div id="paint-repeat-negative"></div></body></html>'''
        elif parsed.path == "/grid-layout":
            body = '''<!doctype html><html><head><style>
body{margin:0;background:white}.grid-fixture{display:grid;width:400px;margin:24px 32px}
.grid-fixture>div{min-width:0;height:40px}
#grid-fr{grid-template-columns:repeat(2,minmax(0,1fr));gap:12px}
#grid-a{background:#ff0000}#grid-b{background:#00ff00}#grid-c{background:#0000ff}#grid-d{background:#cc00ff}
#grid-span{grid-template-columns:100px 1fr 2fr;gap:10px}
#grid-full{grid-column:1/-1;background:#4488ff}#grid-fixed{background:#ffaa00}
#grid-double{grid-column:span 2;background:#22bb88}
</style></head><body><div id="grid-fr" class="grid-fixture"><div id="grid-a"></div><div id="grid-b"></div>
<div id="grid-c"></div><div id="grid-d"></div></div><div id="grid-span" class="grid-fixture">
<div id="grid-full"></div><div id="grid-fixed"></div><div id="grid-double"></div></div></body></html>'''
        elif parsed.path == "/js/math":
            body = '''<!doctype html><html><body><p id="math-status">waiting</p><p id="clock-status">waiting</p>
<p id="idle-status">waiting</p><p id="extended-math-status">waiting</p><script>
const positive = Math.tan(1e300), negative = Math.tan(-1e300);
const finite = Number.isFinite(positive) && Number.isFinite(negative);
const invalid = Number.isNaN(Math.tan(Infinity)) && Number.isNaN(Math.tan(-Infinity)) && Number.isNaN(Math.tan(NaN));
const zero = Object.is(Math.tan(-0), -0) && Object.is(Math.tan(0), 0);
const remainder = (1e300 % 7) === 1 && (-1e300 % 7) === -1;
const rounding = Math.floor(1.5) === 1 && Math.ceil(-1.5) === -1;
const arithmetic = Math.pow(4, .5) === 2 && Math.abs(Math.sqrt(1e300) / 1e150 - 1) < 1e-14;
document.getElementById("math-status").textContent =
    finite && invalid && zero && remainder && rounding && arithmetic ? "Math native bounded" : "Math native failed";
const extended = Math.abs(Math.log(Math.E) - 1) < 1e-14 && Math.abs(Math.exp(1) - Math.E) < 1e-14 &&
    Math.acos(1) === 0 && Math.atan2(0, -1) === Math.PI && Math.hypot(3, 4) === 5 &&
    Math.trunc(-1.9) === -1 && Number.isInteger(Math.trunc(1.9)) &&
    Math.abs(Math.log1p(Math.E - 1) - 1) < 1e-14 && Math.acosh(1) === 0 && Math.cosh(0) === 1;
document.getElementById("extended-math-status").textContent = extended ? "Extended math valid" : "Extended math failed";
const started = performance.now(); let current = started, samples = 0;
while (current <= started && samples++ < 20000) current = performance.now();
document.getElementById("clock-status").textContent = current > started ? "Clock advanced" : "Clock frozen";
requestIdleCallback(function (deadline) {
    let attempts = 0;
    while (deadline.timeRemaining() > 0 && attempts++ < 50000) {}
    document.getElementById("idle-status").textContent =
        deadline.timeRemaining() === 0 ? "Idle budget elapsed" : "Idle budget frozen";
});
</script></body></html>'''
        elif parsed.path == "/js/search":
            word = query.get("wd", [""])[0]
            expected = {"wd": [QUERY], "stamp": ["event:" + QUERY]}
            status = 200 if query == expected else 400
            body = ('<!doctype html><html><body><h1 id="js-result">JavaScript form submitted</h1>'
                    '<p>' + html.escape(word) + '</p><a id="js-open" href="/js/wrong">Open generated result</a>'
                    '<script>document.getElementById("js-open").addEventListener("click",function(event){'
                    'event.preventDefault();window.location.assign("/js/article");});</script></body></html>')
        elif parsed.path == "/js/article":
            body = '<!doctype html><html><body><h1 id="js-article">JavaScript result opened</h1></body></html>'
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


def javascript_search_page():
    # No input/form exists in the source HTML. The probe must operate the DOM
    # created by a real language runtime, including closures and delegated events.
    return '''<!doctype html><html><head><meta charset="utf-8"><title>JavaScript DOM search</title>
<style>body{margin:32px;background:white;color:#192842;font-size:18px}h1{font-size:26px}
input{font-size:18px}#js-kw{width:480px;height:38px}#js-su{width:130px;height:38px}</style></head>
<body><h1>JavaScript DOM search</h1><p id="js-ready">waiting</p><div id="js-mount"></div>
<p id="js-echo"></p><p><a id="js-cancel" href="/js/wrong">Cancel delegated default navigation</a></p>
<script>
(function () {
  const mount = document.getElementById("js-mount");
  const form = document.createElement("form");
  form.id = "js-form"; form.method = "get"; form.action = "/js/search";
  const fields = [ ["text", "wd", "js-kw"], ["hidden", "stamp", "js-stamp"],
                   ["submit", "", "js-su"] ];
  fields.forEach(function (field) {
    const control = document.createElement("input");
    control.type = field[0]; control.name = field[1]; control.id = field[2];
    if (field[0] === "submit") control.value = "脚本搜索";
    form.appendChild(control);
  });
  mount.appendChild(form);
  const input = document.getElementById("js-kw");
  const stamp = document.getElementById("js-stamp");
  ["click", "input", "submit"].forEach(function (type) {
    document.addEventListener(type, function () {
      throw new Error("expected fixture listener error: " + type);
    }, true);
  });
  input.addEventListener("input", function () {
    document.getElementById("js-echo").textContent = "input:" + input.value;
  });
  form.addEventListener("submit", function () { stamp.value = "event:" + input.value; });
  let clicks = 0;
  document.body.addEventListener("click", function (event) {
    if (event.target.id === "js-cancel") {
      event.preventDefault();
      document.getElementById("js-echo").textContent = "cancelled:" + (++clicks);
    }
  });
  document.addEventListener("DOMContentLoaded", function () {
    const ready = document.getElementById("js-ready");
    ready.textContent = "DOM ready"; ready.style.color = "#14802c";
  });
}());
</script></body></html>'''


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
    script_searches = [request for request in requests if request["path"].split("?", 1)[0] == "/js/search"]
    assert len(script_searches) == 1, script_searches
    assert script_searches[0]["query"] == {"wd": [QUERY], "stamp": ["event:" + QUERY]}, script_searches
    assert any(request["path"] == "/js/article" for request in requests), requests
    assert not any(request["path"] == "/js/wrong" for request in requests), requests


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--live", action="store_true", help="also attempt real verified HTTPS Baidu browsing")
    parser.add_argument("--live-http", action="store_true", help="start the real-site test at the explicit HTTP URL")
    parser.add_argument("--live-relay", action="store_true", help="use the Windows CONNECT transport for live Baidu")
    parser.add_argument("--live-layout", action="store_true",
                        help="also require real XINGJI body layout and clicking Baidu's actual SVG next arrow")
    parser.add_argument("--live-css", action="store_true",
                        help="also require native gradient pixels and real XINGJI sizes, logical spacing and CTA separation")
    parser.add_argument("--live-grid", action="store_true",
                        help="also require real XINGJI Grid tracks in actual wide and narrow native windows")
    parser.add_argument("--require-live", action="store_true", help="fail unless real Baidu input, results and pagination all complete")
    parser.add_argument("--skip-build", action="store_true", help="use already built browser dependencies")
    parser.add_argument("--artifact-dir", type=Path,
                        help="copy evidence here (default: browser-verification/grid with --live-grid, otherwise js)")
    args = parser.parse_args()
    if args.artifact_dir is None:
        args.artifact_dir = ROOT / "out/browser-verification" / ("grid" if args.live_grid else "js")
    args.live_css = args.live_css or args.live_grid
    args.live_layout = args.live_layout or args.live_css
    args.live = args.live or args.live_relay or args.live_http or args.require_live or args.live_layout
    work = Path(tempfile.mkdtemp(prefix="xj380-browser-forms-qemu-"))
    print("Browser forms QEMU workspace:", work, flush=True)
    if not args.skip_build:
        run("ninja", "-f", "build.ninja", "out/browser.elf", "out/kernel.krl", "out/graphics.sys", "-j8", cwd=ROOT)
    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), SearchPeer)
    server.daemon_threads = True
    server.requests = []
    threading.Thread(target=server.serve_forever, daemon=True).start()
    relay = None
    content, snapshots = "", set()
    result = {"result": "FAIL", "local_result": "FAIL", "target_complete": False,
              "scope": "local native/JavaScript search, Unicode controls, clipboard, cookies and navigation",
              "serial": str(work / "serial.log"), "stopped_via_host_quit": False}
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
        if args.live_layout: defines += ["-DBROWSER_FORMS_LIVE_LAYOUT=1"]
        if args.live_css: defines += ["-DBROWSER_FORMS_LIVE_CSS=1"]
        if args.live_grid: defines += ["-DBROWSER_FORMS_LIVE_GRID=1"]
        run(*command, *defines, cwd=ROOT)
        command = ninja_command("out/browser.elf")
        command[command.index("-o") + 1] = str(work / "probe.elf")
        command[command.index("out/browser/browser_app.o")] = str(work / "probe.o")
        command += ["--wrap=xapi_ImeSetContext"]
        if args.live_grid: command += ["--wrap=xapi_CreateWindow"]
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
        with (work / "qemu.log").open("w") as output:
            process = subprocess.Popen(command, stdin=subprocess.PIPE, stdout=output, stderr=output, text=True,
                                       cwd=ROOT, env={**os.environ, "TMPDIR": str(work)})
            start, entered, math_started, gc_started, oom_started, microtask_started = time.monotonic(), False, None, None, None, None
            css_paint_started = None
            grid_fixture_started = None
            try:
                while process.poll() is None and time.monotonic() - start < (600 if args.live else 240):
                    content = serial.read_text(errors="replace") if serial.exists() else ""
                    if "Page fault virtual address (cr2)" in content:
                        result["failure_category"] = "guest-page-fault"
                        result["fault"] = next(line for line in content.splitlines()
                                               if "Page fault virtual address (cr2)" in line)
                        try:
                            capture(process, work, "guest-fault")
                            snapshots.add("guest-fault")
                            register_offset = (work / "qemu.log").stat().st_size
                            process.stdin.write("info cpus\n")
                            for cpu in range(4):
                                process.stdin.write(f"cpu {cpu}\ninfo registers\n")
                            process.stdin.write("cpu 0\n")
                            process.stdin.flush()
                            time.sleep(0.25)
                            (work / "guest-fault-registers.log").write_bytes(
                                (work / "qemu.log").read_bytes()[register_offset:])
                        except (AssertionError, BrokenPipeError, OSError) as error:
                            result["fault_capture_error"] = str(error)
                        content = serial.read_text(errors="replace")
                        (work / "guest-fault.log").write_text(content[-16000:])
                        raise AssertionError("Guest page fault: " + result["fault"])
                    assert "sys_exit: Thread login exit with code 134." not in content, content[-14000:]
                    assert "Failed to load kernel module: graphics" not in content, content[-14000:]
                    if "BROWSER_FORMS MATH begin" in content and "BROWSER_FORMS MATH end" not in content:
                        if math_started is None:
                            math_started = time.monotonic()
                        assert time.monotonic() - math_started < 15, "Native JavaScript math did not finish within 15 seconds"
                    if "BROWSER_FORMS GC begin" in content and "BROWSER_FORMS GC end" not in content:
                        if gc_started is None:
                            gc_started = time.monotonic()
                        assert time.monotonic() - gc_started < 30, "Native DOM garbage collection did not finish within 30 seconds"
                    if "BROWSER_FORMS OOM begin" in content and "BROWSER_FORMS OOM end" not in content:
                        if oom_started is None:
                            oom_started = time.monotonic()
                        assert time.monotonic() - oom_started < 30, "Native JavaScript OOM recovery did not finish within 30 seconds"
                    if "BROWSER_FORMS MICROTASK begin" in content and "BROWSER_FORMS MICROTASK end" not in content:
                        if microtask_started is None:
                            microtask_started = time.monotonic()
                        assert time.monotonic() - microtask_started < 15, "Native JavaScript microtasks did not finish within 15 seconds"
                    if "BROWSER_FORMS CSS PAINT begin" in content and "BROWSER_FORMS CSS PAINT end" not in content:
                        if css_paint_started is None:
                            css_paint_started = time.monotonic()
                        assert time.monotonic() - css_paint_started < 30, "Native CSS gradient painting did not finish within 30 seconds"
                    if "BROWSER_FORMS GRID FIXTURE begin" in content and "BROWSER_FORMS GRID FIXTURE end" not in content:
                        if grid_fixture_started is None:
                            grid_fixture_started = time.monotonic()
                        assert time.monotonic() - grid_fixture_started < 30, "Native CSS Grid fixture did not finish within 30 seconds"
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
                failed_checks = [line.split("BROWSER_FORMS FAIL ", 1)[1] for line in content.splitlines()
                                 if "BROWSER_FORMS FAIL " in line]
                assert "BROWSER_FORMS COMPLETE failures=0" in content, (
                    "Guest checks failed: " + ", ".join(failed_checks) if failed_checks else
                    "Guest completion marker was not successful; see serial.log")
                assert not failed_checks, "Guest checks failed: " + ", ".join(failed_checks)
                assert SNAPSHOTS <= snapshots, snapshots
                verify_requests(server.requests)
                result["local_result"] = "PASS"
                live_complete = any(line.strip().endswith("BROWSER_FORMS LIVE complete")
                                    for line in content.splitlines())
                layout_complete = all(marker in content for marker in (
                    "BROWSER_FORMS XINGJI complete", "BROWSER_FORMS LIVE svg-next-visible",
                    "BROWSER_FORMS LIVE svg-next-clicked"))
                assert not args.live_layout or layout_complete, "XINGJI body or SVG next-arrow checks did not complete"
                css_complete = all(marker in content for marker in (
                    "BROWSER_FORMS CSS fixture-complete", "BROWSER_FORMS CSS geometry-complete",
                    "BROWSER_FORMS CSS hero-pixels-complete"))
                assert not args.live_css or css_complete, "Native gradient pixels or XINGJI CSS geometry checks did not complete"
                grid_complete = all(marker in content for marker in (
                    "BROWSER_FORMS GRID fixture-complete", "BROWSER_FORMS GRID wide-complete", "BROWSER_FORMS GRID narrow-complete",
                    "BROWSER_FORMS GRID actual-narrow-window", "BROWSER_FORMS GRID complete"))
                assert not args.live_grid or grid_complete, "Real XINGJI Grid tracks or actual narrow-window checks did not complete"
                assert not args.require_live or live_complete, "Real Baidu interaction did not complete; see live_baidu.observations"
                result["result"] = "PASS"
            finally:
                if process.poll() is None:
                    try:
                        process.stdin.write("quit\n")
                        process.stdin.flush()
                        process.wait(timeout=10)
                        result["stopped_via_host_quit"] = process.returncode == 0
                    except (BrokenPipeError, OSError, subprocess.TimeoutExpired):
                        process.kill()
                        process.wait(timeout=5)
        assert result["stopped_via_host_quit"], "QEMU did not stop normally through the host monitor"
    except Exception as error:
        result["result"] = "FAIL"
        result["error"] = str(error)
        raise
    finally:
        (work / "requests.json").write_text(json.dumps(server.requests, ensure_ascii=False, indent=2) + "\n")
        if "BROWSER_FORMS LOCAL COMPLETE failures=0" in content and SNAPSHOTS <= snapshots:
            try:
                verify_requests(server.requests)
                result["local_result"] = "PASS"
            except AssertionError as error:
                result["local_verification_error"] = str(error)
        server.shutdown()
        server.server_close()
        if relay is not None:
            relay.close()
            (work / "relay-events.json").write_text(json.dumps(relay.events, indent=2) + "\n")
        live = [line.split("BROWSER_FORMS LIVE ", 1)[1] for line in content.splitlines()
                if "BROWSER_FORMS LIVE " in line]
        xingji = [line.split("BROWSER_FORMS XINGJI ", 1)[1] for line in content.splitlines()
                  if "BROWSER_FORMS XINGJI " in line]
        css = [line.split("BROWSER_FORMS CSS ", 1)[1] for line in content.splitlines()
               if "BROWSER_FORMS CSS " in line]
        grid = [line.split("BROWSER_FORMS GRID ", 1)[1] for line in content.splitlines()
                if "BROWSER_FORMS GRID " in line]
        svg_visible = any(line.startswith("svg-next-visible ") for line in live)
        svg_clicked = "svg-next-clicked" in live
        layout_complete = "complete" in xingji and svg_visible and svg_clicked
        result.update(passes=content.count("BROWSER_FORMS PASS"), failures=content.count("BROWSER_FORMS FAIL"),
                      requests=len(server.requests), snapshots=sorted(snapshots), original_workspace=str(work),
                      target_complete=result["result"] == "PASS" and result["local_result"] == "PASS" and "complete" in live,
                      live_baidu={"requested": args.live, "required": args.require_live, "complete": "complete" in live,
                                  "entry_url": "http://www.baidu.com/" if args.live_http else "https://www.baidu.com/",
                                  "transport": "Windows loopback CONNECT, guest-verified TLS" if relay else "direct",
                                  "server_challenge": any("wappass.baidu.com" in line or line.startswith("challenge")
                                                          for line in live), "observations": live},
                      layout_verification={"requested": args.live_layout,
                                           "feature_result": ("PASS" if layout_complete else "FAIL") if args.live_layout else "not-requested",
                                           "xingji_body_complete": "complete" in xingji,
                                           "svg_next_visible": svg_visible, "svg_next_clicked": svg_clicked,
                                           "successful_server_pagination": any(line.startswith("pagination-opened ")
                                                                               for line in live),
                                           "xingji_observations": xingji},
                      css_verification={"requested": args.live_css,
                                        "feature_result": ("PASS" if all(marker in css for marker in (
                                            "fixture-complete", "geometry-complete", "hero-pixels-complete"))
                                                           else "FAIL") if args.live_css else "not-requested",
                                        "observations": css},
                      grid_verification={"requested": args.live_grid,
                                         "feature_result": ("PASS" if all(marker in grid for marker in (
                                             "fixture-complete", "wide-complete", "narrow-complete", "actual-narrow-window", "complete"))
                                                            else "FAIL") if args.live_grid else "not-requested",
                                         "observations": grid})
        (work / "result.json").write_text(json.dumps(result, ensure_ascii=False, indent=2) + "\n")
        args.artifact_dir.mkdir(parents=True, exist_ok=True)
        for source in work.iterdir():
            if source.suffix in (".png", ".json", ".log"):
                shutil.copy2(source, args.artifact_dir / source.name)
        print(json.dumps(result, ensure_ascii=False, indent=2), flush=True)


if __name__ == "__main__":
    main()
