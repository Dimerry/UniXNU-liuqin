#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Build, bundle-sign and stage the Liuqin CoreMediaIO camera extension into OUTPUT.

Writes OUTPUT/bin/LiuqinCameraExtension.systemextension and the launchd job
OUTPUT/daemons/LaunchDaemons/org.unixnu.liuqin.camera.extension.plist. The addon staging maps
daemons/ to /Library and bin/ to /private/var/ngpu/bin.
"""
import os
from pathlib import Path
import plistlib
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[2]
SOURCE = Path(__file__).resolve().parent
DRIVER = ROOT / 'drivers/QcomCamera'
BUNDLE_ID = 'org.unixnu.liuqin.camera.extension'
BUNDLE_NAME = 'LiuqinCameraExtension.systemextension'
EXEC_NAME = 'LiuqinCameraExtension'


def build(output):
    output = Path(output).resolve()
    output.mkdir(parents=True, exist_ok=True)
    target = os.environ.get('LIUQIN_CAMERA_TARGET', 'arm64e-apple-macos27.0')
    pagesize = os.environ.get('UNIXNU_PAGE_SIZE', '16384')
    if pagesize not in ('4096', '16384'):
        raise SystemExit(f'UNIXNU_PAGE_SIZE must be 4096 or 16384, got {pagesize!r}')
    sdk = subprocess.check_output(['xcrun', '--sdk', 'macosx', '--show-sdk-path'], text=True).strip()
    version = os.environ.get('LIUQIN_VERSION') or '1.0'

    ext_bundle = output / 'bin' / BUNDLE_NAME
    if ext_bundle.exists():
        shutil.rmtree(ext_bundle)
    macos_dir = ext_bundle / 'Contents/MacOS'
    macos_dir.mkdir(parents=True, exist_ok=True)
    binary = macos_dir / EXEC_NAME

    flags = ['xcrun', '--sdk', 'macosx', 'clang', '-target', target, '-isysroot', sdk, '-O3',
             '-Wall', '-Wextra', '-Werror', '-fobjc-arc', '-fblocks',
             '-I', str(SOURCE), '-I', str(DRIVER)]
    subprocess.run([*flags, str(SOURCE / 'LiuqinCameraExtension.m'), '-o', str(binary),
                    '-framework', 'CoreMediaIO', '-framework', 'CoreMedia',
                    '-framework', 'CoreVideo', '-framework', 'Foundation',
                    '-framework', 'CoreFoundation', '-framework', 'IOKit'], check=True)
    binary.chmod(0o755)

    info = {
        'CFBundleDevelopmentRegion': 'en',
        'CFBundleDisplayName': 'Liuqin Camera',
        'CFBundleExecutable': EXEC_NAME,
        'CFBundleIdentifier': BUNDLE_ID,
        'CFBundleInfoDictionaryVersion': '6.0',
        'CFBundleName': EXEC_NAME,
        'CFBundlePackageType': 'SYSX',
        'CFBundleShortVersionString': version,
        'CFBundleVersion': version,
        'CFBundleSupportedPlatforms': ['MacOSX'],
        'LSMinimumSystemVersion': '27.0',
        'NSSystemExtensionUsageDescription': 'Provides the built-in rear camera on Xiaomi Pad 6 Pro.',
        'CMIOExtension': {
            'CMIOExtensionMachServiceName': BUNDLE_ID,
        },
    }
    (ext_bundle / 'Contents/Info.plist').write_bytes(plistlib.dumps(info))

    with tempfile.TemporaryDirectory(prefix='liuqin-camera-ext-') as tmp:
        entitlements = Path(tmp) / 'camera-extension-entitlements.plist'
        entitlements.write_bytes(plistlib.dumps({
            'org.unixnu.camera.client': True,
            'com.apple.private.cmio.extension.configuration': True,
            'com.apple.private.tcc.manager.check-by-audit-token': ['kTCCServiceCamera'],
            'com.apple.systemstatus.publisher.domains': ['media'],
        }))
        subprocess.run(['codesign', '--force', '--sign', '-', '--pagesize', pagesize,
                        '--entitlements', str(entitlements), str(ext_bundle)], check=True)
        subprocess.run(['codesign', '--verify', '--strict', str(ext_bundle)], check=True)
    binary.chmod(0o755)

    launch = output / 'daemons/LaunchDaemons/org.unixnu.liuqin.camera.extension.plist'
    launch.parent.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(SOURCE / launch.name, launch)
    launch.chmod(0o644)
    print(f'built {ext_bundle} and {launch}')


if __name__ == '__main__':
    if len(sys.argv) != 2:
        raise SystemExit(f'usage: {sys.argv[0]} OUTPUT')
    build(sys.argv[1])
