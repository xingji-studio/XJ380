"""Test the actual browser's verified HTTPS with fragmented TLS1.2/1.3 peers.

Only a disposable image receives the fixture trust root; system trust and the
original image are unchanged. The peers use MemoryBIO to force ciphertext
fragmentation and send a certificate chain spanning multiple TCP receives.
"""
import json
import os
from pathlib import Path
import socket
import ssl
import subprocess
import tempfile
import time

from run_native_ext4_qemu import ROOT, ninja_command, run
from run_browser_qemu import capture
from xnet_local_peers import LocalPeers


class BrowserTlsPeers(LocalPeers):
    def __init__(self, work):
        super().__init__(work)
        self.negotiated = []
        chain = work / "browser-chain.pem"
        chain.write_bytes((work / "trusted.pem").read_bytes() + self.ca)
        for kind, version in (("browser13", ssl.TLSVersion.TLSv1_3), ("browser12", ssl.TLSVersion.TLSv1_2)):
            context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
            context.minimum_version = context.maximum_version = version
            context.load_cert_chain(chain, work / "key.pem")
            self._listen(kind, context)

    def _serve(self, kind, context, connection):
        if not kind.startswith("browser"):
            return super()._serve(kind, context, connection)
        try:
            connection.settimeout(8)
            connection.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
            incoming, outgoing = ssl.MemoryBIO(), ssl.MemoryBIO()
            session = context.wrap_bio(incoming, outgoing, server_side=True)

            def flush():
                while outgoing.pending:
                    encoded = outgoing.read()
                    for offset in range(0, len(encoded), 97):
                        connection.sendall(encoded[offset:offset + 97])
                        time.sleep(0.001)

            def receive():
                flush()
                data = connection.recv(4096)
                if not data:
                    raise ConnectionError("peer closed")
                incoming.write(data)

            while True:
                try:
                    session.do_handshake()
                    flush()
                    break
                except ssl.SSLWantReadError:
                    receive()
            self.negotiated.append((kind, session.version()))
            request = b""
            while b"\r\n\r\n" not in request:
                try:
                    request += session.read(4096)
                except ssl.SSLWantReadError:
                    receive()
            path = request.split(b" ", 2)[1]
            self.requests.append((kind, request, b""))
            body = b"<html><head><title>Verified HTTPS</title></head><body><h1>encrypted page</h1></body></html>"
            if path == b"/truncated":
                reply = b"HTTP/1.1 200 OK\r\nContent-Length: 1000\r\n\r\nshort"
            elif path == b"/unframed-close":
                reply = b"HTTP/1.0 200 OK\r\nContent-Type: text/html\r\n\r\n" + body
            else:
                reply = (b"HTTP/1.1 200 OK\r\nContent-Type: text/html; charset=utf-8\r\nContent-Length: " +
                         str(len(body)).encode() + b"\r\n\r\n" + body)
            session.write(reply)
            flush()
            if path == b"/page":
                try:
                    session.unwrap()
                except ssl.SSLWantReadError:
                    pass
                flush()
        except (ssl.SSLError, ConnectionError, TimeoutError, OSError):
            # Invalid/truncated responses and a completed framed response may
            # cause the client to close before reciprocal shutdown messages.
            pass
        except Exception as error:
            self.errors.append(repr(error))
        finally:
            connection.close()


def main():
    work = Path(tempfile.mkdtemp(prefix="xj380-browser-https-qemu-"))
    print("Browser HTTPS QEMU workspace:", work, flush=True)
    run("ninja", "-f", "build.ninja", "out/browser.elf", "-j8", cwd=ROOT)
    peers = BrowserTlsPeers(work)
    try:
        compile_command = ninja_command("out/browser/browser_app.o")
        compile_command[compile_command.index("-c") + 1] = str(ROOT / "tests/browser_https_runtime_probe.cpp")
        compile_command[compile_command.index("-o") + 1] = str(work / "probe.o")
        compile_command[compile_command.index("-MF") + 1] = str(work / "probe.d")
        run(*compile_command, f"-DBROWSER_TLS13_PORT={peers.ports['browser13']}",
            f"-DBROWSER_TLS12_PORT={peers.ports['browser12']}",
            f"-DBROWSER_PLAIN_PORT={peers.ports['plain']}", cwd=ROOT)
        link_command = ninja_command("out/browser.elf")
        link_command[link_command.index("-o") + 1] = str(work / "probe.elf")
        link_command[link_command.index("out/browser/browser_app.o")] = str(work / "probe.o")
        if "$(cat" in link_command:
            index = link_command.index("$(cat")
            assert link_command[index + 1] == "out/browser-builtins.path)"
            link_command[index:index + 2] = [(ROOT / "out/browser-builtins.path").read_text().strip()]
        run(*link_command, cwd=ROOT)
        disk = work / "system.img"
        run("cp", "--reflink=auto", "--sparse=always", "--", ROOT / "XJ380.img", disk)
        image = str(disk) + "@@1048576"
        for source, target in ((ROOT / "out/kernel.krl", "::/system/kernel.krl"),
                               (work / "ca.pem", "::/etc/ssl/certs/ca-certificates.crt"),
                               (work / "probe.elf", "::/apps/system/login/login.elf"),
                               (ROOT / "graphics/icon/browser.png", "::/system/resources/icon/browser.png")):
            run("mcopy", "-o", "-i", image, source, target)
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
            start, entered, captured = time.monotonic(), False, False
            try:
                while process.poll() is None and time.monotonic() - start < 240:
                    content = serial.read_text(errors="replace") if serial.exists() else ""
                    assert "Page fault virtual address (cr2)" not in content, content[-12000:]
                    if not entered and time.monotonic() - start > 8:
                        process.stdin.write("sendkey ret\n"); process.stdin.flush(); entered = True
                    if not captured and "BROWSER_HTTPS SNAPSHOT" in content:
                        capture(process, work, "https-page"); captured = True
                    if "BROWSER_HTTPS COMPLETE" in content:
                        break
                    if "sys_exit: Thread login exit with code 134." in content:
                        raise AssertionError(content[-12000:])
                    time.sleep(0.1)
                else:
                    raise AssertionError("Browser HTTPS probe did not finish: " + str(serial))
                assert "BROWSER_HTTPS COMPLETE failures=0" in content, content[-16000:]
                assert not peers.errors, peers.errors
                assert ("browser13", "TLSv1.3") in peers.negotiated, peers.negotiated
                assert ("browser12", "TLSv1.2") in peers.negotiated, peers.negotiated
                process.stdin.write("quit\n"); process.stdin.flush(); process.wait(timeout=10)
                assert process.returncode == 0
            finally:
                if process.poll() is None: process.kill(); process.wait(timeout=5)
        result = {"result": "PASS", "passes": content.count("BROWSER_HTTPS PASS"), "failures": 0,
                  "serial": str(serial), "tls_versions": peers.negotiated, "screenshot": str(work / "https-page.png")}
        (work / "result.json").write_text(json.dumps(result, indent=2) + "\n")
        print(json.dumps(result, indent=2), flush=True)
    finally:
        (work / "negotiated.json").write_text(json.dumps(peers.negotiated, indent=2) + "\n")
        (work / "requests.json").write_text(json.dumps(
            [{"kind": kind, "head": head.decode(errors="replace")} for kind, head, _ in peers.requests], indent=2) + "\n")
        peers.close()


if __name__ == "__main__":
    main()
