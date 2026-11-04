# SPDX-License-Identifier: Apache-2.0
"""Boot the real TLS/HTTP user SDK on a disposable clone of the FAT image."""
import json
import os
from pathlib import Path
import subprocess
import tempfile
import time

from run_native_ext4_qemu import ROOT, ninja_command, run
from xnet_local_peers import LocalPeers


def main():
    work = Path(tempfile.mkdtemp(prefix="xj380-xhttp-qemu-"))
    print("HTTP/TLS QEMU workspace:", work, flush=True)
    peers = LocalPeers(work)
    config = '#pragma once\nstatic const char probe_ca[] = R"CA(' + peers.ca.decode() + ')CA";\n'
    for name, port in peers.ports.items():
        config += f"#define PROBE_{name.upper()}_PORT {port}\n"
    (work / "xhttp_probe_config.h").write_text(config)
    try:
        compile_command = ninja_command("out/login/login.o")
        compile_command[compile_command.index("-c") + 1] = str(ROOT / "tests/xhttp_runtime_probe.cpp")
        compile_command[compile_command.index("-o") + 1] = str(work / "probe.o")
        compile_command[compile_command.index("-MF") + 1] = str(work / "probe.d")
        run(*compile_command, "-I", work, cwd=ROOT)
        link_command = ninja_command("out/login.elf")
        link_command[link_command.index("-o") + 1] = str(work / "probe.elf")
        link_command[link_command.index("out/login/login.o")] = str(work / "probe.o")
        end_group = link_command.index("--end-group")
        link_command[end_group:end_group] = ["out/httpget/https_client.o", "out/httpget/http_tls_compat.o"]
        run(*link_command, cwd=ROOT)
        disk = work / "system.img"
        run("cp", "--reflink=auto", "--sparse=always", "--", ROOT / "XJ380.img", disk)
        image = str(disk) + "@@1048576"
        run("mmd", "-i", image, "::/apps/xhttp-probe")
        for name in ("sigtest", "libctest", "posixdemo", "calc", "netcfg"):
            run("mcopy", "-o", "-i", image, ROOT / f"out/{name}.elf", f"::/apps/xhttp-probe/{name}.elf")
        run("mcopy", "-o", "-i", image, ROOT / "out/shell.elf", "::/apps/system/shell/shell.elf")
        # This trust bundle belongs only to the disposable guest.
        run("mcopy", "-o", "-i", image, work / "ca.pem", "::/etc/ssl/certs/ca-certificates.crt")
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
                while process.poll() is None and time.monotonic() - started < 240:
                    content = serial.read_text(errors="replace") if serial.exists() else ""
                    assert "Page fault virtual address (cr2)" not in content, content[-12000:]
                    if not entered and time.monotonic() - started > 8:
                        process.stdin.write("sendkey ret\n"); process.stdin.flush(); entered = True
                    if "XHTTP_RUNTIME COMPLETE" in content:
                        assert "XHTTP_RUNTIME COMPLETE failures=0" in content, content[-16000:]
                        assert "XHTTP_RUNTIME FAIL" not in content, content[-16000:]
                        assert not peers.errors, peers.errors
                        assert len(peers.requests) >= 10, peers.requests
                        break
                    time.sleep(0.15)
                else:
                    raise AssertionError("TLS/HTTP probe did not complete: " + str(serial))
                time.sleep(2)
                content = serial.read_text(errors="replace")
                assert "Page fault virtual address (cr2)" not in content, content[-12000:]
                for name in ("shell", "calc", "netcfg"):
                    assert f"task: Freeing process {name} (PID:" in content, content[-12000:]
                process.stdin.write("quit\n"); process.stdin.flush(); process.wait(timeout=10)
                assert process.returncode == 0
            finally:
                if process.poll() is None: process.kill(); process.wait(timeout=5)
        result = {"result": "PASS", "passes": content.count("XHTTP_RUNTIME PASS"), "failures": 0,
                  "host_requests": len(peers.requests), "serial": str(serial), "stopped_via_host_quit": True,
                  "post_exit_observed": True}
        (work / "result.json").write_text(json.dumps(result, indent=2) + "\n")
        print(json.dumps(result, indent=2), flush=True)
    finally:
        peers.close()


if __name__ == "__main__":
    main()
