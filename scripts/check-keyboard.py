#!/usr/bin/env python3
"""Host tests of the input devices: the I2C engine core, the bridge's frames, the touchpad conversion, the HID devices with stubs, when
the on-screen keyboard shows, when the touch screen gets its firmware again, and the pen's frames, events and HID device."""
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

PACKAGE = Path(__file__).resolve().parents[1] / 'package'
TESTS = PACKAGE / 'tests'


def main():
    if not shutil.which('clang') or not shutil.which('clang++'):
        sys.exit('clang not found')
    flags = ['-Wall', '-Wextra', '-Werror', '-O1', '-g', '-fsanitize=address,undefined', '-fno-sanitize-recover=all']
    with tempfile.TemporaryDirectory() as folder:
        folder = Path(folder)

        def test(name, *command):
            program = folder / name
            subprocess.run([*map(str, command), '-o', str(program)], check=True)
            print(f'== {name}', flush=True)
            subprocess.run([str(program)], check=True)

        c = ['clang', '-std=c11', *flags]
        test('geni', *c, TESTS / 'geni_i2c_host.c', PACKAGE / 'GeniI2c.c')
        test('frames', *c, TESTS / 'liuqin_keyboard_frame_host.c')
        test('touch-reload', *c, TESTS / 'touch_reload_host.c')
        test('pen', 'clang++', '-std=c++17', *flags, '-DXNU_TARGET_OS_OSX=1', '-Dweak_import=weak',
             '-I', TESTS / 'keyboard-hid', '-I', TESTS / 'pen-hid', TESTS / 'liuqin_pen_host.cpp')
        test('wn8030', *c, TESTS / 'wn8030_host.c', PACKAGE / 'Wn8030.c')
        test('on-screen-keyboard', 'clang++', '-std=c++17', *flags, PACKAGE.parent / 'userland/osk/tests/osk_policy.cpp')
        test('touch-keyboard-keys', 'clang++', '-std=c++17', *flags, PACKAGE.parent / 'userland/osk/tests/touch_keys.cpp')
        test('pen-pairing', *c, PACKAGE.parent / 'userland/pen/tests/pen_policy.c')
        codec = folder / 'Wn8030.o'
        subprocess.run([*c, '-c', str(PACKAGE / 'Wn8030.c'), '-o', str(codec)], check=True)
        for macos in (0, 1):
            test(f'cover-macos{macos}', 'clang++', '-std=c++17', *flags, f'-DXNU_TARGET_OS_OSX={macos}',
                 '-I', TESTS / 'keyboard-hid', TESTS / 'keyboard_cover_host.cpp', codec)


if __name__ == '__main__':
    main()
