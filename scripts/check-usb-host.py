#!/usr/bin/env python3
"""The host role of the USB-C port on this computer: which role a cable gets, the port manager's side of it, USB 3 and the display on one PHY, the power parents of what is
plugged in (UniXNU/ArmDTPlatform's own test, from the patch), and the text of the keyboard and mouse fallbacks."""
import plistlib
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

DEVICE = Path(__file__).resolve().parents[1]
DRIVER = DEVICE / 'drivers/QcomDwc3'


def main():
    compiler = shutil.which('clang++') or shutil.which('g++')
    if not compiler:
        sys.exit('no C++ compiler')
    flags = [compiler, '-std=c++17', '-Wall', '-Wextra', '-Werror']
    sanitize = ['-fsanitize=address,undefined']
    with tempfile.TemporaryDirectory() as folder:
        folder = Path(folder)
        probe = folder / 'probe.cpp'
        probe.write_text('int main() {}\n')
        if subprocess.run([*flags, *sanitize, str(probe), '-o', str(folder / 'probe')], capture_output=True).returncode == 0:
            flags += sanitize
        patch, = (DEVICE / 'patches/armdtplatform').glob('*.patch')
        subprocess.run(['git', 'apply', '--include=ArmDTPowerTree.h', '--include=Test/*', str(patch)], cwd=folder, check=True)
        driver = (DRIVER / 'QcomDwc3.cpp').read_text()
        (folder / 'combo-phy.inc').write_text(driver[driver.index('static struct {Region phy;'):driver.index("// A removed PCI controller's path:")])
        for test in (DRIVER / 'tests/port_role.cpp', DRIVER / 'tests/combo_phy.cpp', DRIVER / 'tests/ucsi_host.cpp', folder / 'Test/power-tree-host.cpp'):
            program = folder / test.stem
            subprocess.run([*flags, '-I', str(DRIVER), '-I', str(folder), str(test), '-o', str(program)], check=True)
            subprocess.run([str(program)], check=True)
    source = (DRIVER / 'QcomDwc3.cpp').read_text()
    body = source[source.index('void addInputFallbacks()'):]
    body = body[body.index('static const char text[] ='):body.index('OSString *error')]
    drivers = plistlib.loads(b'<?xml version="1.0"?><plist version="1.0">' + ''.join(re.findall(r'"((?:[^"\\]|\\.)*)"', body)).encode() + b'</plist>')
    for driver in drivers:
        # Below this driver's nub alone, and behind the system's own drivers.
        assert driver['IOParentMatch'] == {'IOProviderClass': 'QcomDwc3Nub'} and driver['IOProbeScore'] == 0, driver
    assert [d['IOClass'] for d in drivers] == ['IOUSBHostHIDDevice', 'IOUSBHostHIDDevice', 'IOHIDEventDriver']
    print(f'PASS fallback drivers: {len(drivers)}')


if __name__ == '__main__':
    main()
