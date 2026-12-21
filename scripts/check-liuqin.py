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
    else:
        errors.append(f'missing DTB: {DTB}')
    memory_source = (PLATFORM / 'Library/MemoryMapLib/MemoryMapLib.c').read_text()
    rows = [(m.group(1), int(m.group(2), 16), int(m.group(3), 16), m.group(4))
            for m in re.finditer(r'\{"([^"]+)"\s*,\s*(0x[0-9a-fA-F]+),\s*(0x[0-9a-fA-F]+),([^}]+)\}', memory_source)]
    if not rows or len(rows) > 128:
        errors.append('empty memory map or descriptor capacity exceeded')
    for name, base, size in reservations:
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
    if not any(n == 'DRAM High Main' and a == 0x840000000 for n, a, s, _ in rows):
        errors.append('8 GB high DRAM map descriptor missing')
    if any(a >= 0x980000000 for _, a, s, _ in rows):
        errors.append('memory descriptor exceeds the 8 GB high DRAM end 0x980000000')

    userdata = BOARD['userdata']
    capacity = (userdata['last_lba'] - userdata['first_lba'] + 1) * userdata.get('lba_bytes', 4096)
    if capacity != 113596411904:
        errors.append(f'8 GB + 128 GB userdata capacity changed: {capacity}')
    payload = BOARD['payload']
    if 'touch-fw=1' not in payload.get('kernel_args', []):
        errors.append('Tianma touch-fw=1 kernel argument missing')
    for name, digest in (
        ('novatek_nt36532_m81_fw_tm.bin', '3d9737da5e0fc3ea64e340c495067d4d6dcbd5ca2a2351fe955ec88fab35da1e'),
        ('novatek_nt36532_m81_fw_csot.bin', '2582cf81d6eeb69b57cb8b18b2afe683e9cd7e20ed0be390e14ed75302b0c584'),
    ):
        path = DEVICE / 'firmware/novatek' / name
        if not path.is_file() or hashlib.sha256(path.read_bytes()).hexdigest() != digest:
            errors.append(f'touch firmware identity mismatch: {name}')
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