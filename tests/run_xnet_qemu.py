# SPDX-License-Identifier: Apache-2.0
"""Run the native user ABI against local echo peers on a disposable FAT image.

Requires ninja all and the normal XJ380.img. Only a clone is changed. The guest
is stopped through the host monitor after its user probe completes; this test
makes no clean guest-shutdown claim and never contacts an internet service.
"""
import json
import os
from pathlib import Path
import socket
import subprocess
import tempfile
import threading
import time

from run_native_ext4_qemu import ROOT, ninja_command, run


def main():
    work = Path(tempfile.mkdtemp(prefix="xj380-xnet-qemu-"))
    print("XNet QEMU workspace:", work, flush=True)
    tcp = socket.socket()
    tcp.bind(("127.0.0.1", 0))
    tcp.listen()
    udp = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    udp.bind(("127.0.0.1", 0))
    tcp_port, udp_port = tcp.getsockname()[1], udp.getsockname()[1]
    tcp.settimeout(180)
    udp.settimeout(180)
    errors = []
    counts = {"tcp_bytes": 0, "udp_empty": 0, "udp_truncated": 0}

    def tcp_peer():
        try:
            connection, _ = tcp.accept()
            with connection:
                connection.settimeout(15)
                expected = b"XNet\0binary\xff\0"
                payload = b""
                while len(payload) < len(expected):
                    part = connection.recv(4096)
                    if not part:
                        break
                    payload += part
                assert payload == expected, payload
                counts["tcp_bytes"] = len(payload)
                connection.sendall(payload)
                connection.shutdown(socket.SHUT_WR)
        except Exception as error:
            errors.append(repr(error))

    def udp_peer():
        try:
            packet, peer = udp.recvfrom(2048)
            assert packet == b"", packet
            udp.sendto(b"", peer)
            counts["udp_empty"] += 1
            packet, peer = udp.recvfrom(2048)
            assert packet == b"truncate", packet
            udp.sendto(b"u" * 100, peer)
            counts["udp_truncated"] += 1
        except Exception as error:
            errors.append(repr(error))

    for target in (tcp_peer, udp_peer):
        threading.Thread(target=target, daemon=True).start()
    compile_command = ninja_command("out/login/login.o")
    compile_command[compile_command.index("-c") + 1] = str(ROOT / "tests/xnet_runtime_probe.cpp")
    compile_command[compile_command.index("-o") + 1] = str(work / "probe.o")
    compile_command[compile_command.index("-MF") + 1] = str(work / "probe.d")
    compile_command += [f"-DXNET_PROBE_TCP_PORT={tcp_port}", f"-DXNET_PROBE_UDP_PORT={udp_port}"]
    run(*compile_command, cwd=ROOT)
    link_command = ninja_command("out/login.elf")
    link_command[link_command.index("-o") + 1] = str(work / "probe.elf")
    link_command[link_command.index("out/login/login.o")] = str(work / "probe.o")
    run(*link_command, cwd=ROOT)
    disk = work / "system.img"
    run("cp", "--reflink=auto", "--sparse=always", "--", ROOT / "XJ380.img", disk)
    for source, destination in ((ROOT / "out/kernel.krl", "::/system/kernel.krl"),
                                (ROOT / "out/netserver.sys", "::/system/mod/netserver.sys"),
                                    (ROOT / "out/e1000.sys", "::/system/mod/e1000.sys"),
                                (work / "probe.elf", "::/apps/system/login/login.elf")):
        run("mcopy", "-o", "-i", str(disk) + "@@1048576", source, destination)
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
        try:
            while process.poll() is None and time.monotonic() - started < 180:
                content = serial.read_text(errors="replace") if serial.exists() else ""
                assert "Page fault virtual address (cr2)" not in content, content[-12000:]
                if not entered and time.monotonic() - started > 8:
                    process.stdin.write("sendkey ret\n")
                    process.stdin.flush()
                    entered = True
                if "XNET_RUNTIME COMPLETE" in content:
                    assert "XNET_RUNTIME COMPLETE failures=0" in content, content[-16000:]
                    assert "XNET_RUNTIME FAIL" not in content, content[-16000:]
                    assert not errors, errors
                    assert counts["udp_empty"] == counts["udp_truncated"] == 1, counts
                    break
                time.sleep(0.15)
            else:
                raise AssertionError("native probe did not complete: " + str(serial))
            # Let the ordinary user exit/reaper and late stack callbacks run.
            time.sleep(2)
            content = serial.read_text(errors="replace")
            assert "Page fault virtual address (cr2)" not in content, content[-12000:]
            assert "XNET_RUNTIME FAIL" not in content, content[-12000:]
            process.stdin.write("quit\n")
            process.stdin.flush()
            process.wait(timeout=10)
            assert process.returncode == 0
        finally:
            if process.poll() is None:
                process.kill()
                process.wait(timeout=5)
            tcp.close()
            udp.close()
    result = {"result": "PASS", "passes": content.count("XNET_RUNTIME PASS"), "failures": 0,
              "host_peers": counts, "serial": str(serial), "stopped_via_host_quit": True,
              "post_exit_observed": True}
    (work / "result.json").write_text(json.dumps(result, indent=2) + "\n")
    print(json.dumps(result, indent=2), flush=True)


if __name__ == "__main__":
    main()
