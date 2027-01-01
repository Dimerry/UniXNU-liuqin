#!/usr/bin/env python3
"""Select and materialise the optional liuqin hardware variant at build time.

The repository's default build is the 8 GB + 128 GB Tianma tablet. The
tracked board.toml is the 12 GB + 256 GB CSOT reference; the default merges
variants/8gb.toml (memory map, userdata geometry, touch-fw=1 and payload ADT
window). `LIUQIN_RAM_GB=12` selects the CSOT reference and `LIUQIN_RAM_GB=16`
selects a 16 GB tablet (memory map only).
`--prepare DIR` writes a device-tree overlay (symlinks plus the variant board
and MemoryMapLib.c) that can be passed to `unixnu -D` without changing the
tracked default configuration. In an installer.img only the memory comes from
here: the installer finds the panel and the storage on the tablet itself.
"""
import argparse
import json
import os
import re
import shutil
import sys
import tomllib
from pathlib import Path

REPO = Path(__file__).resolve().parents[1]
VARIANTS = {'8': 'variants/8gb.toml', '16': 'variants/16gb.toml'}
MEMORY_MAP = 'firmware/Platforms/Xiaomi/liuqinPkg/Library/MemoryMapLib/MemoryMapLib.c'


def ram(ram=None):
    value = str(ram if ram is not None else os.environ.get('LIUQIN_RAM_GB', '8')).strip().lower()
    if value.endswith('gb'):
        value = value[:-2]
    if value != '12' and value not in VARIANTS:
        raise SystemExit(f"liuqin variant: LIUQIN_RAM_GB must be 12, 8 or 16, got {value!r}")
    return value


def _merge(destination, source):
    for key, value in source.items():
        if isinstance(value, dict) and isinstance(destination.get(key), dict):
            _merge(destination[key], value)
        else:
            destination[key] = value


def board_for(repo=REPO, ram_gb=None):
    """Return board.toml with the selected variant's values merged in."""
    ram_gb = ram(ram_gb)
    board = tomllib.loads((Path(repo) / 'board.toml').read_text())
    if ram_gb == '12':
        return board
    override = tomllib.loads((Path(repo) / VARIANTS[ram_gb]).read_text())
    variant = override.pop('variant', {})
    _merge(board, override)
    if 'touch_fw' in variant:
        wanted = f"touch-fw={int(variant['touch_fw'])}"
        arguments = board.get('payload', {}).get('kernel_args', [])
        replaced = [wanted if item.startswith('touch-fw=') else item for item in arguments]
        if replaced == arguments and wanted not in arguments:
            raise SystemExit('liuqin variant: board.toml has no touch-fw= argument to replace')
        board['payload']['kernel_args'] = replaced
    return board


def memory_map_path(repo=REPO, ram_gb=None):
    repo = Path(repo)
    ram_gb = ram(ram_gb)
    if ram_gb in VARIANTS:
        return repo / f'variants/{ram_gb}gb/MemoryMapLib.c'
    return repo / MEMORY_MAP


def memory_map_rows(path):
    """Read active MemoryMapLib initializers as (name, base, size, attributes)."""
    source = re.sub(r'//[^\n]*|/\*.*?\*/', ' ', path.read_text(), flags=re.S)
    row = r'\{\s*"([^"]+)"\s*,\s*(0x[0-9a-fA-F]+)\s*,\s*(0x[0-9a-fA-F]+)\s*,([^}]+)\}'
    return [(m[1], int(m[2], 16), int(m[3], 16), m[4]) for m in re.finditer(row, source)]


def touch_firmware_path(repo=REPO, ram_gb=None):
    repo = Path(repo)
    board = board_for(repo, ram_gb)
    fw = next((a.split('=', 1)[1] for a in board['payload']['kernel_args'] if a.startswith('touch-fw=')), '0')
    return repo / 'firmware/novatek' / ('novatek_nt36532_m81_fw_tm.bin' if fw == '1' else 'novatek_nt36532_m81_fw_csot.bin')


def _key(name):
    return json.dumps(name)


def _value(value):
    if isinstance(value, bool):
        return 'true' if value else 'false'
    if isinstance(value, int):
        return str(value)
    if isinstance(value, str):
        return json.dumps(value, ensure_ascii=False)
    if isinstance(value, list):
        return '[' + ', '.join(_value(item) for item in value) + ']'
    raise TypeError(f'unsupported TOML value: {value!r}')


def toml_text(board):
    """Serialise the board dictionary (tables, scalar arrays and arrays of tables)."""
    lines = []

    def table(path, data):
        scalars = [(k, v) for k, v in data.items() if not isinstance(v, (dict, list)) or
                   (isinstance(v, list) and not (v and all(isinstance(x, dict) for x in v)))]
        children = [(k, v) for k, v in data.items() if isinstance(v, dict)]
        arrays = [(k, v) for k, v in data.items() if isinstance(v, list) and v and all(isinstance(x, dict) for x in v)]
        if path:
            lines.append('[' + '.'.join(_key(part) for part in path) + ']')
        for k, v in scalars:
            lines.append(f'{_key(k)} = {_value(v)}')
        if path or scalars:
            lines.append('')
        for k, v in children:
            table(path + [k], v)
        for k, items in arrays:
            for item in items:
                array_table(path + [k], item)

    def array_table(path, data):
        lines.append('[[' + '.'.join(_key(part) for part in path) + ']]')
        for k, v in data.items():
            if not isinstance(v, (dict, list)) or (isinstance(v, list) and not (v and all(isinstance(x, dict) for x in v))):
                lines.append(f'{_key(k)} = {_value(v)}')
        children = [(k, v) for k, v in data.items() if isinstance(v, dict)]
        arrays = [(k, v) for k, v in data.items() if isinstance(v, list) and v and all(isinstance(x, dict) for x in v)]
        lines.append('')
        for k, v in children:
            table(path + [k], v)
        for k, items in arrays:
            for item in items:
                array_table(path + [k], item)

    table([], board)
    text = '\n'.join(lines).rstrip() + '\n'
    if tomllib.loads(text) != board:
        raise SystemExit('liuqin variant: generated board.toml does not round-trip')
    return text


def prepare(repo, ram_gb, destination):
    """Create a device overlay for the selected variant and return its path."""
    repo = Path(repo).resolve()
    ram_gb = ram(ram_gb)
    if ram_gb == '12':
        return repo
    destination = Path(destination).resolve()
    if destination.exists():
        shutil.rmtree(destination)
    destination.mkdir(parents=True)
    skip = {'.git', '.cache', 'build', 'docs', 'reports', '.github'}
    for entry in sorted(repo.iterdir()):
        if entry.name in skip:
            continue
        target = destination / entry.name
        if entry.name == 'scripts':
            shutil.copytree(entry, target, ignore=shutil.ignore_patterns('__pycache__', '.DS_Store'))
        elif entry.name == 'firmware':
            shutil.copytree(entry, target, ignore=shutil.ignore_patterns('__pycache__', '.DS_Store'))
        elif entry.is_dir():
            target.symlink_to(entry.resolve())
        elif entry.is_file():
            target.symlink_to(entry.resolve())
    (destination / 'board.toml').unlink(missing_ok=True)
    (destination / 'board.toml').write_text(toml_text(board_for(repo, ram_gb)))
    (destination / 'unixnu.lock').unlink(missing_ok=True)
    shutil.copy2(repo / 'unixnu.lock', destination / 'unixnu.lock')
    map_target = destination / MEMORY_MAP
    map_target.write_text(memory_map_path(repo, ram_gb).read_text())
    # Share downloaded firmware and the Wi-Fi and video sources with the main checkout.
    cache = destination / '.cache'
    cache.mkdir()
    for name in ('firmware', 'liuqin-wifi', 'liuqin-video'):
        source = repo / '.cache' / name
        source.mkdir(parents=True, exist_ok=True)
        (cache / name).symlink_to(source)
    return destination

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--ram', help='RAM variant: 8 (default), 12 or 16; defaults to LIUQIN_RAM_GB or 8')
    parser.add_argument('--prepare', type=Path, metavar='DIR', help='write the variant device overlay and print its path')
    parser.add_argument('--data-gib', action='store_true', help="print the variant's payload data size")
    args = parser.parse_args()
    ram_gb = ram(args.ram)
    if args.prepare:
        print(prepare(REPO, ram_gb, args.prepare))
    elif args.data_gib:
        print(board_for(REPO, ram_gb)['payload']['runtime']['data_gib'])
    else:
        parser.error('choose --prepare DIR or --data-gib')


if __name__ == '__main__':
    main()
