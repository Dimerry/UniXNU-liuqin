"""Build unixnu-pen-pair (userland/pen): the login's job that asks whether to connect Xiaomi's pen when one is put on the tablet's side.

Its entitlements are those of lenzhang/UniXNU-xiaomipad8pro's piano-pen-pair: macOS's consent to use Bluetooth, which a program without an
application cannot be asked for, and the two of com.apple.bluetooth that the build of ShengPenDock had which paired a pen. They are private,
so the program runs only with its hash in the image's trust cache, as the on-screen keyboard's programs do."""
from pathlib import Path
import plistlib
import shutil
import subprocess

import liuqin_osk

SOURCE = Path(__file__).resolve().parents[1] / 'userland/pen'
LABEL = 'org.unixnu.pen-pair'
RIGHTS = {'com.apple.bluetooth.internal': True, 'com.apple.bluetooth.system': True,
          'com.apple.private.tcc.allow': ['kTCCServiceBluetoothAlways']}


def stage(work, binaries, library, page_size, target='arm64e-apple-macos27.0'):
    """Put the signed program into binaries and its job into library, which becomes /Library."""
    binary = Path(binaries) / 'unixnu-pen-pair'
    binary.parent.mkdir(parents=True, exist_ok=True)
    subprocess.run(['xcrun', '--sdk', 'macosx', 'clang', '-target', target, '-Wall', '-Wextra', '-Werror', '-O2', '-fobjc-arc', '-fblocks',
                    '-Wl,-fatal_warnings', SOURCE / 'unixnu-pen-pair.m', '-framework', 'CoreBluetooth', '-framework', 'CoreFoundation',
                    '-framework', 'Foundation', '-o', binary], check=True)
    binary.chmod(0o755)
    liuqin_osk.sign(binary, page_size, liuqin_osk.rights(work, 'pen-pair', RIGHTS), '--identifier', LABEL)
    plist = SOURCE / f'{LABEL}.plist'
    job = plistlib.loads(plist.read_bytes())
    if job['Label'] != LABEL or job['ProgramArguments'] != [f'/private/var/ngpu/bin/{binary.name}']:
        raise SystemExit(f'{plist}: unexpected label or program')
    agents = Path(library) / 'LaunchAgents'
    agents.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(plist, agents / plist.name)
    (agents / plist.name).chmod(0o644)
