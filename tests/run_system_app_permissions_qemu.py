#!/usr/bin/env python3
"""Test system-app VFS defaults and GUI startup in a disposable ext4 image."""
import argparse
import sys
from pathlib import Path
import importlib.util
import json
import os
import re
import shutil
import struct
import subprocess
import tempfile
import time

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
from tools.build_guard import require_unlocked

require_unlocked(ROOT)
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--image', type=Path, default=ROOT / 'XJ380.img')
parser.add_argument('--artifact-dir', type=Path)
args = parser.parse_args()
if args.artifact_dir:
    WORK = args.artifact_dir.resolve()
    WORK.mkdir(parents=True, exist_ok=False)
else:
    WORK = Path(tempfile.mkdtemp(prefix='xj380-system-app-permissions-qemu-'))
print('QEMU artifacts:', WORK, flush=True)
sys.dont_write_bytecode = True
(WORK / 'result.json').write_text(json.dumps({'status': 'PREPARING'}) + '\n')

def run(args, **kwargs):
    return subprocess.run(args, check=True, **kwargs)

for kind in range(5):
    obj, binary = WORK / f'probe-{kind}.o', WORK / f'probe-{kind}.elf'
    run(['clang++', '-O2', '-std=c++17', '-Wall', '-Wextra', '-Werror', '-ffreestanding', '-fno-builtin',
         '-fno-pie', '-fno-stack-protector', '-fno-exceptions', '-fno-rtti', '-mno-red-zone', '-nostdinc',
         '-DPROBE_KIND=' + str(kind), '-I', str(ROOT / 'user/xapi/include'), '-I', str(ROOT / 'include'),
         '-c', str(ROOT / 'tests/system_app_permissions_runtime_probe.cpp'), '-o', str(obj)])
    libraries = []
    if kind == 0:
        graph = (ROOT / 'build.ninja').read_text()
        edge = next(line for line in graph.splitlines() if line.startswith('build out/login.elf: user_ld '))
        inputs = edge.split(': user_ld ', 1)[1].split(' ||', 1)[0].split()
        omitted = {'out/login/login.o', 'out/xapi/arch/x86_64/crt0.S.o', 'out/xapi/start.cpp.o'}
        libraries = [str(ROOT / item) for item in inputs if item not in omitted]
    run(['ld', '-Ttext=0x400000', '-e', '_start', '--build-id=none', '-z', 'noexecstack',
         '--start-group', str(obj), *libraries, '--end-group', '-o', str(binary)])

original = args.image.resolve(strict=True)
before = (original.stat().st_size, original.stat().st_mtime_ns)
disk, root_image = WORK / 'system.img', WORK / 'root.img'
run(['cp', '--reflink=auto', '--sparse=always', str(original), str(disk)])
with disk.open('rb') as source:
    source.seek(512)
    header = source.read(512)
    assert header[:8] == b'EFI PART'
    source.seek(struct.unpack_from('<Q', header, 72)[0] * 512)
    entries = source.read(256)
    assert entries[:16] == bytes.fromhex('af3dc60f838472478e793d69d8477de4'), 'expected ext4 root in GPT partition 1'
    first, last = struct.unpack_from('<QQ', entries, 32)
    esp_first = struct.unpack_from('<Q', entries, 128 + 32)[0]
    source.seek(first * 512)
    with root_image.open('wb') as target:
        remaining = (last - first + 1) * 512
        while remaining:
            chunk = source.read(min(4 * 1024 * 1024, remaining))
            assert chunk
            if chunk.count(0) == len(chunk):
                target.seek(len(chunk), 1)
            else:
                target.write(chunk)
            remaining -= len(chunk)
        target.truncate()

recovery = subprocess.run(['e2fsck', '-f', '-y', str(root_image)], capture_output=True)
(WORK / 'fixture-fsck.log').write_bytes(recovery.stdout + recovery.stderr)
assert recovery.returncode in (0, 1), recovery.stderr

def debug(command):
    return subprocess.run(['debugfs', '-w', '-R', command, str(root_image)], check=True, capture_output=True)

def mkdir(path):
    if b'Type: directory' not in debug('stat ' + path).stdout:
        debug('mkdir ' + path)

def install(source, target):
    debug('rm ' + target)
    result = debug('write ' + str(source) + ' ' + target)
    assert b'Allocated inode:' in result.stdout, (result.stdout, result.stderr)

kernel = ROOT / 'out/kernel.krl'
install(kernel, '/system/kernel.krl')
for module in sorted((ROOT / 'out').glob('*.sys')):
    install(module, '/system/mod/' + module.name)
for app in ['desktop', 'dock', 'calendar', 'filedlg', 'shell', 'launcher']:
    install(ROOT / 'out' / (app + '.elf'), f'/apps/system/{app}/{app}.elf')
for path in ['/apps/system/permissions-probe', '/apps/permissions-probe', '/users/vfsprobe',
             '/users/vfsprobe/desktop', '/users/vfsprobe/picture']:
    mkdir(path)
install(WORK / 'probe-0.elf', '/apps/system/login/login.elf')
install(WORK / 'probe-1.elf', '/apps/system/permissions-probe/probe.elf')
install(WORK / 'probe-2.elf', '/apps/permissions-probe/probe.elf')
install(WORK / 'probe-3.elf', '/root-permissions-probe.elf')
install(WORK / 'probe-4.elf', '/apps/permissions-probe/exec.elf')
data = WORK / 'owned.txt'
data.write_text('permission probe data\n')
for path in ['/apps/system/permissions-probe/owned.txt', '/apps/permissions-probe/owned.txt', '/ordinary-probe.txt']:
    install(data, path)

def account(name, kind, password):
    bits = [True, True, False, False, False, False, False] if kind == 3 else [True] * 7
    return struct.pack('<64si7?5xQQi64s4x', name.encode(), kind, *bits, 0, 0, 0, password.encode())
accounts = WORK / 'usereg.dat'
accounts.write_bytes(struct.pack('<i4x', 2) + account('Root', 0, '') + account('vfsprobe', 3, 'test') + bytes(168 * 126))
for suffix in ['', '.pending', '.commit']:
    debug('rm /system/config/usereg.dat' + suffix)
install(accounts, '/system/config/usereg.dat')
settings = WORK / 'settings.json'
settings.write_text('{"language":1,"input_method":{"mode":"en"}}\n')
install(settings, '/users/vfsprobe/settings.json')
with disk.open('r+b') as target, root_image.open('rb') as source:
    target.seek(first * 512)
    shutil.copyfileobj(source, target, 4 * 1024 * 1024)

spec = importlib.util.spec_from_file_location('disk_builder', ROOT / 'OpenXJ380/tools/make_disk_image.py')
builder = importlib.util.module_from_spec(spec)
spec.loader.exec_module(builder)
volume = str(disk) + '@@' + str(esp_first * 512)
binding_path = WORK / 'root.bin'
run(['mcopy', '-i', volume, '::/EFI/XJ380/root.bin', str(binding_path)])
binding = builder.parse_root_binding(binding_path.read_bytes())
size, checksum = builder.file_fingerprint(kernel)
binding_path.write_bytes(builder.root_binding(binding['disk_guid'], binding['root_guid'], binding['esp_guid'],
                                              binding['filesystem_uuid'], size, checksum))
for source, target in [(kernel, '::/system/kernel.krl'), (ROOT / 'out/BOOTX64.efi', '::/EFI/BOOT/BOOTX64.EFI'),
                       (binding_path, '::/EFI/XJ380/root.bin')]:
    run(['mcopy', '-o', '-i', volume, str(source), target])
serial = WORK / 'serial.log'
command = ['qemu-system-x86_64', '-machine', 'q35', '-cpu', 'max', '-accel', 'tcg,thread=multi',
           '-m', '1024', '-smp', '4', '-bios', str(ROOT / 'OVMF.fd'), '-display', 'none', '-monitor', 'stdio',
           '-no-reboot', '-serial', 'file:' + str(serial), '-nic', 'none', '-drive',
           f'if=none,id=system,format=raw,file={disk},cache=writeback', '-device', 'ahci,id=ahci',
           '-device', 'ide-hd,bus=ahci.0,drive=system,bootindex=0']
(WORK / 'command.json').write_text(json.dumps(command, indent=2) + '\n')
result = {'status': 'RUNNING', 'cpus': 4}
print('Starting QEMU', flush=True)
with (WORK / 'qemu.log').open('w') as log:
    process = subprocess.Popen(command, stdin=subprocess.PIPE, stdout=log, stderr=log, text=True,
                               cwd=ROOT, env={**os.environ, 'TMPDIR': str(WORK)})
    try:
        start, last_enter, completed_at = time.monotonic(), 0, None
        while process.poll() is None and time.monotonic() - start < 150:
            content = serial.read_text(errors='replace') if serial.exists() else ''
            plain = re.sub(r'\[xapi-serial task=[^\]\n]*\] ', '', content)
            elapsed = time.monotonic() - start
            if 'Root Dir Open Success.' not in content and elapsed > 5 and elapsed - last_enter > 3:
                process.stdin.write('sendkey ret 40\n'); process.stdin.flush(); last_enter = elapsed
            if 'SYSAPP_VFS COMPLETE' in plain and completed_at is None:
                completed_at = elapsed
                print('Guest permission probe finished', flush=True)
            if 'Kernel Panic' in content or 'SYSAPP_VFS FAIL ' in plain or 'ROOT: STOP' in content:
                break
            if completed_at is not None and elapsed > completed_at + 12:
                process.stdin.write('screendump ' + str(WORK / 'desktop.ppm') + '\n')
                process.stdin.flush()
                time.sleep(1)
                break
            time.sleep(.25)
        content = serial.read_text(errors='replace') if serial.exists() else ''
        plain = re.sub(r'\[xapi-serial task=[^\]\n]*\] ', '', content)
        (WORK / 'serial-plain.log').write_text(plain)
        lines = [line for line in plain.splitlines() if 'SYSAPP_VFS ' in line]
        result['probe_lines'] = lines
        result['checks'] = sum('SYSAPP_VFS PASS ' in line for line in lines)
        result['failures'] = [line for line in lines if 'SYSAPP_VFS FAIL ' in line]
        result['desktop_launch'] = bool(re.search(r'graphics: desktop launch pid=[1-9]\d*', content))
        result['dock_launch'] = bool(re.search(r'graphics: dock launch attempt=\d+ pid=[1-9]\d*', content))
        result['window_timeout'] = 'window startup timed out' in content
        result['original_image_unchanged'] = before == (original.stat().st_size, original.stat().st_mtime_ns)
        result['status'] = ('PASS' if 'SYSAPP_VFS COMPLETE PASS' in plain and not result['failures'] and
                            result['desktop_launch'] and result['dock_launch'] and not result['window_timeout'] and
                            result['original_image_unchanged'] else 'FAIL')
    finally:
        if process.poll() is None:
            process.stdin.write('quit\n'); process.stdin.flush()
            try:
                process.wait(timeout=10)
            except subprocess.TimeoutExpired:
                process.kill(); process.wait(timeout=5)
        result['qemu_exit_code'] = process.returncode
(WORK / 'result.json').write_text(json.dumps(result, indent=2) + '\n')
print(json.dumps(result, indent=2), flush=True)
raise SystemExit(0 if result['status'] == 'PASS' else 1)
