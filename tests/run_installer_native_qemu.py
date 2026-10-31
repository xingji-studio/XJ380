#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Exercise production EFI -> private installer root -> native GUI -> real worker.

No build, probe kernel, Ready override, host ext4 formatter, or host mount is
used. Inputs are only read; writes are confined to a fresh owned /tmp directory.
Example (after building and packaging the current product separately)::

  python3 tests/run_installer_native_qemu.py prepare --work /tmp/native-install-1 \
      --root-pak /tmp/installer-root.pak --system-pak /tmp/system-payload.pak
  python3 tests/run_installer_native_qemu.py launch --work /tmp/native-install-1 --bus ahci
  python3 tests/run_installer_native_qemu.py interact --work /tmp/native-install-1 --bus ahci --action screenshot
  python3 tests/run_installer_native_qemu.py interact --work /tmp/native-install-1 --bus ahci --action auto
  python3 tests/run_installer_native_qemu.py verify --work /tmp/native-install-1 --bus ahci

Use --action english/target/next/submit/wait-success/poweroff for individual
steps, or click --x X --y Y after inspecting a screenshot. `all` prepares and
executes each requested bus sequentially. A failed/attempted case is never
automatically restarted. `stop` is failure cleanup, never a guest-shutdown pass.
"""
import argparse
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import re
import select
import shutil
import signal
import struct
import subprocess
import sys
import tempfile
import time
import uuid
import zlib

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
MIB = 1024 * 1024
TARGET_BYTES = 768 * MIB


def imported(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    result = importlib.util.module_from_spec(spec)
    sys.modules[name] = result
    spec.loader.exec_module(result)
    return result


# Importing this module only defines helpers. Its probe/link/launch functions
# are deliberately never called by this production runner.
checks = imported("installer_native_offline_checks", HERE / "run_native_installer_window_qemu.py")
encoder, images = checks.encoder, checks.images


def sha(path):
    return checks.base.digest(path)


def run(*command):
    return checks.base.run(*command)


def save(path, value):
    temporary = path.with_name(path.name + ".tmp")
    temporary.write_text(json.dumps(value, indent=2) + "\n")
    temporary.replace(path)


def owned_work(value):
    work = Path(value).resolve()
    assert work != Path("/tmp") and work.is_relative_to(Path("/tmp")), "writes require an owned /tmp child"
    assert re.fullmatch(r"/tmp/[A-Za-z0-9_./-]+", str(work)), "simple paths are required by debugfs/HMP"
    work.mkdir(parents=True, exist_ok=True)
    assert work.stat().st_uid == os.getuid()
    return work


def required(*programs):
    for program in programs:
        assert shutil.which(program), program + " is required"


def decode_package(path, legacy=False):
    """Build a readback manifest without extracting or following package paths.

    Re-encoding must reproduce every byte, checking lengths, CRCs, metadata,
    identities and reserved fields against the existing first-party encoder.
    The production boot importer remains the authority for actual admission.
    """
    data = path.read_bytes()
    entries, identities = [], {}
    if legacy:
        assert len(data) >= 16 and data[:8] == encoder.LEGACY_MAGIC, "--root-pak must be PAK1"
        count, = struct.unpack_from("<Q", data, 8)
        offset = 16
        assert count < encoder.MAX_ENTRIES
        for _ in range(count):
            assert offset + 16 <= len(data)
            length, kind, mode, size = struct.unpack_from("<HHIQ", data, offset)
            offset += 16
            assert length + size <= len(data) - offset
            name = data[offset:offset + length]
            offset += length
            entries.append(encoder.Entry(name, kind, data[offset:offset + size], mode))
            offset += size
        assert offset == len(data) and encoder.encode_legacy(entries) == data
    else:
        assert len(data) >= 64 and data[:8] == encoder.MAGIC, "--system-pak must be PAK2"
        count, = struct.unpack_from("<Q", data, 24)
        assert count <= encoder.MAX_ENTRIES
        offset, aliases = 64, []
        for _ in range(count):
            assert offset + 64 <= len(data)
            size, length, kind, attr_count, identity, payload_bytes, mode, uid, gid, nsec, sec, attr_bytes, reserved = \
                struct.unpack_from("<QIHHQQIIIIqII", data, offset)
            assert not reserved and size == 64 + length + payload_bytes + attr_bytes
            assert size <= len(data) - offset
            at = offset + 64
            name, payload = data[at:at + length], data[at + length:at + length + payload_bytes]
            at += length + payload_bytes
            end, attributes = at + attr_bytes, []
            for _ in range(attr_count):
                assert at + 8 <= end
                name_bytes, zero, value_bytes = struct.unpack_from("<HHI", data, at)
                at += 8
                assert not zero and name_bytes + value_bytes <= end - at
                attributes.append((data[at:at + name_bytes], data[at + name_bytes:at + name_bytes + value_bytes]))
                at += name_bytes + value_bytes
            assert at == end
            entry = encoder.Entry(name, kind, payload, mode, uid, gid, sec, nsec, tuple(attributes))
            entries.append(entry)
            if kind == encoder.HARDLINK:
                aliases.append((entry, identity))
            else:
                assert identity == len(entries) and identity not in identities
                identities[identity] = name
            offset += size
        for entry, identity in aliases:
            entry.link = identities[identity]
        assert offset == len(data) and encoder.encode(entries) == data
    return entries


def input_proof(path):
    path = path.resolve(strict=True)
    assert path.is_file()
    return {"path": str(path), "bytes": path.stat().st_size, "sha256": sha(path)}


def unchanged(plan):
    for record in plan["inputs"].values():
        path = Path(record["path"])
        assert path.is_file() and path.stat().st_size == record["bytes"] and sha(path) == record["sha256"], \
            "read-only input changed: " + str(path)
    for record in plan["cases"]:
        path = Path(record["source_iso"])
        assert sha(path) == record["source_iso_sha256"], "read-only source ISO changed"


def load(work):
    plan = json.loads((work / "plan.json").read_text())
    assert plan["version"] == 1 and plan["work"] == str(work)
    # Inputs remain frozen while a human may refine interaction coordinates.
    # Keep preparation and execution runner identities distinct in the report.
    plan["execution_runner_sha256"] = sha(Path(__file__))
    assert sha(work / "manifest.json") == plan["manifest_sha256"]
    unchanged(plan)
    return plan


def case_for(work, plan, bus):
    record = next(item for item in plan["cases"] if item["bus"] == bus)
    case = work / bus
    assert case.is_dir() and Path(record["source_iso"]) == case / "source.iso"
    return case, record


def prepare(args, work):
    required("mkfs.vfat", "mmd", "mcopy", "mtype", "xorriso")
    assert not (work / "plan.json").exists(), "refusing to overwrite a prepared run"
    assert len(set(args.buses)) == len(args.buses)
    inputs = {"root_pak": input_proof(args.root_pak), "system_pak": input_proof(args.system_pak),
              "kernel": input_proof(ROOT / "out/kernel.krl"), "efi": input_proof(ROOT / "out/BOOTX64.efi"),
              "bios": input_proof(args.bios)}
    root_entries = decode_package(Path(inputs["root_pak"]["path"]), legacy=True)
    root_paths = {entry.path for entry in root_entries}
    assert {b"/apps/installer/installer.elf", b"/config/README.md"} <= root_paths, "complete installer root required"
    entries = decode_package(Path(inputs["system_pak"]["path"]))
    paths = {entry.path: entry for entry in entries}
    assert {b"/", b"/apps", b"/system", b"/config/README.md"} <= set(paths), "full system package required"
    for name, key in ((b"/system/kernel.krl", "kernel"), (b"/EFI/BOOT/BOOTX64.EFI", "efi")):
        assert name in paths and paths[name].kind == encoder.REGULAR
        assert hashlib.sha256(paths[name].payload).hexdigest() == inputs[key]["sha256"], \
            "system package must contain the unchanged current production " + key
    manifest = [checks.payload_record(entry) for entry in entries]
    save(work / "manifest.json", manifest)
    plan = {"version": 1, "work": str(work), "runner_sha256": sha(Path(__file__)), "inputs": inputs,
            "manifest_sha256": sha(work / "manifest.json"), "records": len(entries),
            "package_data_bytes": sum(len(entry.payload) for entry in entries if entry.kind == encoder.REGULAR),
            "production_kernel_unmodified": True, "ready_override": False, "probe_kernel": False,
            "target_bytes": TARGET_BYTES, "cases": []}
    budget = sum(inputs[key]["bytes"] for key in ("kernel", "efi", "root_pak", "system_pak"))
    automatic_mib = max(64, ((budget + 16 * MIB + 16 * MIB - 1) // (16 * MIB)) * 16)
    esp_mib = args.esp_mib or automatic_mib
    assert 64 <= esp_mib <= 512 and esp_mib % 16 == 0, "boot FAT must be 64..512 MiB in 16 MiB units"
    assert budget + 8 * MIB < esp_mib * MIB, "increase --esp-mib to fit both complete packages"
    plan["esp_mib"] = esp_mib
    iso_tree = work / "iso-root"
    (iso_tree / "EFI/BOOT").mkdir(parents=True)
    boot = iso_tree / "EFI/BOOT/efiboot.img"
    with boot.open("xb") as stream:
        stream.truncate(esp_mib * MIB)
    run("mkfs.vfat", "-F", "32", boot)
    run("mmd", "-i", boot, "::/EFI", "::/EFI/BOOT", "::/installer")
    destinations = {"efi": "::/EFI/BOOT/BOOTX64.EFI", "kernel": "::/installer/installer-kernel.elf",
                    "root_pak": "::/installer/installer-root.pak", "system_pak": "::/installer/system-payload.pak"}
    for key, destination in destinations.items():
        run("mcopy", "-i", boot, inputs[key]["path"], destination)
        assert hashlib.sha256(run("mtype", "-i", boot, destination).stdout).hexdigest() == inputs[key]["sha256"]
    for bus in args.buses:
        case = work / bus
        case.mkdir()
        iso = case / "source.iso"
        run("xorriso", "-as", "mkisofs", "-iso-level", "3", "-V", "XJ380_NATIVE_INSTALLER",
            "-eltorito-alt-boot", "-e", "EFI/BOOT/efiboot.img", "-no-emul-boot", "-o", iso, iso_tree)
        iso.chmod(0o444)
        target = case / "data.img"
        with target.open("xb") as stream:
            stream.truncate(TARGET_BYTES)
        assert sha(target) == checks.base.zero_digest(TARGET_BYTES)
        plan["cases"].append({"bus": bus, "source_iso": str(iso), "source_iso_sha256": sha(iso),
                              "target_initially_zero": True, "target_initial_sha256": sha(target)})
    save(work / "plan.json", plan)
    unchanged(plan)
    return plan


def qemu_command(case, plan, bus):
    return ["qemu-system-x86_64", "-machine", "q35", "-accel", "tcg", "-cpu", "max", "-m", "4096", "-smp", "4",
            "-bios", plan["inputs"]["bios"]["path"], "-display", "none", "-vga", "std", "-nic", "none",
            "-monitor", "none", "-qmp", "stdio", "-serial", "file:" + str(case / "serial.log"),
            "-no-reboot", "-device", "ahci,id=installbus",
            "-drive", f"if=none,id=source,format=raw,media=cdrom,readonly=on,file={case / 'source.iso'}",
            "-device", "ide-cd,bus=installbus.0,drive=source,bootindex=0",
            "-drive", f"if=none,id=target,format=raw,cache=writeback,file={case / 'data.img'}",
            "-device", "ide-hd,bus=installbus.1,drive=target" if bus == "ahci" else
            "nvme,drive=target,serial=XJ380-NATIVE-GUI"]


def mailbox(case):
    directory = case / "mailbox"
    for name in ("requests", "sent", "responses"):
        (directory / name).mkdir(parents=True, exist_ok=True)
    return directory


def send_qmp(process, message):
    data = memoryview(json.dumps(message).encode("utf-8") + b"\r\n")
    while data:
        written = process.stdin.write(data)
        assert written, "QMP stdin closed"
        data = data[written:]
    process.stdin.flush()


def dispatch_mailbox(directory, process, inflight):
    # One supervisor exclusively owns QMP stdin/stdout. Frontends publish a
    # complete request by rename, and never interleave protocol bytes or consume
    # each other's events/responses. Retain sent requests for the audit trail.
    # One outstanding command prevents a large HMP reply from filling stdout
    # while the publisher is blocked filling stdin with later requests.
    if inflight:
        return
    for request in sorted((directory / "requests").glob("*.json"))[:1]:
        identity = request.stem
        assert re.fullmatch(r"[0-9a-f]{32}", identity), "invalid mailbox request identity"
        assert not request.is_symlink() and request.stat().st_size <= 16384
        value = json.loads(request.read_text())
        assert value.get("id") == identity and value.get("execute") == "human-monitor-command"
        assert isinstance(value.get("arguments", {}).get("command-line"), str)
        assert identity not in inflight and not (directory / "responses" / request.name).exists()
        inflight.add(identity)
        send_qmp(process, value)
        request.rename(directory / "sent" / request.name)


def qmp_response(directory, identity, line):
    destination = directory / "responses" / (identity + ".json")
    temporary = destination.with_suffix(".tmp")
    temporary.write_bytes(line + b"\n")
    temporary.replace(destination)


def supervise(work, bus):
    """Own QEMU's stdio QMP, file mailbox, events and actual child exit code."""
    plan = load(work)
    case, _ = case_for(work, plan, bus)
    command = qemu_command(case, plan, bus)
    save(case / "qemu-command.json", command)
    directory = mailbox(case)
    process, events, failure, forced, inflight = None, [], None, False, set()

    def terminate(_signum, _frame):
        nonlocal forced
        forced = True
        if process and process.poll() is None:
            process.terminate()

    signal.signal(signal.SIGTERM, terminate)
    signal.signal(signal.SIGINT, terminate)
    started = time.time()
    with (case / "qemu.log").open("x") as output, (case / "qmp-events.jsonl").open("x") as event_log:
        try:
            process = subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=output,
                                       bufsize=0, cwd=ROOT, env={**os.environ, "TMPDIR": str(case)})
            save(case / "qemu-process.json", {"pid": process.pid, "supervisor_pid": os.getpid(), "started": started})
            deadline = time.monotonic() + 30
            buffer, capabilities, admitted = b"", False, False
            while process.poll() is None or select.select([process.stdout], [], [], 0)[0]:
                if admitted and process.poll() is None:
                    dispatch_mailbox(directory, process, inflight)
                assert admitted or time.monotonic() < deadline, "QMP capability negotiation timed out"
                if not select.select([process.stdout], [], [], 0.05)[0]:
                    continue
                chunk = os.read(process.stdout.fileno(), 65536)
                if not chunk:
                    break
                buffer += chunk
                while b"\n" in buffer:
                    line, buffer = buffer.split(b"\n", 1)
                    if not line.strip():
                        continue
                    message = json.loads(line)
                    event_log.write(line.decode("utf-8") + "\n")
                    event_log.flush()
                    if "event" in message:
                        events.append(message)
                    if "QMP" in message and not capabilities:
                        send_qmp(process, {"execute": "qmp_capabilities", "id": "native-capabilities"})
                        capabilities = True
                    if message.get("id") == "native-capabilities":
                        assert "return" in message, message
                        admitted = True
                        save(case / "control-ready.json", {"qmp_events_recorded": True,
                             "transport": "stdio-file-mailbox", "requests": str(directory / "requests")})
                    elif message.get("id") in inflight:
                        identity = message["id"]
                        qmp_response(directory, identity, line)
                        inflight.remove(identity)
            process.wait(timeout=15)
        except BaseException as error:
            failure, forced = repr(error), True
            if process and process.poll() is None:
                process.kill()
                process.wait(timeout=10)
        finally:
            if process:
                if process.stdin:
                    process.stdin.close()
                if process.stdout:
                    process.stdout.close()
            # A transport failure is an explicit command failure, never a
            # fabricated HMP success. This also unblocks waiting frontends.
            for identity in inflight:
                value = {"id": identity, "error": {"class": "GenericError", "desc": "QMP process exited before response"}}
                qmp_response(directory, identity, json.dumps(value).encode("utf-8"))
            guest = [event for event in events if event.get("event") == "SHUTDOWN" and
                     event.get("data", {}).get("guest") is True and
                     event.get("data", {}).get("reason") == "guest-shutdown"]
            save(case / "vm-result.json", {"returncode": process.returncode if process else None,
                 "guest_shutdown": guest, "forced_stop": forced or (case / "stop-requested.json").exists(),
                 "failure": failure, "runtime_seconds": time.time() - started,
                 "source_iso_unchanged": sha(case / "source.iso") ==
                     next(item["source_iso_sha256"] for item in plan["cases"] if item["bus"] == bus)})


def launch(work, plan, bus):
    required("qemu-system-x86_64")
    case, _ = case_for(work, plan, bus)
    assert not (case / "supervisor.json").exists() and not (case / "serial.log").exists(), "case was already attempted"
    assert sha(case / "data.img") == checks.base.zero_digest(TARGET_BYTES), "target must still be entirely zero"
    for item in plan["cases"]:
        other = work / item["bus"]
        assert not (other / "supervisor.json").exists() or (other / "vm-result.json").exists(), "only one VM at a time"
    with (case / "supervisor.log").open("x") as output:
        child = subprocess.Popen([sys.executable, str(Path(__file__)), "_supervise", "--work", str(work), "--bus", bus],
                                 stdin=subprocess.DEVNULL, stdout=output, stderr=output, start_new_session=True)
    save(case / "supervisor.json", {"pid": child.pid})
    deadline = time.monotonic() + 40
    while not (case / "control-ready.json").exists():
        assert child.poll() is None and time.monotonic() < deadline, "supervisor failed; inspect supervisor.log/qemu.log"
        time.sleep(0.1)
    print(bus, "running; QMP stdio mailbox:", case / "mailbox", flush=True)


def monitor(case, command):
    assert (case / "control-ready.json").exists(), "QMP supervisor is not ready"
    assert not (case / "vm-result.json").exists(), "QMP process already exited"
    directory = mailbox(case)
    identity = uuid.uuid4().hex
    save(directory / "requests" / (identity + ".json"),
         {"execute": "human-monitor-command", "arguments": {"command-line": command}, "id": identity})
    response = directory / "responses" / (identity + ".json")
    deadline = time.monotonic() + 20
    while not response.exists():
        if (case / "vm-result.json").exists():
            if command == "quit":
                return ""  # Explicit failure cleanup may close QMP immediately.
            raise AssertionError("QMP exited before command response: " + identity)
        assert time.monotonic() < deadline, "QMP mailbox timeout: " + identity
        time.sleep(0.02)
    value = json.loads(response.read_text())
    assert value.get("id") == identity and "error" not in value, value
    result = value.get("return")
    assert isinstance(result, str), value
    assert "unknown command" not in result.lower() and "error:" not in result.lower(), result
    return result


def ppm(path):
    data = path.read_bytes()
    match = re.match(rb"P6\s+(\d+)\s+(\d+)\s+255\s", data)
    assert match, "unsupported QEMU PPM screenshot"
    width, height = map(int, match.groups())
    pixels = data[match.end():]
    assert len(pixels) == width * height * 3
    return width, height, pixels


def screenshot(case, name="screen"):
    directory = case / "screens"
    directory.mkdir(exist_ok=True)
    stamp = str(time.time_ns()) + "-" + name
    raw, output = directory / (stamp + ".ppm"), directory / (stamp + ".png")
    monitor(case, "screendump " + str(raw))
    width, height, pixels = ppm(raw)

    def chunk(kind, content):
        return struct.pack(">I", len(content)) + kind + content + struct.pack(">I", zlib.crc32(kind + content) & 0xffffffff)

    rows = b"".join(b"\0" + pixels[y * width * 3:(y + 1) * width * 3] for y in range(height))
    output.write_bytes(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)) +
                       chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b""))
    body = b"".join(pixels[(y * width + 24) * 3:(y * width + width - 24) * 3]
                    for y in range(112, max(113, height - 142)))
    green = sum(pixels[(y * width + x) * 3:(y * width + x) * 3 + 3] == b"\x1e\xad\x63"
                for y in range(145, min(190, height)) for x in range(40, max(41, width - 40)))
    result = {"png": str(output), "sha256": sha(output), "width": width, "height": height,
              "panel_sha256": hashlib.sha256(body).hexdigest(), "success_title_green_pixels": green}
    save(case / "latest-screen.json", result)
    return result


def serial(case):
    content = (case / "serial.log").read_text(errors="replace") if (case / "serial.log").exists() else ""
    for marker in ("Page fault virtual address (cr2)", "NATIVE_INSTALLER_WINDOW", "KERNEL PANIC", "Assertion failed",
                   "no system-root fallback", "installer: native user launch result=-",
                   "graphics: installer launch result=-"):
        assert marker not in content, "guest fault or forbidden probe: " + marker
    return content


def wait_for(case, predicate, timeout, label):
    deadline, report = time.monotonic() + timeout, 0
    while time.monotonic() < deadline:
        value = predicate()
        if value:
            return value
        assert not (case / "vm-result.json").exists(), "VM exited before " + label
        if time.monotonic() - report >= 30:
            print(case.name, "waiting for", label, flush=True)
            report = time.monotonic()
        time.sleep(0.2)
    raise AssertionError("timeout waiting for " + label + "; inspect " + str(case))


def move_click(case, x, y, scale):
    # Native mouse preferences scale PS/2 deltas; --mouse-scale describes the
    # guest multiplier. Small events avoid PS/2 overflow and cursor coalescing.
    assert scale > 0 and x >= 0 and y >= 0
    monitor(case, "mouse_button 0")
    for _ in range(32):
        monitor(case, "mouse_move -100 -100")
        time.sleep(0.01)
    dx, dy = round(x / scale), round(y / scale)
    while dx or dy:
        ax, ay = min(32, dx), min(32, dy)
        monitor(case, f"mouse_move {ax} {ay}")
        dx, dy = dx - ax, dy - ay
        time.sleep(0.02)
    monitor(case, "mouse_button 1")
    time.sleep(0.1)
    monitor(case, "mouse_button 0")


def changed_panel(case, before, timeout):
    previous, stable = None, 0

    def changed():
        nonlocal previous, stable
        serial(case)
        image = screenshot(case, "render")
        value = image["panel_sha256"]
        stable = stable + 1 if value == previous and value != before else 0
        previous = value
        return image if stable >= 2 else None

    return wait_for(case, changed, timeout, "a changed and stable rendered page")


def wait_ready(case, timeout):
    def ready():
        content = serial(case)
        return (re.search(r"installer: root publication result=0 .*published=1", content) and
                re.search(r"installer: native user launch result=([0-9]+)(?:\s|$)", content) and
                re.search(r"graphics: installer launch result=([0-9]+)(?:\s|$)", content) and
                "Creating User Process. Process Name: installer" in content)

    wait_for(case, ready, timeout, "production private root publication and native user launch")
    time.sleep(2)
    image = screenshot(case, "ready")
    assert image["width"] >= 640 and image["height"] >= 480, "installer disabled by small display"
    return image


def wait_success(case, plan, timeout):
    next_capture = 0

    def success():
        nonlocal next_capture
        content = serial(case)
        durable = re.search(r"FACTORY: phase=12 records=(\d+) data=(\d+)", content)
        if not durable:
            return None
        assert tuple(map(int, durable.groups())) == (plan["records"], plan["package_data_bytes"])
        if time.monotonic() < next_capture:
            return None
        next_capture = time.monotonic() + 2
        image = screenshot(case, "job-status")
        # This unique green heading is only drawn by the production UI after
        # native QUERY returns SUCCEEDED/error0/ACTIVATION_DURABLE and no
        # IO_FAILED/OUTCOME_UNKNOWN. Factory phase alone is insufficient.
        if image["success_title_green_pixels"] < 12:
            return None
        result = {"real_gui_native_query_success": True, "factory_activation_durable": True,
                  "records": int(durable[1]), "package_data_bytes": int(durable[2]), "screen": image}
        save(case / "success-screen.json", result)
        return result

    return wait_for(case, success, timeout, "native durable success heading and factory phase 12")


def wait_shutdown(case, timeout):
    deadline = time.monotonic() + timeout
    while not (case / "vm-result.json").exists():
        serial(case)
        assert time.monotonic() < deadline, "guest did not shut down; inspect the last screenshot"
        time.sleep(0.2)
    result = json.loads((case / "vm-result.json").read_text())
    assert result["returncode"] == 0 and result["guest_shutdown"] and not result["forced_stop"]
    assert result["failure"] is None and result["source_iso_unchanged"]
    return result


def interact(work, plan, bus, action, timeout, scale=1.0, x=None, y=None):
    case, _ = case_for(work, plan, bus)
    if action == "wait-shutdown":
        return wait_shutdown(case, timeout)
    assert not (case / "vm-result.json").exists(), "guest already exited"
    if action == "stop":
        save(case / "stop-requested.json", {"failure_cleanup": True})
        monitor(case, "quit")
        return
    if action == "enter":
        return monitor(case, "sendkey ret")
    if action == "screenshot":
        result = screenshot(case)
        print(json.dumps(result, indent=2), flush=True)
        return result
    if action == "wait-ready":
        return wait_ready(case, timeout)
    if action == "wait-success":
        return wait_success(case, plan, timeout)
    if action == "auto":
        # EFI's normal selection/menu route is retained; Enter only accepts its
        # selected boot entry and cannot set a kernel/session readiness flag.
        time.sleep(8)
        interact(work, plan, bus, "enter", timeout, scale)
        wait_ready(case, timeout)
        for step in ("english", "target", "next", "submit", "wait-success", "poweroff"):
            interact(work, plan, bus, step, timeout, scale)
        return wait_shutdown(case, 120)
    before = screenshot(case, "before-" + action)
    width, height = before["width"], before["height"]
    assert width >= 640 and height >= 480
    coordinates = {"english": (width - 147, 40), "target": (200, 186),
                   "next": (width - 117, height - 40), "submit": (width - 143, height - 40),
                   "poweroff": (width - 117, height - 40)}
    if action == "submit":
        assert (case / "confirm-screen.json").exists(), "run next and wait for its new rendered page first"
    if action == "poweroff":
        assert (case / "success-screen.json").exists() and before["success_title_green_pixels"] >= 12
    if action == "click":
        assert x is not None and y is not None and x < width and y < height
        position = x, y
    else:
        position = coordinates[action]
    move_click(case, *position, scale)
    if action == "next":
        image = changed_panel(case, before["panel_sha256"], min(timeout, 45))
        save(case / "confirm-screen.json", image)
    elif action == "submit":
        image = changed_panel(case, before["panel_sha256"], min(timeout, 90))
        save(case / "submitted-screen.json", image)
    elif action == "poweroff":
        return wait_shutdown(case, 120)
    else:
        time.sleep(1)
        return screenshot(case, "after-" + action)


def verify(work, plan, bus):
    required("sgdisk", "e2fsck", "fsck.fat", "debugfs", "mtype")
    case, record = case_for(work, plan, bus)
    shutdown = wait_shutdown(case, 1)
    assert (case / "success-screen.json").exists(), "durable native UI result was not observed"
    assert not (case / "offline-result.json").exists(), "offline verification was already attempted/completed"
    disk = case / "data.img"
    assert disk.stat().st_size == TARGET_BYTES and sha(disk) != record["target_initial_sha256"]
    layout = images.partition_layout("ext4", 768, 64)
    disk_guid, partitions = checks.base.gpt(disk)
    assert len(partitions) == 2
    root, esp = case / "root.img", case / "esp.img"
    for output, (_, first, last, _) in zip((root, esp), layout):
        assert not output.exists(), "use a fresh verification directory; partition snapshot already exists"
        checks.sparse_partition(disk, output, first * 512, (last - first + 1) * 512)
    binding_bytes = run("mtype", "-i", esp, "::/EFI/XJ380/root.bin").stdout
    binding = images.parse_root_binding(binding_bytes)
    expected = {"disk": binding["disk_guid"], "root": binding["root_guid"], "esp": binding["esp_guid"],
                "filesystem": binding["filesystem_uuid"]}
    assert len(set(expected.values())) == 4 and all(value.int and value.version == 4 for value in expected.values())
    assert str(expected["disk"]) == disk_guid
    images.verify_gpt(disk, layout, expected)
    gpt = run("sgdisk", "-v", disk)
    assert b"No problems found" in gpt.stdout
    (case / "gpt-check.log").write_bytes(gpt.stdout + gpt.stderr)
    for program, image in (("e2fsck", root), ("fsck.fat", esp)):
        result = run(program, "-fn" if program == "e2fsck" else "-n", image)
        (case / (program + ".log")).write_bytes(result.stdout + result.stderr)
    with root.open("rb") as stream:
        stream.seek(1024)
        superblock = stream.read(1024)
    assert struct.unpack_from("<H", superblock, 56)[0] == 0xef53
    assert not (struct.unpack_from("<I", superblock, 96)[0] & 4), "journal recovery flag remains set"
    assert struct.unpack_from("<I", superblock, 232)[0] == 0, "orphan chain remains set"
    assert uuid.UUID(bytes=superblock[104:120]) == expected["filesystem"]
    tree = checks.verify_tree(root, json.loads((work / "manifest.json").read_text()), case)
    kernel = run("mtype", "-i", esp, "::/system/kernel.krl").stdout
    loader = run("mtype", "-i", esp, "::/EFI/BOOT/BOOTX64.EFI").stdout
    assert hashlib.sha256(kernel).hexdigest() == plan["inputs"]["kernel"]["sha256"]
    assert hashlib.sha256(loader).hexdigest() == plan["inputs"]["efi"]["sha256"]
    assert (binding["kernel_size"], binding["kernel_crc32c"]) == (len(kernel), encoder.crc32c(kernel))
    absent = subprocess.run(["mtype", "-i", str(esp), "::/system/activept.cfk"], capture_output=True)
    assert absent.returncode, "legacy root marker must not be installed in the minimal ESP"
    (case / "binding.bin").write_bytes(binding_bytes)
    unchanged(plan)
    result = {"result": "PASS", "bus": bus, "production_efi_private_root_gui_native_syscall_worker": True,
              "guest_shutdown": shutdown, "gpt_crc_and_binding_identities_verified": True,
              "root_fsck_exit": 0, "esp_fsck_exit": 0, "journal_recovery_needed": False, "orphan": 0,
              "tree": tree, "binding_kernel_efi_exact": True, "source_iso_unchanged": True,
              "target_initially_zero": True, "target_sha256": sha(disk), "probe_kernel": False,
              "ready_override": False, "ninja_invoked": False, "host_ext4_formatter_used": False,
              "preparation_runner_sha256": plan["runner_sha256"], "execution_runner_sha256": sha(Path(__file__))}
    save(case / "offline-result.json", result)
    print(bus, "production GUI/native install and independent Linux readback PASS", flush=True)
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("phase", choices=("prepare", "launch", "interact", "verify", "all", "_supervise"))
    parser.add_argument("--work", type=Path)
    parser.add_argument("--root-pak", type=Path)
    parser.add_argument("--system-pak", type=Path)
    parser.add_argument("--bios", type=Path, default=ROOT / "OVMF.fd")
    parser.add_argument("--esp-mib", type=int, default=0,
                        help="El Torito source FAT size; default auto 64..512 MiB, target ESP remains 64 MiB")
    parser.add_argument("--buses", choices=("ahci", "nvme"), nargs="+", default=["ahci", "nvme"])
    parser.add_argument("--bus", choices=("ahci", "nvme"), default="ahci")
    parser.add_argument("--timeout", type=int, default=1800)
    parser.add_argument("--mouse-scale", type=float, default=1.0, help="guest PS/2 preference multiplier")
    parser.add_argument("--action", choices=("auto", "enter", "wait-ready", "screenshot", "english", "target", "next",
                        "submit", "wait-success", "poweroff", "wait-shutdown", "click", "stop"), default="screenshot")
    parser.add_argument("--x", type=int)
    parser.add_argument("--y", type=int)
    args = parser.parse_args()
    assert args.timeout > 0 and args.mouse_scale > 0
    if args.phase in ("prepare", "all"):
        assert args.root_pak and args.system_pak, "both --root-pak PAK1 and --system-pak PAK2 are required"
    else:
        assert args.work, "an existing --work directory is required"
    work = owned_work(args.work or tempfile.mkdtemp(prefix="xj380-native-gui-"))
    print("Production native installer workspace:", work, flush=True)
    if args.phase == "_supervise":
        return supervise(work, args.bus)
    if args.phase in ("prepare", "all"):
        plan = prepare(args, work)
        if args.phase == "prepare":
            print("Prepared only; no build or VM ran.", flush=True)
            return
    else:
        plan = load(work)
    try:
        if args.phase == "launch":
            launch(work, plan, args.bus)
        elif args.phase == "interact":
            interact(work, plan, args.bus, args.action, args.timeout, args.mouse_scale, args.x, args.y)
        elif args.phase == "verify":
            verify(work, plan, args.bus)
        elif args.phase == "all":
            results = []
            for item in plan["cases"]:
                launch(work, plan, item["bus"])
                interact(work, plan, item["bus"], "auto", args.timeout, args.mouse_scale)
                results.append(verify(work, plan, item["bus"]))
            save(work / "results.json", {"result": "PASS", "cases": results})
    finally:
        unchanged(plan)


if __name__ == "__main__":
    main()
