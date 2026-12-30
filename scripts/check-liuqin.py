#!/usr/bin/env python3
"""Static preflight checks for the liuqin UEFI overlay, DTB, memory map and source inputs."""
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
import tomllib

UEFI = Path(os.environ.get('UNIXNU_UEFI') or 'uefi-sheng')
DEVICE = Path(os.environ.get('UNIXNU_DEVICE') or '.')
PLATFORM = UEFI / 'Platforms/Xiaomi/liuqinPkg'
DTB = Path('build/liuqin/liuqin.dtb')
BOARD = tomllib.loads((DEVICE / 'board.toml').read_text())
# What this tablet (SM8475) needs where the official drivers hold the values of the Pad 6S Pro (SM8550). Updating a driver directory to its
# official version brings those back, and it still builds: (file, must be there, must not be there).
CHIP_VALUES = (
    ('drivers/ShengUfs/NativeUfs.cpp', ('"qcom,sm8475-ufshc"', 'kUfsStream = 0xe0;'), ('qcom,sm8550-ufshc', 'smmuBypassStream (0x60')),
    ('drivers/ShengUfs/GccUfs.h', ('GCC_UFS_PHY_GDSCR             0x87004',), ('0x77004', '0x9e000')),
    ('drivers/QcomDwc3/QcomDwc3.cpp', ('kCmdDb = 0x80860000', 'kSid = 0x0;', '{"ldob5", 880}'), ('{"ldob5", 3104}', '0xa80000', '0x1fd5000')),
    ('drivers/QcomDwc3/QcomEusb2Phy.h', ('FSEL 19.2 MHz',), ('38.4 MHz',)),
    ('drivers/ShengHidInput/NativeHidInput.cpp', ('(xs[i],18000)', '(ys[i],28800)'), ('30480', '20320')),
    ('drivers/QcomCamera/QcomCamera.cpp',
     ('kCamCc = 0x0ade0000', 'kCci0 = 0x0ac15000', 'kGdscTitanTop = 0x131dc', 'kCcGdscClk = 0x1320c',
      'kCcMclk2Rcg = 0x15038', 'kPinAvdd = 52', 'kPinMclk = 102', 'kPinReset = 126',
      'kCsiphy3 = 0x0acea000', 'kCsid0 = 0x0acb7000', 'kVfe0 = 0x0ac62000'),
     ('0xac7b000', '0xac16000', '0x1134c', '0x14058', '0x26004')),
    ('drivers/QcomCamera/QcomCamera.h',
     ('kCameraSensorId = 0x38e1', 'kCameraWidth = 4080', 'kCameraHeight = 3060', 'kCameraStride = 5104'),
     ('0x3107', '0xc658', '0xd154', '0x563244')),
)
# Userland camera stack must stay on the SM8475 ABI and the rear S5KJN1, not the OnePlus Pad SM8750 names.
CAMERA_USERLAND = (
    ('userland/camera-extension/LiuqinCameraExtension.m',
     ('IOServiceMatching("Sm8475Camera")', 'kSm8475CameraRear', 'org.unixnu.liuqin.camera.extension'),
     ('Sm8750Camera', 'org.erhai', 'kSm8475CameraFront')),
    ('userland/camera/LiuqinCameraClient.m',
     ('IOServiceMatching("Sm8475Camera")', 'liuqinCameraRenderBgra'),
     ('Sm8750', 'org.erhai')),
    ('drivers/QcomCamera/LiuqinCameraIsp.h',
     ('LIUQIN_CCM_RR 256', 'sensor != kSm8475CameraRear', 'LIUQIN_ISP_DEFAULT_CCM'),
     ('kSm8475CameraFront', 'kErhaiShading', 'SmartSens')),
)


def cells(node, prop):
    result = subprocess.run(['fdtget', '-t', 'x', str(DTB), node, prop],
                            capture_output=True, text=True)
    if result.returncode:
        return []
    return [int(word, 16) for word in result.stdout.split()]


def main():
    errors = []
    reservations = []
    if DTB.is_file():
        nodes = subprocess.check_output(['fdtget', '-l', str(DTB), '/reserved-memory'], text=True).split()
        for node in nodes:
            values = cells('/reserved-memory/' + node, 'reg')
            for index in range(0, len(values), 4):
                base = (values[index] << 32) | values[index + 1]
                size = (values[index + 2] << 32) | values[index + 3]
                reservations.append((node, base, size))
        # The ADT generator writes `phandle`, but XNU finds interrupt parents by `AAPL,phandle`: an exported node with
        # `interrupts` aborts in IODTGetICellCounts() before any driver starts.
        for parent in ('/', '/soc'):
            for node in subprocess.check_output(['fdtget', '-l', str(DTB), parent], text=True).split():
                path = f'{parent.rstrip("/")}/{node}'
                status = subprocess.run(['fdtget', '-d', 'okay', str(DTB), path, 'status'], capture_output=True, text=True).stdout.strip()
                if status == 'okay' and cells(path, 'unixnu,adt-name') and cells(path, 'interrupts'):
                    errors.append(f'exported node has an interrupts property: {path}')
    else:
        errors.append(f'missing DTB: {DTB}')
    memory_source = (PLATFORM / 'Library/MemoryMapLib/MemoryMapLib.c').read_text()
    rows = [(m.group(1), int(m.group(2), 16), int(m.group(3), 16), m.group(4))
            for m in re.finditer(r'\{"([^"]+)"\s*,\s*(0x[0-9a-fA-F]+),\s*(0x[0-9a-fA-F]+),([^}]+)\}', memory_source)]
    if not rows or len(rows) > 128:
        errors.append('empty memory map or descriptor capacity exceeded')
    ram_gb = str(BOARD.get('firmware', {}).get('defines', {}).get('LIUQIN_RAM_GB', '12'))
    required = reservations.copy()
    if ram_gb == '8':
        # DarwinFlush took a synchronous external abort here on an 8 GB + 128 GB CSOT tablet.
        required.append(('DarwinFlush fault page at 0x839700000', 0x839700000, 4096))
    for name, base, size in required:
        end = base + size
        overlapping = [(row_name, a, s, attrs) for row_name, a, s, attrs in rows
                       if max(base, a) < min(end, a + s)]
        # The reservation must be fully covered by the union of overlapping descriptors.
        covered = base
        for _, a, s, _ in sorted(overlapping, key=lambda row: row[1]):
            if a > covered:
                break
            covered = max(covered, a + s)
        if not overlapping or covered < end:
            errors.append(f'missing memory-map coverage for reservation: {name}')
            continue
        # Normal reservations must sit entirely in EfiReservedMemoryType descriptors.
        # ramoops spans the two BootServicesData descriptors of the UEFI FD window
        # (FD Reserved + UEFI FD); that overlap is intentional and checked separately.
        reserved = all(re.search(r'\bReserv\b', attrs) for _, _, _, attrs in overlapping)
        ramoops_fd = (name.startswith('ramoops') and
                      all(row_name in ('FD Reserved', 'UEFI FD') for row_name, _, _, _ in overlapping))
        if not (reserved or ramoops_fd):
            errors.append(f'reservation is mapped allocatable: {name}')
    for index, (name, base, size, _) in enumerate(rows):
        if base % 4096 or size % 4096 or not size:
            errors.append(f'invalid UEFI page alignment: {name}')
        for other, other_base, other_size, _ in rows[index + 1:]:
            if max(base, other_base) < min(base + size, other_base + other_size):
                errors.append(f'overlapping intervals: {name}, {other}')

    config = tomllib.loads((UEFI / 'Resources/Configs/liuqin.toml').read_text())
    fd = config['uefi_fd']
    if not any(n == 'UEFI FD' and a == fd['base'] and s == fd['size'] for n, a, s, _ in rows):
        errors.append('FD configuration does not match memory descriptor')
    dsc = (PLATFORM / 'liuqin.dsc').read_text()
    stack = re.search(r'PcdCPUCoresStackBase\|(0x[0-9a-fA-F]+)', dsc)
    if not stack or not any(n == 'UEFI Stack' and a == int(stack.group(1), 16) for n, a, _, _ in rows):
        errors.append('stack configuration does not match memory descriptor')
    layouts = {
        '12': dict(high_end=0xA80000000, high_main=0x8E8000000, userdata=241556238336,
                   touch_fw='touch-fw=0', panel='CSOT'),
        '8': dict(high_end=0x980000000, high_main=0x840000000, userdata=113596411904,
                  touch_fw='touch-fw=1', panel='Tianma'),
    }
    if ram_gb not in layouts:
        errors.append(f'unsupported LIUQIN_RAM_GB value: {ram_gb}')
        layout = layouts['12']
    else:
        layout = layouts[ram_gb]
    if not any(n == 'DRAM High Main' and a == layout['high_main'] for n, a, s, _ in rows):
        errors.append(f"{ram_gb} GB high DRAM map descriptor missing")
    if any(a + s > layout['high_end'] for _, a, s, _ in rows):
        errors.append(f"memory descriptor exceeds the {ram_gb} GB high DRAM end {layout['high_end']:#x}")

    userdata = BOARD['userdata']
    capacity = (userdata['last_lba'] - userdata['first_lba'] + 1) * userdata.get('lba_bytes', 4096)
    if capacity != layout['userdata']:
        errors.append(f"{ram_gb} GB userdata capacity changed: {capacity}")
    payload = BOARD['payload']
    if layout['touch_fw'] not in payload.get('kernel_args', []):
        errors.append(f"{layout['panel']} touch {layout['touch_fw']} kernel argument missing")
    for name, digest in (
        ('novatek_nt36532_m81_fw_tm.bin', '3d9737da5e0fc3ea64e340c495067d4d6dcbd5ca2a2351fe955ec88fab35da1e'),
        ('novatek_nt36532_m81_fw_csot.bin', '2582cf81d6eeb69b57cb8b18b2afe683e9cd7e20ed0be390e14ed75302b0c584'),
    ):
        path = DEVICE / 'firmware/novatek' / name
        if not path.is_file() or hashlib.sha256(path.read_bytes()).hexdigest() != digest:
            errors.append(f'touch firmware identity mismatch: {name}')
    for name, present, absent in CHIP_VALUES:
        text = (DEVICE / name).read_text()
        errors += [f'{name}: SM8475 value missing: {value}' for value in present if value not in text]
        errors += [f'{name}: SM8550 value present: {value}' for value in absent if value in text]
    for name, present, absent in CAMERA_USERLAND:
        text = (DEVICE / name).read_text()
        errors += [f'{name}: camera value missing: {value}' for value in present if value not in text]
        errors += [f'{name}: foreign camera value present: {value}' for value in absent if value in text]
    policies = DEVICE / 'scripts/policies/macos-27.3-26C5035r'
    for window in ('OS', 'SystemOS', 'App'):
        if not (policies / window / 'manifest.header.bin').is_file():
            errors.append(f'missing macOS root policy header: {window}')
        elif (policies / window / 'verification.json').is_file():
            record = json.loads((policies / window / 'verification.json').read_text())
            header = (policies / window / 'manifest.header.bin').read_bytes()
            if len(header) != 544 or header[56:88].hex() != record.get('image_sha256'):
                errors.append(f'root policy header and verification record disagree: {window}')
    if payload.get('text_fixups') and len(payload['text_fixups']) < 4:
        errors.append('macOS 27.3 signed-text fixup table is incomplete')
    if int(str(payload.get('size_mib', 0))) != 256:
        errors.append('macOS payload size must stay 256 MiB for the qualified runtime addon')
    boot_limit = BOARD.get('bootimg', {}).get('max_image_bytes')
    if boot_limit != 201326592:
        errors.append('bootimg.max_image_bytes must fit the 192 MiB boot_a partition')

    report = {
        'descriptors': len(rows),
        'source_reservations': len(reservations),
        'static_errors': errors,
        'runtime_ram_verified': False,
        'hardware_boot_demonstrated': False,
    }
    Path('build/liuqin').mkdir(parents=True, exist_ok=True)
    Path('build/liuqin/check.json').write_text(json.dumps(report, indent=2) + '\n')
    print(f'{len(reservations)} DTS reservations checked against {len(rows)} descriptors')
    print(f'{len(errors)} static errors; hardware unverified')
    for error in errors:
        print(error)
    raise SystemExit(bool(errors))


if __name__ == '__main__':
    main()