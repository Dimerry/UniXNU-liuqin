#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""The Data seed of the installer: a small container with the account admin (password admin), and what changes in it for every size.

  make-installer-seed.py CORE OS.dmg BASE.dbr OUTPUT_FOLDER [--from 24 --to 960 --step 4]

BASE is a seed without an account, as make-macos-data-seed.py makes it with administrator rights. This needs none: the volume is mounted
with its owners ignored, the account's files are written, and the owners those files need are then set in the volume's own inode
records. OUTPUT_FOLDER gets seed.dbr (the smallest container) and sizes.json/sizes.bin: for each size in GiB the 4096-byte pages that
differ from seed.dbr. The installer on the tablet puts the seed for its partition together from them (installer/tablet/seed.py)."""
import argparse
import hashlib
import importlib.util
import json
import os
import plistlib
import struct
import subprocess
import sys
import tempfile
import time
from pathlib import Path

PAGE = 4096
GIB = 1 << 30
SMALL = 2   # GiB of the container the account is written in


def load(path, name):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def run(*command, **options):
    result = subprocess.run([str(part) for part in command], capture_output=True, text=True, **options)
    if result.returncode:
        raise SystemExit(f'{command[0]} failed: {result.stderr or result.stdout}')
    return result.stdout


def set_owners(raw, owners, fletcher64):
    """Give inodes {number: (uid, gid)} their owners in every checksummed copy of their record."""
    data = bytearray(raw.read_bytes())
    found = set()
    for block in range(0, len(data), PAGE):
        kind, subtype = struct.unpack_from('<II', data, block + 24)
        if kind & 0xffff not in (2, 3) or subtype & 0xffff != 14 or fletcher64(data[block + 8:block + PAGE]) != data[block:block + 8]:
            continue   # not a node of the file system's tree
        flags, level, keys = struct.unpack_from('<HHI', data, block + 32)
        table, table_bytes = struct.unpack_from('<HH', data, block + 40)
        if level:
            continue
        toc, end = block + 56 + table, block + PAGE - (40 if flags & 1 else 0)
        keys_at, changed = toc + table_bytes, False
        for index in range(keys):
            key, _, value, size = struct.unpack_from('<4H', data, toc + 8 * index)
            ident = struct.unpack_from('<Q', data, keys_at + key)[0]
            number = ident & ((1 << 60) - 1)
            if ident >> 60 == 3 and number in owners and size >= 92:
                struct.pack_into('<II', data, end - value + 72, *owners[number])
                found.add(number)
                changed = True
        if changed:
            data[block:block + 8] = fletcher64(data[block + 8:block + PAGE])
    if found != set(owners):
        raise SystemExit(f'{len(set(owners) - found)} of {len(owners)} files were not found in the volume')
    raw.write_bytes(data)


def attach(raw, *options):
    return plistlib.loads(run('hdiutil', 'attach', '-imagekey', 'diskimage-class=CRawDiskImage', '-nobrowse', '-plist', *options, raw).encode())


def volume_of(attached):
    return next(e for e in attached['system-entities'] if e.get('mount-point'))['mount-point']


def detach(attached):
    run('hdiutil', 'detach', sorted((e['dev-entry'] for e in attached['system-entities']), key=len)[0], '-force')


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('core', type=Path)
    parser.add_argument('os', type=Path)
    parser.add_argument('base', type=Path)
    parser.add_argument('output', type=Path)
    parser.add_argument('--from', dest='first', type=int, default=24)
    parser.add_argument('--to', dest='last', type=int, default=960)
    parser.add_argument('--step', type=int, default=4)
    args = parser.parse_args()
    os.umask(0o022)
    sys.path[:0] = [str(args.core / 'scripts'), str(args.core / 'drivers/DarwinBoot/Test')]
    import packed_ramdisk
    maker = load(args.core / 'scripts/make-macos-data-seed.py', 'seedmaker')
    args.output.mkdir(parents=True, exist_ok=True)
    seed = args.output / 'seed.dbr'
    with tempfile.TemporaryDirectory(prefix='installer-seed-', dir=args.output) as scratch:
        scratch = Path(scratch)
        if not seed.exists():
            raw = scratch / 'seed.raw'
            logical, extents = packed_ramdisk.regions(args.base.read_bytes())
            with raw.open('wb') as out:
                out.truncate(logical)
                for offset, data in extents:
                    out.seek(offset)
                    out.write(data)
            if logical > SMALL * GIB:
                attached = attach(raw, '-nomount')
                try:
                    store = min((e['dev-entry'] for e in attached['system-entities']), key=len)
                    run('diskutil', 'apfs', 'resizeContainer', store, f'{SMALL * GIB}b')
                finally:
                    detach(attached)
                with raw.open('r+b') as out:
                    header = out.read(PAGE)
                    out.truncate(int.from_bytes(header[40:48], 'little') * PAGE)
            write_account(maker, args.os, raw, scratch)
            packed_ramdisk.pack(raw, seed)
        small, _ = pages_of(packed_ramdisk, seed)
        sizes, blob = {}, bytearray()
        known = {}
        for gib in range(args.first, args.last + 1, args.step):
            grown = scratch / 'grown.dbr'
            for attempt in range(5):
                grown.unlink(missing_ok=True)
                try:
                    subprocess.run([sys.executable, args.core / 'scripts/seed-data-grow.py', '--gib', str(gib), seed, grown], check=True, stdout=subprocess.DEVNULL)
                    break
                except subprocess.CalledProcessError:
                    if attempt == 4:
                        raise
                    print(f'{gib} GiB: retrying after transient error ({attempt + 1}/5)...', flush=True)
                    time.sleep(2)
            pages, logical = pages_of(packed_ramdisk, grown)
            changed = []
            for index, page in sorted(pages.items()):
                if small.get(index) != page:
                    if page not in known:
                        known[page] = len(blob) // PAGE
                        blob += page
                    changed.append([index, known[page]])
            sizes[gib] = dict(bytes=logical, pages=changed, gone=sorted(set(small) - set(pages)),
                              identity=packed_ramdisk.logical_hash(*packed_ramdisk.regions(grown.read_bytes())))
            print(f'{gib} GiB: {len(changed)} pages differ', flush=True)
    (args.output / 'sizes.bin').write_bytes(blob)
    (args.output / 'sizes.json').write_text(json.dumps(dict(seed=hashlib.sha256(seed.read_bytes()).hexdigest(), sizes=sizes), separators=(',', ':')))
    print(f'{len(sizes)} sizes, {len(blob) // PAGE} pages')


def pages_of(packed_ramdisk, path):
    logical, extents = packed_ramdisk.regions(path.read_bytes())
    pages = {}
    for offset, data in extents:
        for at in range(0, len(data), PAGE):
            page = bytes(data[at:at + PAGE])
            if any(page):
                pages[(offset + at) // PAGE] = page
    return pages, logical


def write_account(maker, image, raw, scratch):
    """The account, and what tells macOS that it is set up, as make-macos-data-seed.py writes them."""
    system_point, point = scratch / 'os', scratch / 'data'
    system_point.mkdir()
    point.mkdir()
    system = attach(image, '-readonly', '-owners', 'off', '-mountpoint', system_point)
    try:
        attached = attach(raw, '-owners', 'off', '-mountpoint', point)
        try:
            closed = open_folders(point)
            before = {p: os.lstat(p).st_ino for p in walk(point)}
            maker.os.chown = lambda path, uid, gid: None   # set in the inode records below
            maker.write_root(point / 'private/var/db/.AppleSetupDone', b'', 0o644)
            maker.add_user(point / maker.DSLOCAL, 'admin', 'admin', real_name='Admin')
            maker.write_root(point / maker.SETUP_SKIP, plistlib.dumps({'SkipSetupItems': maker.SETUP_SKIP_ITEMS}, fmt=plistlib.FMT_XML), 0o644)
            real, maker.subprocess.run = maker.subprocess.run, lambda command, **options: \
                None if command[0] == 'chown' else real(command, **options)
            maker.add_home(system_point / maker.TEMPLATE, point, 'admin')
            maker.subprocess.run = real
            maker.add_auto_login(point, 'admin', 'admin')
            # OnePlus-style defaults for a preconfigured account: Chinese language/region/time zone.
            languages, locale = ['zh-Hans-CN', 'en-CN'], 'zh_CN'
            for relative in ('Library/Preferences/.GlobalPreferences.plist',
                             'Users/admin/Library/Preferences/.GlobalPreferences.plist'):
                path = point / relative
                values = plistlib.loads(path.read_bytes()) if path.is_file() else {}
                values.update(AppleLanguages=languages, AppleLocale=locale)
                maker.write_root(path, plistlib.dumps(values, fmt=plistlib.FMT_BINARY), 0o644)
            localtime = point / 'private/etc/localtime'
            if localtime.is_symlink() or localtime.exists():
                localtime.unlink()
            localtime.parent.mkdir(parents=True, exist_ok=True)
            os.symlink('/var/db/timezone/zoneinfo/Asia/Shanghai', localtime)
            maker.remove_volume_logs(point)
            owners = {}
            for path in walk(point):
                number = os.lstat(path).st_ino
                if before.get(path) != number:
                    owners[number] = (501, 20) if path.is_relative_to(point / 'Users/admin') else (0, 0)
            for path, mode in reversed(closed):
                path.chmod(mode)
        finally:
            detach(attached)
    finally:
        detach(system)
    set_owners(raw, owners, maker.fletcher64)
    print(f'{len(owners)} files written for the account')


def open_folders(top):
    """Folders root enters without a permission bit (0600): let their owner in, and remember how they were."""
    closed, waiting = [], [top]
    while waiting:
        for entry in list(os.scandir(waiting.pop())):
            if entry.is_dir(follow_symlinks=False):
                path, mode = Path(entry.path), entry.stat(follow_symlinks=False).st_mode & 0o7777
                if mode & 0o700 != 0o700:
                    closed.append((path, mode))
                    path.chmod(mode | 0o700)
                waiting.append(path)
    return closed


def walk(top):
    for current, folders, files in os.walk(top):
        for name in folders + files:
            if name != '.fseventsd' and '.fseventsd' not in current:
                yield Path(current) / name


if __name__ == '__main__':
    main()
