"""MP3 duration + audio-player input path; no sound card or encoder required."""
from pathlib import Path
import os
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


def silent_mp3(rate, count):
    # Layer III: zero side information and zero spectral data encode silence.
    # No Xing table. Alternating bitrates force a real VBR scan, with >128
    # frames and >64 KiB to exercise multiple batches and pread offsets.
    data = bytearray(b'ID3\x04\x00\x00\x00\x00\x00\x04test')
    for i in range(count):
        if rate == 44100:
            index, bitrate = ((9, 128), (12, 224))[i % 2]
            header = bytes([0xff, 0xfb, (index << 4) | ((i % 2) << 1), 0])
            size = 144000 * bitrate // rate + i % 2
        else:
            header = bytes([0xff, 0xe3, 0x44, 0xc0])  # MPEG 2.5 / 12 kHz / 32 kbps
            size = 72000 * 32 // rate
        data.extend(header + bytes(size - 4))
    return data


class AudioSeekTests(unittest.TestCase):
    def test_mp3_input_and_duration(self):
        with tempfile.TemporaryDirectory(prefix='xj380-seek-') as name:
            work = Path(name)
            cxx = os.environ.get('CXX', 'g++')
            objects = []
            for source in ('user/xapi/xmp3.cpp', 'user/xapi/xaudio_player.cpp', 'tests/audio_seek_input.cpp'):
                obj = work / (Path(source).name + '.o')
                subprocess.run([cxx, '-std=c++11', '-O2', '-ffreestanding', '-fno-builtin', '-fno-exceptions',
                                '-fshort-wchar', '-ffunction-sections', '-fdata-sections', '-nostdinc',
                                '-Iuser/xapi/include', '-Iuser/include', '-Iinclude', '-c', source, '-o', str(obj)],
                               cwd=ROOT, check=True)
                objects.append(str(obj))
            # Reuse the existing host permission, worker and partial-write PCM adapters.
            adapter = (ROOT / 'tests/audio_player_harness.cpp').read_text().split('static void check_mp3(')[0]
            adapter += r'''
#include <cstdlib>
extern "C" int check_seek_input(const char *, XAudioU64);
int main(int argc, char **argv)
{
    assert(argc == 3);
    int line = check_seek_input(argv[1], strtoull(argv[2], nullptr, 10));
    if (line) std::fprintf(stderr, "audio_seek_input.cpp failed at line %d\n", line);
    return line != 0;
}
'''
            source = work / 'adapters.cpp'
            source.write_text(adapter)
            binary = work / 'seek'
            subprocess.run([cxx, '-std=c++17', '-pthread', '-Itests', str(source), *objects, '-Wl,--gc-sections',
                            '-Wl,--wrap=usleep', '-o', str(binary)], cwd=ROOT, check=True)
            for rate, frames, samples, trailer in ((44100, 540, 1152, b""), (12000, 256, 576, b""),
                                                   (44100, 540, 1152, b"TAG" + bytes(125))):
                with self.subTest(rate=rate, id3v1=bool(trailer)):
                    path = work / 'test.mp3'
                    path.write_bytes(silent_mp3(rate, frames) + trailer)
                    subprocess.run([str(binary), str(path), str(frames * samples * 10**9 // rate)],
                                   timeout=30, check=True)


if __name__ == '__main__':
    unittest.main()
