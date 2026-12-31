#!/usr/bin/env python3
"""No driver may use a fixed address of memory that the kernel hands out.

macOS gets what the UEFI memory map calls free below 4 GiB, less board.toml's owned_memory_outside_reserved. A driver that writes to a
fixed place in there writes into somebody's page. This finds every page-aligned address of that memory in the drivers' sources; one that
is not a buffer is listed below with what it is.
"""
from pathlib import Path
import re
import sys

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'scripts'))
import liuqin_variant  # noqa: E402
RAM = liuqin_variant.ram()
MAP = liuqin_variant.memory_map_path(ROOT, RAM)
SOURCES = ('package', 'drivers', 'hal')
# End-exclusive ranges observed on one 8 GB + 128 GB CSOT tablet.
RAW_LOW_8GB = [
    (0x8bc00000, 0x9ee00000),
    (0xbb000000, 0xc0000000),
    (0xc0000000, 0xe0000000),
    (0xe5700000, 0xe8800000),
    (0xf1400000, 0xf8000000),
]
# 0.4.10 keeps 64 MiB at 0xF4000000 for the external display's two buffers.
LOW_8GB = [
    (0x8bc00000, 0x9ee00000),
    (0xbb000000, 0xc0000000),
    (0xc0000000, 0xe0000000),
    (0xe5700000, 0xe8800000),
    (0xf1400000, 0xf4000000),
]
NOT_BUFFERS = {
    ('drivers/ShengUfs/NativeUfs.cpp', 0x9c900000): 'a translation that is only checked, and only with wifi=2',
    ('drivers/ShengUfs/NativeUfs.cpp', 0xc0000000): 'the block of an identity map',
    ('drivers/ShengUfs/NativeUfs.cpp', 0xd0000000): 'a translation that is only checked',
    ('drivers/ShengUfs/NativeUfs.cpp', 0xdead0000): 'the mark of a check that took too long',
    ('hal/ShengAudioPlugIn.c', 0x90000000): 'the opcode of adrp',
    ('drivers/QcomDwc3/QcomUcsi.h', 0xdbe70000): "a mask of the USB-C controller's notifications",
    ('drivers/QcomCamera/src/QcomCamSensor.c', 0xdead1000): 'the error code of a camera sensor probe mismatch',
}


def handed_out():
    """Ranges below 4 GiB that the kernel takes, and the reserved ones."""
    free = [(base, size) for _, base, size, attrs in liuqin_variant.memory_map_rows(MAP)
            if re.match(r'\s*AddMem\s*,', attrs) and re.search(r'\b(?:Conv|BsData)\b', attrs)]
    if RAM == '8':
        # Validate the original UEFI bounds as well. The board exclusions can hide an overrun.
        # Leave out the UEFI boot-services window between PIL and the former OEM VM.
        raw_low_ranges = [(base, base + size) for base, size in free
                          if (base < 0xa1400000 and base + size > 0x85200000) or
                             (base < 0xf8000000 and base + size > 0xbb000000)]
        if raw_low_ranges != RAW_LOW_8GB:
            sys.exit('unexpected 8 GB low memory descriptors: ' + repr(raw_low_ranges))
    board = liuqin_variant.board_for(ROOT, RAM)

    def find(node):
        if isinstance(node, dict):
            for key, value in node.items():
                if key == 'owned_memory_outside_reserved':
                    yield from value
                else:
                    yield from find(value)
    kept = [tuple(int(part, 16) for part in item.split(':')) for item in find(board)]
    points = sorted({edge for base, size in free + kept for edge in (base, base + size) if edge <= 1 << 32})
    result = []
    for low, high in zip(points, points[1:]):
        inside = lambda ranges: any(base <= low and high <= base + size for base, size in ranges)
        if inside(free) and not inside(kept):
            result.append((low, high))
    return result


def main():
    ranges, errors, used = handed_out(), [], set()
    if RAM == '8' and ranges != LOW_8GB:
        sys.exit('unexpected 8 GB low memory ranges: ' + repr(ranges))
    if not ranges:
        sys.exit('no memory below 4 GiB is handed out: the memory map or board.toml was not understood')
    for folder in SOURCES:
        for path in sorted((ROOT / folder).rglob('*')):
            name = path.relative_to(ROOT).as_posix()
            if path.suffix not in ('.c', '.cpp', '.h', '.hpp', '.inc') or '/tests/' in name or name.endswith(('Tests.c', 'Tests.cpp')):
                continue
            text = re.sub(r'//[^\n]*|/\*.*?\*/', lambda m: '\n' * m[0].count('\n'), path.read_text(errors='replace'), flags=re.S)
            for match in re.finditer(r'\b0x([0-9a-fA-F]{8})(?:u|U)?(?:l|L){0,2}\b', text):
                value = int(match[1], 16)
                if value & 0xfff or not any(low <= value < high for low, high in ranges):
                    continue
                if (name, value) in NOT_BUFFERS:
                    used.add((name, value))
                    continue
                line = text.count('\n', 0, match.start()) + 1
                errors.append(f'{name}:{line}: {value:#x} is memory the kernel hands out')
    errors += [f'{name}: {value:#x} is no longer there; take it off the list' for name, value in sorted(set(NOT_BUFFERS) - used)]
    print('handed out below 4 GiB: ' + ', '.join(f'{low:#x}-{high:#x}' for low, high in ranges) +
          f' ({sum(high - low for low, high in ranges) >> 20} MiB)')
    if errors:
        sys.exit('\n'.join(errors))
    print('no driver uses a fixed address in it')


main()
