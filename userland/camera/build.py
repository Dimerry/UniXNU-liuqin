#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Build and ad-hoc sign the Liuqin camera app and CLI into OUTPUT/Applications and OUTPUT/bin.

The project image stages both: OUTPUT/Applications/LiuqinCamera.app is written to /Applications and
OUTPUT/bin/liuqin-camera to /private/var/ngpu/bin. Both carry the org.unixnu.camera.client entitlement.
"""
import os
from pathlib import Path
import plistlib
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[2]
SOURCE = Path(__file__).resolve().parent
DRIVER = ROOT / 'drivers/QcomCamera'
APP_ID = 'org.unixnu.LiuqinCamera'
CLI_ID = 'org.unixnu.liuqin-camera'


def build(output):
    output = Path(output).resolve()
    output.mkdir(parents=True, exist_ok=True)
    target = os.environ.get('LIUQIN_CAMERA_TARGET', 'arm64e-apple-macos27.0')
    pagesize = os.environ.get('UNIXNU_PAGE_SIZE', '16384')
    if pagesize not in ('4096', '16384'):
        raise SystemExit(f'UNIXNU_PAGE_SIZE must be 4096 or 16384, got {pagesize!r}')
    sdk = subprocess.check_output(['xcrun', '--sdk', 'macosx', '--show-sdk-path'], text=True).strip()
    version = os.environ.get('LIUQIN_VERSION') or '1.1'
    flags = ['xcrun', '--sdk', 'macosx', 'clang', '-target', target, '-isysroot', sdk, '-O3',
             '-Wall', '-Wextra', '-Werror', '-fobjc-arc', '-fblocks', '-I', str(DRIVER)]
    frameworks = ['-framework', 'AppKit', '-framework', 'Foundation', '-framework', 'CoreFoundation',
                  '-framework', 'CoreGraphics', '-framework', 'IOKit', '-framework', 'AVFoundation',
                  '-framework', 'Accelerate', '-framework', 'CoreMedia', '-framework', 'CoreVideo']

    app = output / 'Applications/LiuqinCamera.app'
    app_contents = app / 'Contents'
    app_bin = app_contents / 'MacOS/LiuqinCamera'
    app_resources = app_contents / 'Resources'
    cli = output / 'bin/liuqin-camera'
    app_bin.parent.mkdir(parents=True, exist_ok=True)
    cli.parent.mkdir(parents=True, exist_ok=True)

    with tempfile.TemporaryDirectory(prefix='liuqin-camera-') as tmp:
        work = Path(tmp)
        client = work / 'LiuqinCameraClient.o'
        main = work / 'main.o'
        appc = work / 'App.o'
        for name, obj in (('LiuqinCameraClient.m', client), ('main.m', main), ('App.m', appc)):
            subprocess.run([*flags, '-c', str(SOURCE / name), '-o', str(obj)], check=True)
        subprocess.run([*flags, '-o', str(cli), str(client), str(main), *frameworks], check=True)
        subprocess.run([*flags, '-o', str(app_bin), str(client), str(appc), *frameworks], check=True)
        app_bin.chmod(0o755)
        cli.chmod(0o755)

        app_resources.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(SOURCE / 'Resources' / 'AppIcon.icns', app_resources / 'AppIcon.icns')
        shutil.copyfile(SOURCE / 'Resources' / 'Assets.car', app_resources / 'Assets.car')
        for lproj in ('en.lproj', 'zh-Hans.lproj'):
            dst = app_resources / lproj
            dst.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(SOURCE / 'Resources' / lproj / 'InfoPlist.strings', dst / 'InfoPlist.strings')
        info = dict(CFBundleDevelopmentRegion='en', CFBundleDisplayName='Liuqin Camera',
                    CFBundleExecutable='LiuqinCamera', CFBundleIdentifier=APP_ID,
                    CFBundleIconFile='AppIcon', CFBundleIconName='AppIcon',
                    CFBundleInfoDictionaryVersion='6.0', CFBundleName='Liuqin Camera',
                    CFBundlePackageType='APPL', CFBundleShortVersionString=version,
                    CFBundleVersion=version, LSMinimumSystemVersion='27.0', NSHighResolutionCapable=True,
                    LSHasLocalizedDisplayName=True)
        (app_contents / 'Info.plist').write_bytes(plistlib.dumps(info))
        entitlements = work / 'camera-entitlements.plist'
        entitlements.write_bytes(plistlib.dumps({'org.unixnu.camera.client': True}))

        for target_path, identifier in ((app, APP_ID), (cli, CLI_ID)):
            subprocess.run(['codesign', '--force', '--sign', '-', '--pagesize', pagesize,
                            '--identifier', identifier, '--entitlements', str(entitlements), str(target_path)],
                           check=True)
            subprocess.run(['codesign', '--verify', '--strict', str(target_path)], check=True)
            detail = subprocess.run(['codesign', '--display', '--verbose=4', str(target_path)],
                                    check=True, capture_output=True, text=True).stderr
            if not re.search(r'^CDHash=([0-9a-f]{40})$', detail, re.M):
                raise SystemExit(f'{target_path}: signed binary has no CDHash')
    print(f'built {cli} and {app}')


if __name__ == '__main__':
    if len(sys.argv) != 2:
        raise SystemExit(f'usage: {sys.argv[0]} OUTPUT')
    build(sys.argv[1])
