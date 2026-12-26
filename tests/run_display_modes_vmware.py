"""Verify desktop layout, scanout, confirmation and rollback on a fresh Workstation image."""
import argparse
import json
from pathlib import Path
import struct
import time

from run_graphics_desktop_vmware import DesktopConsole, ROOT, digest, ppm_to_png
from tools.build_guard import require_unlocked
from vmware_desktop_host import run_desktop


class DisplayConsole(DesktopConsole):
    def pointer(self, x, y, buttons=0):
        # Workstation reports an absolute pointer. Do not spend the confirmation
        # interval walking a simulated relative device across a 4K canvas.
        self.observer.session.send(struct.pack('>BBHH', 5, buttons, x, y))
        time.sleep(.14)

    def capture(self, label, size=None, modal=None):
        deadline = time.monotonic() + 12
        while time.monotonic() < deadline:
            self.serial()
            frame = self.observer.latest()
            if frame:
                width, height, pixels = frame
                x, y = width // 2 - 300, height // 2 - 50
                # The confirmation shares the blue input dialog, its white
                # status line and the two native gray buttons.
                def pixel(dx, dy):
                    offset = 3 * ((y + dy) * width + x + dx)
                    return pixels[offset:offset + 3].hex()

                def gray_button(dx):
                    r, g, b = bytes.fromhex(pixel(dx, 73))
                    return 150 < r < 250 and abs(r - g) <= 3 and abs(r - b) <= 3

                dialog = (width >= 640 and height >= 480 and pixel(1, 0) == '007acc'
                          and pixel(586, 50) == 'ffffff' and gray_button(493) and gray_button(551))
                # A resize first yields a blank frame of the right dimensions.
                # Wait for the control center's header before accepting rollback.
                header = 3 * (118 * width + 32)
                painted = pixels[header:header + 3] == bytes.fromhex('00a2e8')
                ready = modal is None or (dialog == modal and (painted or label == 'desktop'))
                if (size is None or size == (width, height)) and ready:
                    break
            time.sleep(.15)
        else:
            if frame:
                self.capture('unexpected-' + label)
            raise AssertionError(f'{label}: expected {size}, dialog={modal}, got '
                                 f'{frame[:2] if frame else None}, log={self.serial()[-900:]}')
        path = self.work / (label + '.ppm')
        path.write_bytes(f'P6\n{width} {height}\n255\n'.encode() + pixels)
        ppm_to_png(path, path.with_suffix('.png'))
        self.timeline.append({'frame': label, 'size': [width, height], 'dialog': dialog})
        print(label, width, height, 'dialog' if dialog else '', flush=True)
        return frame

    def choose(self, keys, size, label):
        self.click(self.initial_size[0] - 190, 290)
        time.sleep(.65)
        if label == 'small':
            self.capture('dropdown', self.initial_size, False)
        for code in keys:
            self.key(code)
        time.sleep(.35)
        before = self.serial().count('awaiting confirmation')
        self.key(0xff0d)
        self.wait(lambda log: log.count('awaiting confirmation') > before, 15, label)
        start = time.monotonic()
        self.capture(label, size, True)
        assert f'layout={size[0]}x{size[1]} scanout={size[0]}x{size[1]}' in self.serial()
        return start

    def exercise(self, viewport, expected_default):
        self.wait(lambda log: 'Process Name: login' in log and 'runtime display modes available' in log, 120, 'login')
        time.sleep(3)
        log = self.serial()
        self.initial_size = expected_default
        if viewport:
            assert f'display bounds={viewport[0]}x{viewport[1]} source=guestinfo' in log, log[-1000:]
        assert f'display default mode={expected_default[0]}x{expected_default[1]}' in log
        self.capture('login', self.initial_size)
        # The input image must be a clean build with no accounts. The username
        # and password are test fixtures confined to the disposable disk.
        for word, end in [('test', 0xff09), ('display123', 0xff09), ('display123', 0xff0d)]:
            for character in word:
                self.key(ord(character))
            self.key(end)
        self.wait(lambda log: 'graphics: dock launch attempt=' in log, 40, 'desktop')
        time.sleep(3)
        self.click(74, self.initial_size[1] - 45)
        self.wait(lambda log: 'Process Name: ctrlmenu' in log, 30, 'settings')
        time.sleep(2)
        self.click(601, 85)
        time.sleep(1)
        self.capture('settings', self.initial_size, False)

        home, end, down, up = 0xff50, 0xff57, 0xff54, 0xff52
        self.choose([end], (640, 480), 'small')
        self.key(0xff1b)
        self.capture('escape', self.initial_size, False)
        time.sleep(1)
        self.choose([end] + [up] * 4, (1280, 720), '720p')
        self.click(90, 280)  # A click on an underlying category must be ignored.
        self.capture('outside-click', (1280, 720), True)
        self.click(906, 390)
        self.capture('cancel', self.initial_size, False)
        time.sleep(1)
        start = self.choose([home] + [down] * 4, (2560, 1440), '1440p')
        time.sleep(4)
        self.capture('countdown', (2560, 1440), True)
        # Only the timer should change inside the white status line.
        def status_line(label):
            data = (self.work / (label + '.ppm')).read_bytes().split(b'\n', 3)[3]
            return b''.join(data[3 * (row * 2560 + 994):3 * (row * 2560 + 1566)] for row in range(708, 732))

        assert status_line('1440p') != status_line('countdown')
        self.wait(lambda log: 'display confirmation expired' in log, 25, 'expiry')
        elapsed = time.monotonic() - start
        assert 14 <= elapsed <= 21, elapsed
        self.capture('timeout', self.initial_size, False)
        time.sleep(1)
        self.choose([home], (3840, 2160), '4k')
        self.click(2186, 1110)
        self.capture('revert', self.initial_size, False)
        time.sleep(1)
        self.choose([home] + [down] * 11, (1920, 1080), '1080p')
        self.click(1168, 570)
        self.capture('confirmed', (1920, 1080), False)
        self.click(334, 82)
        time.sleep(.8)
        self.click(850, 1055)
        self.wait(lambda log: 'Process ctrlmenu exit with code 0' in log, 15, 'close')
        time.sleep(16)
        self.capture('desktop', (1920, 1080), False)
        assert self.serial().count('display mode rolled back') == 4
        return {'viewport': viewport, 'default': self.initial_size, 'timeout_seconds': elapsed,
                'timeline': self.timeline}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--image', type=Path, default=ROOT / 'XJ380.img')
    parser.add_argument('--artifact-dir', type=Path, required=True)
    parser.add_argument('--vmrun', type=Path,
                        default=Path('/mnt/c/Program Files (x86)/VMware/VMware Workstation/vmrun.exe'))
    def dimensions(value):
        w, h = map(int, value.split('x'))
        if not (0 < w <= 16384 and 0 < h <= 16384):
            raise argparse.ArgumentTypeError('expected WIDTHxHEIGHT')
        return w, h

    parser.add_argument('--viewport', type=dimensions)
    parser.add_argument('--expected-default', type=dimensions, default=(1280, 768))
    args = parser.parse_args()
    require_unlocked(ROOT)
    work = args.artifact_dir.resolve()
    work.mkdir(mode=0o700)
    original = digest(args.image)

    def exercise(observer, endpoint, serial):
        return DisplayConsole(observer, endpoint, serial, work).exercise(args.viewport, args.expected_default)

    result = run_desktop(work, args.image, args.vmrun, exercise, display_profile='default', viewport=args.viewport)
    assert digest(args.image) == original
    result['source_sha256'] = original
    (work / 'result.json').write_text(json.dumps(result, indent=2) + '\n')


if __name__ == '__main__':
    main()
