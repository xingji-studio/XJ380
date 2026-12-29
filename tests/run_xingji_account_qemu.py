"""Run the native account UI and XHTTP against a disposable UserCenter test peer."""
import argparse
import http.server
import json
import os
from pathlib import Path
import shutil
import ssl
import subprocess
import tempfile
import threading
import time
import urllib.parse
import uuid

from run_app_text_audit import Guest, ROOT, ninja_command, run, stage
from test_xingji_account import avatar_png
from xnet_local_peers import LocalPeers

AVATAR = "/api/v1/avatars/8fdb51f9-01c1-4767-824b-566d22b3b6ba"
VERIFICATION_URL = "https://uc.xingjisoft.com/oauth/device"
SCOPES = "profile devices:register xj380:updates"


class AccountPeer(http.server.BaseHTTPRequestHandler):
    def answer(self, data, status=200):
        body = json.dumps(data).encode()
        self.send_response(status)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        if self.path == "/api/v1/ping":
            return self.answer(dict(errno=0, data="pong"))
        if self.path == AVATAR:
            assert not self.headers.get("Authorization") and self.server.devices
            self.server.avatars += 1
            body = avatar_png()
            self.send_response(200)
            self.send_header("Content-Type", "image/png")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            return self.wfile.write(body)
        assert self.path == "/api/v1/oauth/userinfo"
        assert self.headers["Authorization"] == "Bearer test.access"
        self.server.profiles += 1
        self.answer(dict(sub="135", username="XingjiTest", avatar_url=AVATAR))

    def do_POST(self):
        data = self.rfile.read(int(self.headers["Content-Length"]))
        if self.path == "/api/v1/devices":
            assert self.headers["Authorization"] == "Bearer test.access"
            device = json.loads(data)
            assert device["platform"] == "XJ380" and device["name"] == "XJ380 Computer"
            self.server.devices.append(uuid.UUID(device["installation_id"]))
            assert self.server.devices[-1].version == 4
            return self.answer(dict(id=str(uuid.uuid4()), registered_at=1781152200, client_id="xj380",
                                    name=device["name"], platform="XJ380"), 201)
        form = urllib.parse.parse_qs(data.decode(), strict_parsing=True)
        assert form["client_id"] == ["xj380"]
        if self.path == "/api/v1/oauth/device_authorization":
            assert form["scope"] == [SCOPES]
            return self.answer(dict(device_code="test.device", user_code="RXFD-9QZT", expires_in=600,
                                    verification_uri=VERIFICATION_URL, interval=5))
        assert self.path == "/api/v1/oauth/token"
        if form["grant_type"] == ["refresh_token"]:
            assert form["refresh_token"] == ["test.first"]
            self.server.refreshes += 1
        else:
            assert form["grant_type"] == ["urn:ietf:params:oauth:grant-type:device_code"]
            assert form["device_code"] == ["test.device"]
            if not self.server.approved:
                self.server.waiting = True
                return self.answer(dict(error="authorization_pending"), 400)
        self.answer(dict(access_token="test.access", refresh_token="test.second" if self.server.refreshes else "test.first",
                         token_type="Bearer", expires_in=3600, scope=SCOPES))


def test_client(work, origin):
    # Redirect API traffic only in the temporary object. Keep the public page
    # displayed to the user intact so we can scan the production QR code offline.
    source = work / "client.cpp"
    client = (ROOT / "user/ctrlmenu/cm_xingji_client.cpp").read_text()
    source.write_text(client.replace("https://uc.xingjisoft.com", origin)
                      .replace('UC_ORIGIN "/oauth/device"', f'"{VERIFICATION_URL}"'))
    target = "out/ctrlmenu/cm_xingji_client.o"
    cmd = ninja_command(target)
    for option, path in (("-c", source), ("-o", work / "client.o"), ("-MF", work / "client.d")):
        cmd[cmd.index(option) + 1] = str(path)
    run(*cmd, "-Iuser/ctrlmenu")
    cmd = ninja_command("out/ctrlmenu.elf")
    cmd[cmd.index("-o") + 1] = str(work / "client.elf")
    cmd[cmd.index(target)] = str(work / "client.o")
    run(*cmd)
    return work / "client.elf"


def check_pairing_qr(frame, visible):
    try:
        import zxingcpp
    except ModuleNotFoundError:
        if visible:
            print("Skipping QR decoding (install zxing-cpp to enable it)")
        return
    width, height, pixels = frame
    image = memoryview(pixels).cast("B", shape=(height, width, 3))
    codes = zxingcpp.read_barcodes(image, formats=zxingcpp.BarcodeFormat.QRCode)
    if visible:
        assert [code.text for code in codes] == [VERIFICATION_URL], "Expected only the public device verification URL"
        print("Pairing QR decoded from guest screen", flush=True)
    else:
        assert not codes, "Pairing QR was visible outside the authorization dialog"


def check_avatar(frame, left, top, expected):
    width, _, pixels = frame

    def color(x, y):
        offset = ((top + y) * width + left + x) * 3
        return tuple(pixels[offset:offset + 3])

    yellow, cyan = (255, 210, 0), (0, 245, 220)
    assert (color(5, 28) == yellow) == expected, color(5, 28)
    assert (color(50, 28) == cyan) == expected, color(50, 28)
    for x, y in ((4, 4), (4, 51), (51, 4), (51, 51)):
        assert color(x, y) not in (yellow, cyan, (255, 0, 0))


def exercise(work, image, evidence, server):
    for phase in ("login", "restore"):
        directory = evidence / phase
        directory.mkdir(parents=True, exist_ok=True)
        # Repeated runs must not satisfy the boot wait with the previous trace.
        (directory / "serial.log").write_text("")
        guest = Guest(image, work, directory, nic="user,model=e1000")
        try:
            guest.wait(lambda text: "APP_AUDIT_LAUNCH" in text, timeout=180)
            time.sleep(5)
            check_avatar(guest.screenshot("home"), 34, 172, phase == "restore")
            guest.click(130, 189)
            time.sleep(3)
            check_pairing_qr(guest.screenshot("account"), visible=False)
            if phase == "login":
                guest.click(458, 292)
                guest.wait(lambda _: server.waiting, timeout=50)
                guest.move(130, 189)
                check_pairing_qr(guest.screenshot("code"), visible=True)
                server.approved = True
                guest.wait(lambda _: server.avatars, timeout=65)
            else:
                guest.wait(lambda _: server.profiles == 2, timeout=60)
            time.sleep(3)
            signed_in = guest.screenshot("signed-in")
            check_pairing_qr(signed_in, visible=False)
            check_avatar(signed_in, 430, 198, True)
            assert server.avatars == 1
            assert "Page fault virtual address" not in guest.serial()
            assert not any(value in guest.serial() for value in ["test.access", "test.first", "test.second", "test.device"])
            if phase == "restore":
                session = subprocess.check_output(["mtype", "-i", str(image) + "@@1048576",
                                                   "::/users/audituser/credentails/xingji-account/session.dat"])
                assert b"test.second" in session and b"test.first" not in session
                guest.click(528, 367)
                time.sleep(3)
                check_avatar(guest.screenshot("signed-out"), 430, 198, False)
        except Exception:
            guest.screenshot("failure")
            raise
        finally:
            guest.close()
        spec = str(image) + "@@1048576"
        session = subprocess.check_output(["mtype", "-i", spec, "::/users/audituser/credentails/xingji-account/session.dat"])
        avatar = subprocess.check_output(["mtype", "-i", spec, "::/users/audituser/credentails/xingji-account/avatar.dat"])
        installation = subprocess.check_output(["mtype", "-i", spec, "::/config/xingji-account/installation-id"])
        assert server.devices == [uuid.UUID(bytes=installation)]
        assert b"test.access" not in session and b"test.device" not in session
        if phase == "login":
            assert b"test.first" in session and b"XingjiTest" in session
            assert AVATAR.encode() in avatar and b"test." not in avatar
        else:
            assert not any(avatar)
            assert server.refreshes == 1 and b"test." not in session and b"XingjiTest" not in session


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--image", type=Path, required=True, help="fresh FAT32 vdisk built from the current tree")
    parser.add_argument("--artifact-dir", type=Path, required=True)
    args = parser.parse_args()
    os.environ["PATH"] = str(ROOT) + os.pathsep + os.environ.get("PATH", "")
    with tempfile.TemporaryDirectory(prefix="xingji-account-") as directory:
        work = Path(directory)
        LocalPeers(work).close()
        context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        context.load_cert_chain(work / "trusted.pem", work / "key.pem")
        with http.server.ThreadingHTTPServer(("127.0.0.1", 0), AccountPeer) as server:
            server.socket = context.wrap_socket(server.socket, server_side=True)
            server.origin = f"https://10.0.2.2:{server.server_port}"
            server.waiting = server.approved = False
            server.devices = []
            server.profiles = server.refreshes = server.avatars = 0
            image = work / "system.img"
            shutil.copyfile(args.image, image)
            stage(image, work, test_client(work, server.origin), "ctrlmenu", "zh", ROOT / "out/kernel.krl",
                  None, "original", "/users/audituser/desktop/Account")
            run("mcopy", "-o", "-i", str(image) + "@@1048576", work / "ca.pem", "::/etc/ssl/certs/ca-certificates.crt")
            threading.Thread(target=server.serve_forever, daemon=True).start()
            try:
                exercise(work, image, args.artifact_dir.resolve(), server)
            finally:
                server.shutdown()
    print("Account login, registration, circular avatar, reboot, cache reuse, rotation and local logout passed")


if __name__ == "__main__":
    main()
