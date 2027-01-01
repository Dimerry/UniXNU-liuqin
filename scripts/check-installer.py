#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Checks the installer's own code (installer/tablet) on this computer, with a file as the tablet's storage and a small server as Apple's:

  check-installer.py [--seed FOLDER] [--core UNIXNU]

A network, a proxy and the newest release found; the tablets told apart, and a pack with builds for two of them; the partition table shared and given back; a system image downloaded, interrupted, continued and damaged; the data seed of every size; files
replaced in the payload. What the installer writes is then read by the kernel's own code (RootLayout.h, PersistOverlay.h).
Needs clang++, mtools, dosfstools, python3-cryptography and liblzfse1; --seed is the folder make-installer-seed.py wrote."""
import argparse
import gzip
import hashlib
import hmac
import http.server
import json
import os
import plistlib
import random
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time
import uuid
import zlib
from pathlib import Path

REPO = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(REPO / 'installer/tablet'), str(REPO / 'scripts')]
import apple  # noqa: E402
import bootimage  # noqa: E402
import disk   # noqa: E402
import model  # noqa: E402
import net  # noqa: E402
import payload  # noqa: E402
import seed   # noqa: E402
import seedcfg  # noqa: E402
import setup  # noqa: E402
import system  # noqa: E402

GIB, MIB, BLOCK = 1 << 30, 1 << 20, 4096
PANEL = 'msm_drm.dsi_display0=qcom,mdss_dsi_{}_dualdsi_dsc_lcd_video:'      # as the bootloader gives it
CSOT, TIANMA = 'm81_42_02_0b', 'm81_36_02_0a'


def expect(condition, message):
    if not condition:
        raise SystemExit('FAIL: ' + message)


def refused(action, message, kinds=(disk.Refused, apple.Invalid, OSError)):
    try:
        action()
    except kinds:
        return
    raise SystemExit('FAIL: ' + message)


def protective(sectors):
    """The first sector as every GPT has it; Linux looks for no partitions without it."""
    return bytes(446) + struct.pack('<B3sB3sII', 0, b'\0\2\0', 0xee, b'\xff\xff\xff', 1, min(sectors - 1, 0xffffffff)) + bytes(48) + b'\x55\xaa'


def factory(path, sectors=61731840, first=2758144):
    """A tablet's storage as it leaves the factory: the names in their order, sizes that add up, userdata to the end."""
    names, entries, at = [*disk.BEFORE, 'userdata'], bytearray(64 * 128), 6
    for index, name in enumerate(names):
        last = sectors - 6 if name == 'userdata' else (first - 1 if name == 'rescue' else at + 7)
        kind = uuid.UUID('1B81E7E6-F50D-419B-A739-2AEEF8DA3335') if name == 'userdata' else uuid.uuid4()
        disk.ENTRY.pack_into(entries, 128 * index, kind.bytes_le, uuid.uuid4().bytes_le, at, last, 1 << 60 if name == 'userdata' else 0, name.encode('utf-16-le'))
        at = last + 1
    guid = uuid.uuid4().bytes_le
    with open(path, 'wb') as out:
        out.truncate(sectors * BLOCK)
        out.write(protective(sectors))
        for lba, other, table in ((1, sectors - 1, 2), (sectors - 1, 1, sectors - 3)):
            header = bytearray(BLOCK)
            disk.HEADER.pack_into(header, 0, b'EFI PART', 0x10000, 92, 0, 0, lba, other, 6, sectors - 6, guid, table, 64, 128, zlib.crc32(entries))
            struct.pack_into('<I', header, 16, disk.header_crc(bytes(header), 92))
            out.seek(table * BLOCK)
            out.write(entries)
            out.seek(lba * BLOCK)
            out.write(header)


def partitions(folder):
    path = folder / 'disk.img'
    for sectors in (31000000, 61731840, 124000000):   # 128, 256 and 512 GB
        factory(path, sectors)
        storage = disk.Storage(path)
        before = storage.table.entries
        others = before[:34 * 128]
        for android in (16, 57, 80):
            storage.apply(storage.shared(android))
            expect(storage.tail == ['userdata', 'macos'] and storage.table.entries[:34 * 128] == others, 'a partition in front of userdata changed')
            expect(android * GIB <= storage.userdata.bytes <= android * GIB + 4 * MIB and storage.macos.first % 1024 == 0 and
                   storage.macos.first == storage.userdata.last + 1 and storage.macos.last == storage.table.last_usable, 'the shares are wrong')
        storage.apply(storage.whole())
        expect(storage.table.entries == before, 'the table is not the factory one after giving the space back')
        refused(lambda: storage.shared(8), 'too little for Android was accepted')
        refused(lambda: storage.shared(100000), 'more than the storage was accepted')
        storage.apply(storage.shared(0))
        expect(storage.tail == ['macos'] and storage.userdata is None and storage.macos.last == storage.table.last_usable and
               storage.macos.first % disk.ALIGN == 0 and storage.table.entries[:34 * 128] == others, 'the single-system layout is wrong')
        room, first = storage.room, storage.macos.first
        storage.apply(storage.shared(0))
        expect(storage.macos.first == first and storage.table.entries.count('macos'.encode('utf-16-le')) == 1, 'macOS moved when it was installed alone again')
        storage.apply(storage.shared(16))
        expect(storage.tail == ['userdata', 'macos'] and storage.userdata.data == disk.Partition(34, before[34 * 128:35 * 128]).data[:40] + storage.userdata.data[40:48]
               + before[34 * 128 + 48:35 * 128] and storage.room == room, "Android's partition did not come back beside macOS")
        storage.apply(storage.shared(0))
        storage.apply(storage.whole())
        expect(storage.table.entries == before, 'the table is not the factory one after macOS had everything')
    # A damaged or foreign table is refused and nothing is written.
    for name, change in (('entry', (2 * BLOCK + 5000, 1)), ('header', (BLOCK + 60, 1)), ('backup', ((sectors - 1) * BLOCK + 60, 1))):
        factory(path)
        with open(path, 'r+b') as image:
            at = change[0] if name != 'backup' else (61731840 - 1) * BLOCK + 60
            image.seek(at)
            old = image.read(1)[0]
            image.seek(at)
            image.write(bytes([old ^ 1]))
        refused(lambda: disk.Storage(path), f'a table with a damaged {name} was accepted')
    factory(path)
    table = disk.Table(path)
    entries = bytearray(table.entries)
    disk.ENTRY.pack_into(entries, 34 * 128, *disk.ENTRY.unpack_from(entries, 34 * 128)[:3], 20000000, 0, 'linux_root'.encode('utf-16-le'))
    table.write(bytes(entries))
    refused(lambda: disk.Storage(path), 'a tablet with Ubuntu was accepted')
    # The slot mark: only the named partition's bits change.
    factory(path)
    before = disk.Table(path).entries
    expect(disk.mark_successful(path, 'misc') and not disk.mark_successful(path, 'misc'), 'the slot mark')
    after = disk.Table(path).entries
    expect([i for i in range(len(before)) if before[i] != after[i]] == [10 * 128 + 54] and after[10 * 128 + 54] == 0x40, 'the slot mark changed something else')
    print('PASS: partitions shared and given back on 128, 256 and 512 GB; damaged and foreign tables refused')


def archive_of(plain, key, segment, per, kind=b'e'):
    """An Apple Encrypted Archive of PLAIN with a known key, written after the same description apple.py reads."""
    import ctypes
    lib = ctypes.CDLL('liblzfse.so.1')
    lib.lzfse_encode_buffer.restype = ctypes.c_size_t
    profile, auth, salt = 1, struct.pack('<I', 4 + 6) + b'test\0x', os.urandom(32)
    main = apple._hkdf(key, salt, b'AEA_AMK' + struct.pack('<I', profile), 32)
    clusters, done = [], 0
    while done < len(plain):
        number = len(clusters)
        ck = apple._hkdf(main, b'', b'AEA_CK' + struct.pack('<I', number), 32)
        prk, headers, macs, body = apple._extract(b'', ck), b'', b'', b''
        for index in range(per):
            data = plain[done:done + segment]
            done += len(data)
            if not data:
                headers, macs = headers + bytes(40), macs + bytes(32)
                continue
            out = ctypes.create_string_buffer(len(data) + 4096)
            size = lib.lzfse_encode_buffer(out, ctypes.c_size_t(len(data) - 1), data, ctypes.c_size_t(len(data)), None) if kind == b'e' else 0
            packed = out.raw[:size] if size else data
            k = apple._expand(prk, b'AEA_SK' + struct.pack('<I', index), 80)
            sealed = apple._ctr(k[32:64], k[64:80], packed)
            headers += struct.pack('<II', len(data), len(sealed)) + hashlib.sha256(data).digest()
            macs += apple._mac(k[:32], sealed)
            body += sealed
        material = apple._hkdf(ck, b'', b'AEA_CHEK', 80)
        clusters.append((material, apple._ctr(material[32:64], material[64:80], headers), macs, body))
    padding = b'padding!' * 9
    mac = hmac.digest(apple._hkdf(main, b'', b'AEA_PAK', 80)[:32], padding, 'sha256')
    pieces = [padding]
    for material, headers, macs, body in reversed(clusters):
        macs = mac + macs
        mac = apple._mac(material[:32], headers, macs)
        pieces.insert(0, headers + macs + body)
    rest = b''.join(pieces)
    total = 12 + len(auth) + 32 + 32 + 48 + 32 + len(rest)
    rk = apple._hkdf(main, b'', b'AEA_RHEK', 80)
    root = apple._ctr(rk[32:64], rk[64:80], struct.pack('<QQIIBB', len(plain), total, segment, per, kind[0], 2).ljust(48, b'\0'))
    seal = hmac.new(rk[:32], mac + auth + root + struct.pack('<Q', 32 + len(auth)), hashlib.sha256).digest()
    return struct.pack('<4sII', b'AEA1', profile, len(auth)) + auth + salt + seal + root + mac + rest


class Apple(http.server.BaseHTTPRequestHandler):
    """Sends ranges of `image`; every so many requests it drops the connection in the middle, and nobody answers for what lies behind `limit`."""
    image, sent, limit, drops, count = b'', 0, None, 0, 0

    def do_GET(self):
        cls = type(self)
        first, last = (int(x) for x in self.headers['Range'].removeprefix('bytes=').split('-'))
        data = cls.image[first:last + 1]
        cls.count += 1
        if cls.limit is not None and first > cls.limit:
            self.send_error(404)
            return
        self.send_response(206)
        self.send_header('Content-Range', f'bytes {first}-{last}/{len(cls.image)}')
        self.send_header('Content-Length', str(len(data)))
        self.end_headers()
        if cls.drops and cls.count % cls.drops == 0:
            data = data[:len(data) // 2]
        cls.sent += len(data)
        self.wfile.write(data)

    def log_message(self, *args):
        pass


def pack_of(image, plains, key):
    """The installer's description of a system with these windows, laid out like UniXNU's userdata step does."""
    windows, at, ipsw, objects = [], MIB, bytearray(os.urandom(777)), []
    for name, (plain, kind) in plains.items():
        source = archive_of(plain, key, 256 * 1024, 16) if kind == 'aea' else zlib.compress(plain, 6, -15) if kind == 'deflate' else plain
        windows.append(dict(name=name, offset=at, size=len(plain), sha256=hashlib.sha256(plain).hexdigest(),
                            source=dict(kind=kind, start=len(ipsw), size=len(source))))
        ipsw += source + os.urandom(333)
        at += -(-len(plain) // MIB) * MIB
    for window, (plain, _) in zip(windows, plains.values()):
        table = b''.join(hashlib.sha256(plain[i:i + BLOCK]).digest() for i in range(0, len(plain), BLOCK))
        window['table'] = dict(offset=at, size=len(table), sha256=hashlib.sha256(table).hexdigest())
        objects.append((window['name'] + '.vroot', at, len(table), hashlib.sha256(table).digest()))
        at += -(-len(table) // BLOCK) * BLOCK
    count = len(windows) + len(objects)
    manifest = struct.pack('<8sIIQ', b'SHNGROOT', 2, count, at)
    for name, offset, size, digest, sector, flags in [(w['name'], w['offset'], w['size'], bytes.fromhex(w['sha256']), 512, 1) for w in windows] + \
            [(*o, 4096, 3) for o in objects]:
        manifest += struct.pack('<32sQQII32s40s', name.encode(), offset, size, sector, flags, digest, b'')
    manifest = manifest.ljust(4064, b'\0')
    manifest += hashlib.sha256(manifest).digest()
    return dict(url=image, windows=windows, image_bytes=at, manifest_sha256=hashlib.sha256(manifest).hexdigest()), manifest, bytes(ipsw)


READER = r'''
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <strings.h>
#include <openssl/sha.h>
using SHA256_CTX = SHA256state_st;
typedef int IOReturn;
static const int kIOReturnSuccess = 0;
static const unsigned kDataMax = 1 << 20;
static FILE *image;
struct {const char *stage; uint64_t first, last; uint32_t magic0, magic1, manifest, windows;} gRootDiagnostic;
static int hostRead4k(unsigned, uint64_t lba, uint32_t blocks, void *to) {
  return fseeko(image, (off_t)(lba * 4096), SEEK_SET) || fread(to, 4096, blocks, image) != blocks;
}
#include "RootLayout.h"
#include "PersistOverlay.h"
struct Ops {
  uint64_t first;
  bool read(uint64_t b, uint32_t n, void *to) {return !hostRead4k(0, first + b, n, to);}
  bool write(uint64_t, uint32_t, const void *) {return false;}
  bool sync() {return false;}
};
int main(int argc, char **argv) {
  image = fopen(argv[1], "rb");
  RootLayout layout; const char *why = "";
  if (!findRootLayout(&layout, &why)) {printf("refused: %s\n", why); return 0;}
  printf("first=%llu manifest=%u windows=%u objects=%u", (unsigned long long)layout.userdataFirst, layout.manifestStatus, layout.windows, layout.objects);
  if (argc > 3) {
    uint64_t pages = strtoull(argv[2], 0, 10) / 4096, blocks = persist::windowBlocks(pages);
    uint8_t seed[32];
    for (int i = 0; i < 32; ++i) {unsigned v; sscanf(argv[3] + 2 * i, "%2x", &v); seed[i] = (uint8_t)v;}
    Ops ops {layout.userdataLast + 1 - 1024 * 256 - blocks};
    bool room = layout.userdataLast - layout.userdataFirst + 1 - blocks - 1024 * 256 >= (layout.imageBytes + 4095) / 4096 + 1024;
    persist::Overlay overlay;
    auto *bits = (uint8_t *)calloc(persist::bitmapBlocks(pages), 4096);
    auto opened = overlay.open(ops, pages, seed, false, bits);
    printf(" room=%d store=%s present=%llu", room, opened == persist::Open::Resumed ? "ready" : "not", (unsigned long long)overlay.present);
  }
  puts("");
}
'''


def reader(folder, core):
    source = folder / 'reader.cpp'
    source.write_text(READER)
    subprocess.run(['clang++', '-std=c++20', '-O1', '-w', '-I', REPO / 'drivers/ShengUfs', '-I', core / 'drivers/RamBlock', source, '-lcrypto',
                    '-o', folder / 'reader'], check=True)
    return lambda *args: subprocess.run([folder / 'reader', *map(str, args)], check=True, capture_output=True, text=True).stdout.strip()


def systems(folder, core, seeds):
    server = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Apple)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    rng, key = random.Random(5), os.urandom(32)
    plains = {'OS': (b''.join(rng.randbytes(3000) + bytes(5192) for _ in range(6000)) + rng.randbytes(1024), 'aea'),
              'SystemOS': (rng.randbytes(9 * MIB), 'aea'), 'App': (rng.randbytes(3 * MIB) + bytes(2 * MIB + 512), 'deflate')}
    pack, manifest, Apple.image = pack_of(f'http://127.0.0.1:{server.server_port}/ipsw', plains, key)
    path = folder / 'disk.img'
    factory(path)
    storage = disk.Storage(path)
    storage.apply(storage.shared(16))
    start = storage.macos.first * BLOCK
    whole = folder / 'macos.img'      # the partition's own file: what /dev/sda36 is on the tablet
    apple.RETRIES, seen = 12, []      # with every third request cut short, three tries sometimes all are

    def open_system(**options):
        return system.System(whole, options.pop('pack', pack), lambda name, done, total: seen.append((name, done, total)),
                             stream=lambda at, size, progress: apple.Remote(pack['url'], at, size, check=lambda u: u, progress=progress),
                             archive=lambda stream, total: apple.Archive(stream, total, key=key))
    with open(whole, 'wb') as out:
        out.truncate(storage.macos.bytes)
    apple.time.sleep = lambda seconds: None
    Apple.drops, Apple.limit = 3, len(Apple.image) // 3
    one = open_system()
    refused(one.write, 'the server went away and nobody noticed')
    expect(not one.is_there() and not any(one.manifest()), 'an unfinished system has a manifest')
    before = one._state()
    expect(before.get('window', {}).get('name') == 'OS' and before['window']['done'] > 0, 'the unfinished download was not remembered')
    one.close()
    Apple.limit, Apple.sent, seen[:] = None, 0, []
    one = open_system()
    one.write()
    expect(0 < Apple.sent < len(Apple.image) - before['window']['at'] + 3 * MIB, 'the download did not go on where it stopped')
    downloads = [done for name, done, _ in seen if name == 'download']
    expect(downloads == sorted(downloads) and downloads[-1] == sum(w['source']['size'] for w in pack['windows']), 'the progress is wrong')
    one.check()
    size, identity = 40 * GIB, 'ab' * 32
    if seeds:
        blob, size, identity = seed.for_size(seeds, system.largest_seed(storage.macos.bytes, pack['image_bytes']))
    one.new_store(size, identity)
    expect(one.has_store(size, identity) and not one.has_store(size, 'cd' * 32), 'the store is not found again')
    one.finish(manifest)
    expect(one.is_there(), 'the finished system is not recognized')
    one.close()
    for window, (plain, _) in zip(pack['windows'], plains.values()):
        with open(whole, 'rb') as image:
            image.seek(window['offset'])
            expect(image.read(window['size']) == plain, f'{window["name"]} differs')
    # Into its place on the disk, for the kernel's reader.
    subprocess.run(['cp', '--sparse=always', whole, folder / 'copy.img'], check=True)
    copy_sparse(whole, path, start)
    ask = reader(folder, core)
    line = ask(path, size, identity)
    expect(line == f'first={storage.macos.first} manifest=0 windows=3 objects=3 room=1 store=ready present=0', f'the kernel reads it as: {line}')
    expect('store=not' in ask(path, size, 'cd' * 32), 'the kernel took the store for another seed')
    # A damaged block on the storage is found; a damaged archive is refused.
    with open(whole, 'r+b') as image:
        image.seek(pack['windows'][1]['offset'] + 12345)
        image.write(b'\1\2\3')
    one = open_system()
    refused(one.check, 'a block that changed on the storage was not found')
    one.close()
    good = Apple.image
    for window in pack['windows']:
        # not the end of the packed one: there it is zeros, and a damaged length or distance between zeros gives the same zeros
        for where in (60, 200, *([] if window['name'] == 'App' else [window['source']['size'] // 2, window['source']['size'] - 5])):
            bad = bytearray(good)
            bad[window['source']['start'] + where] ^= 4
            Apple.image = bytes(bad)
            one = open_system()
            refused(one.write, f'{window["name"]} with a damaged byte {where} was accepted')
            expect(not any(one.manifest()), 'a refused system has a manifest')
            one.close()
    Apple.image = good
    server.shutdown()
    print('PASS: the system comes through dropped connections and a stop in the middle, reads back, and the kernel\'s own code finds the '
          'system and an empty data store; damaged archives and blocks are refused')


def copy_sparse(source, target, at):
    with open(source, 'rb') as one, open(target, 'r+b') as two:
        end, here = os.path.getsize(source), 0
        while here < end:
            try:
                here = os.lseek(one.fileno(), here, os.SEEK_DATA)
            except OSError:
                break
            stop = os.lseek(one.fileno(), here, os.SEEK_HOLE)
            while here < stop:
                one.seek(here)
                data = one.read(min(MIB, stop - here))
                two.seek(at + here)
                two.write(data)
                here += len(data)


def seeds_of_all_sizes(folder):
    import json
    known = json.loads((folder / 'sizes.json').read_text())['sizes']
    for gib in map(int, known):
        blob, size, identity = seed.for_size(folder, gib + 1)
        expect(size == gib * GIB and seed.pages_of(blob)[0] == size and seed.identity(*seed.pages_of(blob)) == identity, f'the seed of {gib} GiB')
        image = 17603493888
        least = image + (system.GUARD + 1 + size // BLOCK // 32768 + 1 + size // BLOCK) * BLOCK + system.RESERVE
        expect(gib <= system.largest_seed(least, image) <= gib + 1, f'the room for {gib} GiB')
    print(f'PASS: {len(known)} sizes of the data seed, from {min(map(int, known))} to {max(map(int, known))} GiB')


def volumes(folder):
    image, stage = folder / 'fat.img', folder / 'stage'
    (stage / 'EFI/UniXNU/Payloads').mkdir(parents=True)
    files = {'kernel.macho': os.urandom(9_000_001), 'scratch-data.img': os.urandom(3_000_000), 'kernel.macho.adt': b'x' * 19540}
    for name, data in files.items():
        (stage / 'EFI/UniXNU/Payloads' / name).write_bytes(data)
    env = dict(os.environ, MTOOLS_SKIP_CHECK='1')
    subprocess.run(['mformat', '-C', '-F', '-T', str(96 * 2048), '-v', 'UNIXNU', '-i', image, '::'], check=True, env=env)
    subprocess.run(['mcopy', '-i', image, '-s', '-Q', stage / 'EFI', '::/'], check=True, env=env)
    fat = payload.Fat(image.read_bytes())
    for name, data in files.items():
        expect(fat.read(f'EFI/UniXNU/Payloads/{name}') == data, f'{name} is read wrongly')
    for size in (3_000_000, 1, 0, 7_123_456, 2_000_000):
        files['scratch-data.img'] = os.urandom(size)
        fat.write(payload.SEED, files['scratch-data.img'])
        image.write_bytes(fat.v)
        check = subprocess.run(['fsck.fat', '-n', image], capture_output=True, text=True)
        expect(check.returncode == 0, 'fsck.fat: ' + check.stdout)
        for name, data in files.items():
            subprocess.run(['mcopy', '-n', '-o', '-i', image, f'::/EFI/UniXNU/Payloads/{name}', folder / 'out'], check=True, env=env)
            expect((folder / 'out').read_bytes() == data and fat.read(f'EFI/UniXNU/Payloads/{name}') == data, f'{name} after writing {size} bytes')
    refused(lambda: fat.write(payload.SEED, bytes(100 * MIB)), 'more than the volume holds was accepted')
    print('PASS: files replaced in the payload; mtools and fsck.fat agree')
    if payload.subprocess.run(['sh', '-c', 'command -v TianoCompress'], capture_output=True).returncode == 0:
        packed = payload.encode(bytes(fat.v))
        expect(payload.decode(packed) == bytes(fat.v), 'the payload does not come back')
        front = (bytes(56) + b'ARM\x64').ljust(0x300000, b'\7')
        raw = payload.join(front, packed)
        expect(payload.split(raw)[0][24:] == front[24:] and payload.decode(payload.split(raw)[1]) == bytes(fat.v), 'the payload is not found in its image')
        print('PASS: the payload is compressed, found and unpacked')


def tablets():
    """What the installer takes a tablet for, and what it refuses."""
    both, own = dict(memory=[12, 8, 16], touch=[0, 1]), model.BEFORE
    storages = {30491642: 128, 61731834: 256, 124000000: 512}      # the last 4 KiB block a partition may have
    for memory, known in ((11188688, 12), (11828188, 12), (7340032, 8), (7864320, 8), (14680064, 16), (15883652, 16), (13631488, None), (18874368, None), (5767168, None), (3932160, None)):
        for blocks, size in storages.items():
            for name, touch in ((CSOT, 0), (TIANMA, 1), ('m82_38_0c_0a', None), ('', None)):
                line = 'console=tty0 ' + (PANEL.format(name) if name else '') + ' androidboot.slot_suffix=_b'
                one = model.Model(memory << 10, blocks * BLOCK, line)
                case = f'{memory} KiB, {size} GB, panel "{name}": {one}'
                expect((one.memory, one.storage, one.touch) == (known, size, touch), case)
                expect(one.community == ((known, size, touch) != (12, 256, 0)), case)
                expect(bool(one.lacks(both)) == (known is None or touch is None), case)
                expect(bool(one.lacks(own)) == (known != 12 or touch != 0), case)
                expect(f'{size} GB 存储' in str(one) and ('没见过' in str(one) or '读不到' in str(one)) == bool(one.lacks(both)), case)
    # The name in every way it comes: quoted, as bootconfig, with the test's suffix, and none that only looks like one.
    for text in (f'x="1" msm_drm.dsi_display0="qcom,mdss_dsi_{TIANMA}_dualdsi_dsc_lcd_video:" y', f'msm_drm.dsi_display0 = "qcom,mdss_dsi_{TIANMA}_dualdsi_dsc_lcd_video"'):
        expect(model.Model(12 * GIB, 256 * 10 ** 9, text).touch == 1, text)
    expect(model.Model(12 * GIB, 256 * 10 ** 9, f'something={CSOT}').touch is None, 'a panel out of nowhere')
    with tempfile.TemporaryDirectory() as folder:      # the bootloader's line behind the end of the installer's own
        places = [Path(folder, name) for name in ('cmdline', 'bootargs', 'missing')]
        places[0].write_bytes(b'console=tty0\n')
        places[1].write_bytes(b'console=tty0\0 ' + PANEL.format(CSOT).encode() + b' androidboot.slot_suffix=_a\0')
        found = model.said(places)
        expect(model.Model(12 * GIB, 256 * 10 ** 9, found).touch == 0 and setup.words(found) == {'androidboot.slot_suffix': '_a'}, f'what was said: {found!r}')
    print('PASS: memory, storage and panel are told apart; a tablet that is not known is refused')


def module(name):
    import importlib.util
    spec = importlib.util.spec_from_file_location(name.replace('-', '_'), REPO / f'scripts/{name}.py')
    found = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(found)
    return found


def lzfse(data):
    import ctypes
    lib = ctypes.CDLL('liblzfse.so.1')
    lib.lzfse_encode_buffer.restype = ctypes.c_size_t
    out = ctypes.create_string_buffer(len(data) + 4096)
    size = lib.lzfse_encode_buffer(out, ctypes.c_size_t(len(out)), data, ctypes.c_size_t(len(data)), None)
    return ctypes.string_at(out, size)


def finished_build(folder, seed_, kernel, arguments):
    """The folder of an image packaged for the installer, as scripts/build-mac.sh leaves it, with a small volume."""
    payloads = folder / 'stage/EFI/UniXNU/Payloads'
    payloads.mkdir(parents=True)
    tree = b'unique-chip-id'.ljust(32, b'\0') + struct.pack('<IQ', 8, 2) + b'random-seed'.ljust(32, b'\0') + struct.pack('<I', 64) + bytes(64)
    for name, data in {'kernel.macho': kernel, 'scratch-data.img': seed_, 'kernel.macho.adt': tree, 'kernel.args': arguments}.items():
        (payloads / name).write_bytes(data)
    env = dict(os.environ, MTOOLS_SKIP_CHECK='1')
    subprocess.run(['mformat', '-C', '-F', '-T', str(40 * 2048), '-v', 'UNIXNU', '-i', folder / 'payload.img', '::'], check=True, env=env)
    subprocess.run(['mcopy', '-i', folder / 'payload.img', '-s', '-Q', folder / 'stage/EFI', '::/'], check=True, env=env)
    volume = (folder / 'payload.img').read_bytes()
    (folder / 'payload.json').write_text(json.dumps(dict(payload_sha256=hashlib.sha256(volume).hexdigest(), kernel_args=arguments.decode())))
    front = (bytes(56) + b'ARM\x64' + arguments).ljust(0x180000, b'\7')
    packed = struct.pack('<8sQII', payload.MAGIC, len(volume), payload.CHUNK, 40) + bytes(8 * 40)      # nothing here unpacks it
    raw, tail, head = payload.join(front, packed), b'\xd0\x0d\xfe\xed' + arguments, bytearray(4096)
    kernel_part = gzip.compress(raw, 1) + tail
    struct.pack_into('<8s4I', head, 0, b'ANDROID!', len(kernel_part), 0, 0, 1584)
    struct.pack_into('<I', head, 40, 4)
    (folder / 'boot.img').write_bytes(bytes(head) + kernel_part + bytes(-len(kernel_part) % 4096))
    return volume


def variants(folder):
    """A pack with builds for two sizes of memory: added by make-installer-pack.py, taken out again as on the tablet."""
    maker = module('make-installer-pack')
    random_ = random.Random(3)
    apples = b''.join(random_.randbytes(3000) + bytes(1000) for _ in range(2000))
    kernels = {memory: apples[:4_000_000] + b'for %d GB' % memory + apples[4_000_000:] for memory in (12, 8, 16)}
    seed_, wanted = random_.randbytes(5000), {}
    (folder / 'seed').mkdir()
    (folder / 'seed/sizes.json').write_text(json.dumps(dict(seed=hashlib.sha256(seed_).hexdigest())))
    (folder / 'kernelcache').write_bytes(apples)
    member = b'0\x84\0\0\0\0\x16\x04IM4P' + lzfse(apples) + b'more'
    pack = folder / 'pack'
    pack.mkdir()
    for memory, kernel in kernels.items():
        base = folder / f'base-{memory}'
        base.mkdir()
        finished_build(base, seed_, kernel, b'smp=1 touch-fw=%d memory=%d' % (memory == 8, memory))
        about, volume, parts = maker.build_of(base, folder / 'seed')
        expect(payload.Fat(volume).read(payload.SEED) == b'', 'the seed was left in the pack')
        wanted[memory] = dict(parts, volume=volume)
        if memory == 12:
            maker.difference(volume, folder / 'kernelcache', pack / 'payload.zst')
            for name, data in parts.items():
                (pack / name).write_bytes(data)
            for name in ('manifest.bin', 'start.bin', 'linux.gz', 'installer.dtb', 'touch-0.bin', 'touch-1.bin'):
                (pack / name).write_bytes(name.encode())
            (pack / 'seed').mkdir()
            (pack / 'seed/sizes.json').write_bytes((folder / 'seed/sizes.json').read_bytes())
            info = dict(version='1.2.3', memory=12, system={}, payload_sha256=hashlib.sha256(volume).hexdigest(),
                        kernelcache=dict(start=7, size=len(member), method=0, plain=len(apples), sha256=hashlib.sha256(apples).hexdigest()),
                        files={p.name: hashlib.sha256(p.read_bytes()).hexdigest() for p in pack.iterdir() if p.is_file()})
            (pack / 'pack.json').write_text(json.dumps(info))
            alone = bootimage.Pack(pack)
            alone.ready()
            expect(alone.models == dict(memory=[12], touch=[0, 1]), f'one build is for {alone.models}')
            refused(lambda: alone.choose(8), 'a build that is not there was chosen')
            refused(lambda: maker.add(pack, base, folder / 'seed', folder / 'kernelcache', 12), 'the same size was added twice', SystemExit)
        else:
            maker.add(pack, base, folder / 'seed', folder / 'kernelcache', memory)
    one = bootimage.Pack(pack)
    one.ready()
    expect(one.models == dict(memory=[12, 8, 16], touch=[0, 1]), f'the builds are for {one.models}')
    for memory in (12, 8, 16, 12):
        one.choose(memory)
        with tempfile.TemporaryDirectory() as scratch:
            volume = one.volume(lambda start, size: member if (start, size) == (7, len(member)) else b'', scratch)
        expect(volume == wanted[memory]['volume'], f'the payload for {memory} GB')
        expect(all(one.part(name) == wanted[memory][name] for name in ('front.bin', 'tail.dtb', 'page.bin')), f'the firmware for {memory} GB')
        expect(payload.Fat(volume).read('EFI/UniXNU/Payloads/kernel.macho') == kernels[memory], f'the kernel for {memory} GB')
        for touch in (0, 1):
            changed = payload.Fat(bootimage.touch_argument(volume, touch)).read('EFI/UniXNU/Payloads/kernel.args')
            expect(changed == b'smp=1 touch-fw=%d memory=%d' % (touch, memory), f'the arguments are {changed}')
    small = (pack / 'memory-8/payload.zst').stat().st_size
    expect(small < 100_000, f'the second build takes {small} bytes')
    (pack / 'memory-8/front.bin').write_bytes(b'damaged')
    refused(one.ready, 'a damaged second build was accepted')
    (pack / 'pack.json').write_text(json.dumps(dict(one.info, files={k: v for k, v in one.info['files'].items() if k != 'memory-8/tail.dtb'})))
    refused(bootimage.Pack(pack).ready, 'a second build with a part missing was accepted')
    print('PASS: builds for 8 and 16 GB beside the one for 12 GB; each comes out as it went in, with the arguments for either panel')


def panels(folder):
    """The panel's touch firmware, put into the start page and named in Linux's device tree."""
    firmwares = [(REPO / f'firmware/novatek/novatek_nt36532_m81_fw_{name}.bin').read_bytes() for name in bootimage.TOUCH_NAMES]
    for have in (0, 1):
        stage = os.urandom(5000) + firmwares[have] + os.urandom(3000)
        for touch in (0, 1):
            expect(bootimage.touch_stage(stage, firmwares, touch) == stage[:5000] + firmwares[touch] + stage[-3000:], 'the start page')
        source = f'/dts-v1/; / {{ chosen {{ }}; spi {{ touch@0 {{ reg = <0>; firmware-name = "{bootimage.TOUCH.format(bootimage.TOUCH_NAMES[have])}"; irq = <7>; }}; }}; }};'
        tree = subprocess.run(['dtc', '-q', '-I', 'dts', '-O', 'dtb'], input=source.encode(), capture_output=True, check=True).stdout
        for touch in (0, 1):
            made = bootimage.touch_tree(tree, touch)
            text = subprocess.run(['dtc', '-q', '-I', 'dtb', '-O', 'dts'], input=made, capture_output=True, check=True).stdout.decode()
            expect(len(made) == len(tree) and f'firmware-name = "{bootimage.TOUCH.format(bootimage.TOUCH_NAMES[touch])}";' in text and 'irq = <0x07>;' in text, text)
    refused(lambda: bootimage.touch_stage(b'nothing', firmwares, 0), 'a start page without a touch firmware was accepted')
    refused(lambda: bootimage.touch_tree(b'nothing', 0), 'a device tree without a touch firmware was accepted')
    refused(lambda: bootimage.touch_argument(b'touch-fw=0 touch-fw=1', 0), 'two touch firmwares at once were accepted')
    print("PASS: each panel's touch firmware goes into the start page and Linux's device tree")


def pages():
    """What the installer says on a tablet it has nothing for, and on one that contributors adapted, before it asks for anything else."""
    class Ui:
        def __init__(self, *answers):
            self.answers, self.seen = list(answers), []

        def choose(self, title, text='', items=(), **more):
            self.seen.append((title, text, [item['id'] for item in items], more.get('note', '')))
            answer = self.answers.pop(0)
            if answer == 'back':
                raise setup.Back
            return answer

    class Pack:
        version, info, chosen = '1.2.3', dict(name='macOS'), None

        def __init__(self, memory):
            self.models = dict(memory=memory, touch=[0, 1])

        def choose(self, memory):
            self.chosen = memory

    class Tablet:
        def __init__(self, memory, storage, panel):
            self.model = model.Model(memory * GIB - GIB // 2, storage * 10 ** 9, PANEL.format(panel) if panel else '')
            self.battery = lambda: None
            self.present = type('', (), dict(macos=None, android=b'x', about={}))
            self.storage = type('', (), dict(macos=None))

    def home(memory, storage, panel, *answers, builds=(12,)):
        ui, pack = Ui(*answers), Pack(list(builds))
        one = setup.Installer(ui, Tablet(memory, storage, panel), pack)
        one.unfinished = lambda: False
        return one, ui, pack
    for tablet, builds in (((8, 128, TIANMA), (12,)), ((16, 512, CSOT), (12, 8)), ((12, 256, 'm99_00_00_00'), (12,)), ((12, 256, ''), (12,))):
        one, ui, pack = home(*tablet, 'power', builds=builds)
        one.power = lambda: None
        one.home()
        title, text, items, note = ui.seen[0]
        expect(title == '没有适合这台平板的版本' and items == ['power'] and '不能安装或更新' in text and str(one.tablet.model) in text, f'{tablet}: {ui.seen}')
        for step in (one.install, one.go_on, one.update):
            refused(step, f'{tablet} was not refused')
        expect(len(ui.seen) == 1 and pack.chosen is None and one.asked() is None, f'{tablet}: {ui.seen}')
    for tablet, builds, community in (((12, 256, CSOT), (12,), False), ((12, 512, TIANMA), (12,), True), ((12, 512, CSOT), (12,), True),
                                      ((8, 128, TIANMA), (12, 8), True), ((8, 256, CSOT), (12, 8), True),
                                      ((16, 512, CSOT), (12, 8, 16), True)):
        one, ui, pack = home(*tablet, 'power', builds=builds)
        one.power = lambda: None
        one.home()
        expect('install' in ui.seen[0][2] and ('社区适配' in ui.seen[0][3]) == community, f'{tablet}: {ui.seen}')
        for answer in ('back', 'go'):
            one, ui, pack = home(*tablet, *([answer] if community else []), builds=builds)

            def after():
                raise KeyboardInterrupt      # the next thing after this page
            one.ready = after
            try:
                one.install()
            except setup.Back:
                ended = 'went back'
            except KeyboardInterrupt:
                ended = 'went on'
            expect(ended == ('went back' if community and answer == 'back' else 'went on') and pack.chosen == tablet[0], f'{tablet}, {answer}: {ended}')
            expect([title for title, *_ in ui.seen] == (['社区适配的版本'] if community else []), f'{tablet}: {ui.seen}')
    # The newest release says what it is for before it is downloaded; one that does not say it is for 12 GB and the CSOT panel.
    for tablet, models, title in (((12, 256, CSOT), None, '有新版本 1.3.0'), ((12, 512, TIANMA), None, '新版本不适合这台平板'), ((8, 128, TIANMA), None, '新版本不适合这台平板'),
                                  ((8, 128, TIANMA), dict(memory=[12, 8], touch=[0, 1]), '有新版本 1.3.0'), ((8, 128, TIANMA), dict(memory=[12], touch=[0, 1]), '新版本不适合这台平板'),
                                  ((12, 512, TIANMA), dict(memory=[12], touch=[0, 1]), '有新版本 1.3.0')):
        one, ui, _ = home(*tablet, 'go:ours', 'back')
        ui.show = lambda *_, **__: None
        one.network, one.image = lambda: None, lambda *_: (_ for _ in ()).throw(AssertionError('downloaded'))
        def web(name, most, source, models=models):
            version = '1.3.0' if source['id'] == 'ours' else '0'
            return json.dumps(dict(version=version, size=5, sha256='', **(dict(models=models) if models and source['id'] == 'ours' else {}))).encode()
        one.web = web
        refused(one.newer, f'{tablet} went on', setup.Back)
        expect([seen[0] for seen in ui.seen] == ['选择要更新的版本', title], f'{tablet}, {models}: {ui.seen}')
        expect(ui.seen[0][2] == ['go:ours', 'none:upstream'], f'{tablet}: the channels are {ui.seen[0]}')
    print('PASS: a tablet without a build is told so and nothing goes on; one that contributors adapted is called that first')


def given_back(folder):
    """Android gets its storage back: from both systems and from macOS alone, and where an installation stopped before it wrote the boot partition."""
    class Ui:
        page = ''

        def __init__(self):
            self.seen = []

        def show(self, *_, **__):
            pass

        def choose(self, title, text, items, **_):
            self.seen.append(title)
            return items[0]['id']
    path = folder / 'disk.img'

    def ending(how=''):
        raise KeyboardInterrupt(how)
    kept, setup.restart = setup.restart, ending
    make, setup.start_image.android_boot = setup.start_image.android_boot, lambda image: b'taken out of ' + image
    try:
        for android, image, parts, there, how in ((16, b'start', {'keep': b''}, True, ''), (0, b'start', {'macos': b''}, False, 'bootloader'), (0, b'own', None, True, ''), (16, b'own', None, True, '')):
            factory(path)
            storage = disk.Storage(path)
            before = storage.table.entries
            storage.apply(storage.shared(android))
            for name in ('userdata', 'metadata'):
                (folder / name).write_bytes(b'Z' * 5000)
            present = type('', (), dict(macos=None, about={}, android=b'x' if there else None, parts=parts))
            tablet = type('', (), dict(storage=storage, disk=path, present=present, changed=set(), open_storage=lambda self: None, battery=lambda self: None,
                                       nodes={name: (folder / name, path) for name in ('userdata', 'metadata')}))()
            one, written = setup.Installer(Ui(), tablet, None), []
            one.ready, one.present_image, one.write_boot = lambda **_: None, lambda image=image: image, lambda image, work, written=written: (work.next(), written.append(image))
            try:
                one.android()
            except KeyboardInterrupt as end:
                ended = end.args[0]
            expect(disk.Table(path).entries == before and ended == how, f'{android} GB for Android, {image}: the table is another one, or it ended with {ended!r}')
            expect(written == ([] if not there else [b'own'] if parts is None else [b'taken out of start']), f'{android} GB for Android: {written} was written to the boot partition')
            expect(not any((folder / 'userdata').read_bytes()[:5000]) and not any((folder / 'metadata').read_bytes()[:5000]), 'the old data are still there')
    finally:
        setup.restart, setup.start_image.android_boot = kept, make
    print("PASS: Android's storage comes back with and without its boot image, also after an installation that stopped")


def accounts():
    """The account and the region that go into the data volume: what is refused, and that what is written reads back."""
    for name, fault in (('tester', None), ('a_1', None), ('a' * 31, None), ('a' * 32, 'user'), ('', 'user'), ('1a', 'user'), ('A', 'user'), ('a b', 'user'), ('a/b', 'user'),
                        ('a\n', 'user'), ('root', 'reserved'), ('shared', 'reserved')):
        expect(seedcfg.account_fault(name, 'x') == fault, f'the name {name!r}')
    for password, fault in (('x', None), ('\u5bc6', None), ('', 'password'), ('a\0b', 'password'), ('x' * 63, None), ('x' * 64, 'password')):
        expect(seedcfg.account_fault('tester', password) == fault, f'the password {password!r}')
    value = {'': [], 'a': {'b': [1, -1, 255, 256, 65536, 1 << 40, True, False, 1.5, b'\0\1', 'x' * 20, '\u5bc6\u7801', list(range(300))]}, 'z': 'y'}
    ours = seedcfg.bplist_dumps(value)
    expect(plistlib.loads(ours) == value and seedcfg.bplist_loads(plistlib.dumps(value, fmt=plistlib.FMT_BINARY)) == value and seedcfg.bplist_loads(ours) == value,
           'a property list does not read back')
    some = {'a': [], 'b&<': {'c': [1, -5, 2.5, True, False, '', ' x\n<&>"\'\u5bc6 ', b'\0\1\2' * 40, {}]}, 'd': 'y'}
    expect(seedcfg.plist_loads(plistlib.dumps(some)) == some and seedcfg.plist_loads(plistlib.dumps(some, fmt=plistlib.FMT_BINARY)) == some, 'an XML property list reads differently')
    expect(seedcfg.plist_loads(b'\xef\xbb\xbf<?xml version="1.0"?>\n<!-- a <b> -->\n<plist version="1.0"><dict><key>k</key><true/></dict></plist>') == {'k': True}, 'a short XML list')
    for broken in (b'', b'x', b'<plist><dict>', b'<plist><dict><string>a</string></dict></plist>', b'<plist><date>2001-01-01T00:00:00Z</date></plist>', b'<plist><true/><true/></plist>'):
        refused(lambda: seedcfg.plist_loads(broken), f'{broken!r} was read as a property list', ValueError)
    found = plistlib.loads(seedcfg.shadow('pass'))['SALTED-SHA512-PBKDF2']
    expect(hashlib.pbkdf2_hmac('sha512', b'pass', found['salt'], found['iterations'], 128) == found['entropy'], 'the password does not fit its own hash')
    for password in ('admin', 'p' * 11, 'p' * 12, '\u5bc6'):
        stored = seedcfg.kcpassword(password)
        plain = bytes(byte ^ seedcfg.KCPASSWORD_KEY[at % 11] for at, byte in enumerate(stored))
        expect(len(stored) % 12 == 0 and plain.split(b'\0')[0].decode() == password, 'the password for logging in does not read back')
    for region, info in seedcfg.REGIONS.items():
        languages, locale, zone = seedcfg.localization(region)
        expect(languages[0].startswith(info['language']) and locale == region and (region == 'zh_CN') == (languages[0] == 'zh-Hans-CN'), f'{region}: {languages}')
    # The default is what the pack's own seed holds, unless that is one from before the seeds had a language.
    new = b'..zh-Hans-CN..'
    expect(seedcfg.apply(new, 'same', {}) == (new, 'same') and seedcfg.apply(new, 'same', dict(user='admin', password='admin', region='zh_CN')) == (new, 'same'),
           'the default settings changed the seed')
    kept, seedcfg.seed.unpack = seedcfg.seed.unpack, lambda *_: (_ for _ in ()).throw(KeyboardInterrupt)
    try:
        for blob, change in ((b'..', {}), (new, dict(user='tester')), (new, dict(password='x')), (new, dict(region='ja_JP'))):
            refused(lambda: seedcfg.apply(blob, '', change), f'{change} left the seed as it was', KeyboardInterrupt)
    finally:
        seedcfg.seed.unpack = kept
    print('PASS: names and passwords, property lists, the stored password; the default settings leave the seed alone')


def networks():
    """A network with the internet behind it, one that shows its own sign-in page first, and one with nothing."""
    class Answer(http.server.BaseHTTPRequestHandler):
        page = b''

        def do_GET(self):
            self.send_response(200)
            self.end_headers()
            self.wfile.write(self.page)

        def log_message(self, *_):
            pass
    server = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Answer)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    net.PROBE = f'http://127.0.0.1:{server.server_port}/'
    net.use_proxy('')      # this computer's own

    def why():
        try:
            net.reach()
        except net.Failed as problem:
            return problem.why
    Answer.page = b'<HTML><HEAD><TITLE>Success</TITLE></HEAD><BODY>Success</BODY></HTML>'
    expect(why() is None, 'a network with the internet was refused')
    Answer.page = b'<html><title>Sign in</title></html>'
    expect(why() == 'page', 'a sign-in page was taken for the internet')
    # A proxy looks the names up itself, and an address without its port is none.
    Answer.page, net.PROBE = b'Success', 'http://nowhere.invalid/'
    expect(why() == 'internet', 'a name that does not exist answered')
    expect(not net.use_proxy('127.0.0.1') and not net.use_proxy('a proxy:80') and net.proxy() == '', 'this is no proxy')
    expect(net.use_proxy(f' http://127.0.0.1:{server.server_port}/ ') and net.proxy() == f'127.0.0.1:{server.server_port}', 'this is a proxy')
    expect(why() is None, 'the proxy was not asked')
    server.shutdown()
    server.server_close()
    expect(why() == 'proxy', 'a proxy that is not there was accepted')
    expect(net.use_proxy('') and net.proxy() == '' and why() == 'internet', 'a network without the internet was accepted')
    print('PASS: a network is accepted only when Apple answers through it, or through the proxy')


def wifi_proxy():
    """A Wi-Fi connection that just succeeded asks for an HTTP proxy; blank and confirm means none."""
    class Ui:
        def __init__(self, proxy_answer):
            self.answers, self.seen, self.status = ['secret', proxy_answer], [], ''

        def show(self, page, **fields):
            self.seen.append(('show', page, fields.get('title')))

        def ask(self, page, **fields):
            self.seen.append(('ask', page, fields.get('title')))
            return {'text': self.answers.pop(0)}

        def choose(self, title, text='', items=(), **fields):
            self.seen.append(('choose', title))
            return '0'

    class Tablet:
        battery = lambda self: None

    class Wifi:
        def connected(self):
            return False

        def scan(self):
            return [dict(name='ASUS', bars=4, secure=True)]

        def connect(self, name, password):
            self.name = name

        def leave(self):
            pass

    old = net.cable, net.Wifi, net.reach, net.SAVED
    with tempfile.TemporaryDirectory() as folder:
        net.SAVED = Path(folder) / 'wifi.json'
        net.cable, net.Wifi, net.reach = lambda: False, Wifi, lambda: None
        try:
            for answer, expected in (('', ''), ('192.168.1.10:7890', '192.168.1.10:7890')):
                net.use_proxy('')
                ui = Ui(answer)
                one = setup.Installer(ui, Tablet(), None)
                one.network()
                asked = [entry[2] for entry in ui.seen if entry[0] == 'ask']
                expect(asked == ['ASUS', 'HTTP 代理'], f'questions after Wi-Fi connection: {asked}')
                expect(one.online and net.proxy() == expected, f'proxy after Wi-Fi connection: {net.proxy()!r}')
        finally:
            net.cable, net.Wifi, net.reach, net.SAVED = old
            net.use_proxy('')
    print('PASS: after Wi-Fi connects the proxy field is shown; blank and confirm leaves no proxy')


def wifi_saved():
    """A working password is kept for the next Wi-Fi page: marked saved, filled in, but neither chosen nor sent on."""
    class Ui:
        def __init__(self, answers, texts):
            self.answers, self.texts, self.seen, self.status = list(answers), list(texts), [], ''

        def show(self, page, **fields):
            self.seen.append(('show', page, fields.get('title')))

        def ask(self, page, **fields):
            self.seen.append(('ask', page, fields.get('title'), fields.get('value')))
            text = self.texts.pop(0)
            if text is None:
                raise setup.Back
            return {'text': text}

        def choose(self, title, text='', items=(), **fields):
            self.seen.append(('choose', title, [(item['title'], item.get('text', '')) for item in items]))
            answer = self.answers.pop(0)
            if answer == 'back':
                raise setup.Back
            return answer

    class Tablet:
        battery = lambda self: None

    class Wifi:
        def __init__(self):
            self.tries = []

        def connected(self):
            return False

        def scan(self):
            return [dict(name='ASUS', bars=4, secure=True), dict(name='other', bars=2, secure=True), dict(name='cafe', bars=1, secure=False)]

        def connect(self, name, password):
            self.tries.append((name, password))

        def leave(self):
            pass

    old = net.cable, net.Wifi, net.reach, net.SAVED
    with tempfile.TemporaryDirectory() as folder:
        net.SAVED = Path(folder) / 'wifi.json'
        net.cable, net.reach = lambda: False, lambda: None
        wifi = Wifi()
        net.Wifi = lambda: wifi
        try:
            one = setup.Installer(Ui(['0'], ['secret', '']), Tablet(), None)
            try:
                one.network()
            except setup.Back:
                pass
            expect(wifi.tries == [('ASUS', 'secret')] and net.saved() == {'ASUS': 'secret'}, f'the password was not saved: {wifi.tries}, {net.saved()}')
            # Returning to the Wi-Fi page shows the mark and fills the field in; nothing is chosen or connected until the user acts.
            wifi.tries.clear()
            ui = Ui(['0', 'back'], [None])
            one = setup.Installer(ui, Tablet(), None)
            try:
                one.network()
                raise AssertionError('the password page did not come back')
            except setup.Back:
                pass
            listed = next(entry for entry in ui.seen if entry[0] == 'choose' and entry[1] == '连接 Wi-Fi')
            expect(listed[2][:3] == [('ASUS', '已保存'), ('other', '需要密码'), ('cafe', '')], f'the saved mark is wrong: {listed[2]}')
            asked = [entry for entry in ui.seen if entry[0] == 'ask']
            expect(asked == [('ask', 'type', 'ASUS', 'secret')], f'the saved password was not filled in: {asked}')
            expect(not wifi.tries, 'a saved network was connected without the user pressing connect')
            # A wrong password is not kept, and a new network's right one is.
            class Bad(Wifi):
                def connect(self, name, password):
                    self.tries.append((name, password))
                    if password == 'wrong':
                        raise net.Failed('password')
            bad, net.Wifi = Bad(), lambda: None
            net.Wifi = lambda: bad
            one = setup.Installer(Ui(['0', 'back'], ['wrong']), Tablet(), None)
            try:
                one.network()
                raise AssertionError('the wrong password was accepted')
            except setup.Back:
                pass
            expect(bad.tries == [('ASUS', 'wrong')] and net.saved() == {'ASUS': 'secret'}, f'a wrong password was saved: {net.saved()}')
            bad.tries.clear()
            setup.Installer(Ui(['1', ''], ['right', '']), Tablet(), None).network()
            expect(bad.tries == [('other', 'right')] and net.saved() == {'ASUS': 'secret', 'other': 'right'},
                   f'a new password was not saved: {bad.tries}, {net.saved()}')
        finally:
            net.cable, net.Wifi, net.reach, net.SAVED = old
    print('PASS: Wi-Fi passwords are saved, marked and filled in without choosing or connecting by themselves')


def crowded():
    """A supplicant as in a block of flats: 300 access points, answers that end at 4096 bytes as its own do, a scan event among them."""
    points = [dict(id=3 * n + 5, level=-40 - n % 50, flags='[WPA2-PSK-CCMP][ESS]' if n % 3 else '[ESS]',
                   ssid=('' if n % 20 == 19 else f'flat {n // 2}' if n % 7 else f'\\xe5\\xae\\xb6 {n // 2} = "x"')) for n in range(300)]

    def answer(command):
        if command in ('SCAN', 'PING'):
            return 'OK'
        if command.startswith('BSS RANGE='):
            expect(command.endswith('- MASK=0x21881'), command)
            first, text = int(command[10:].split('-')[0]), ''
            for one in points:
                if one['id'] >= first:
                    entry = ''.join(f'{key}={value}\n' for key, value in one.items()) + ('####\n' if one is points[-1] else '====\n')
                    if len(text) + len(entry) >= 4096:
                        break
                    text += entry
            return text
        return 'FAIL'

    theirs, ours = socket.socketpair(socket.AF_UNIX, socket.SOCK_DGRAM)
    asked = []

    def serve():
        while command := theirs.recv(4096).decode():
            asked.append(command)
            theirs.send(answer(command).encode())
            if command == 'SCAN':
                theirs.send(b'<3>CTRL-EVENT-SCAN-RESULTS ')
    thread = threading.Thread(target=serve, daemon=True)
    thread.start()
    wifi = net.Wifi.__new__(net.Wifi)
    wifi.socket, wifi.events = ours, net.deque()
    found = wifi.scan()
    names = {net.readable(one['ssid']) for one in points if one['ssid']}
    expect(len(asked) > 4, 'the list was not longer than one answer')
    expect({one['name'] for one in found} == names and len(found) == len(names), f'{len(found)} of {len(names)} networks')
    expect(found[0]['bars'] == 4 and all(a['bars'] >= b['bars'] for a, b in zip(found, found[1:])), 'the strongest are not first')
    expect({one['secure'] for one in found} == {True, False}, 'open and closed networks look the same')
    points.clear()
    expect(wifi.scan() == [], 'networks out of nowhere')
    theirs.close(), ours.close()
    print('PASS: all networks of a crowded place are found, also those behind the end of one answer')


def passwords():
    """A supplicant that is refused a password tells of it right behind other events, in front of its answer to the next question."""
    theirs, ours = socket.socketpair(socket.AF_UNIX, socket.SOCK_DGRAM)
    right, state = 'the right one', {}

    def serve():
        while command := theirs.recv(4096).decode():
            word, reply = command.split()[0], 'OK'
            if word == 'ADD_NETWORK':
                reply = '0'
            elif ' psk ' in command:
                state['given'] = command.split(' psk ', 1)[1].strip('"')
            elif word == 'STATUS':
                if state.pop('refuse', False):
                    theirs.send(b'<3>CTRL-EVENT-DISCONNECTED bssid=02:00:00:00:00:01 reason=15')
                    theirs.send(b'<3>CTRL-EVENT-SSID-TEMP-DISABLED id=0 ssid="home" auth_failures=1 duration=10 reason=WRONG_KEY')
                reply = 'wpa_state=' + ('COMPLETED' if state.get('given') == right else 'SCANNING')
            theirs.send(reply.encode())
            if word == 'SELECT_NETWORK':
                state['refuse'] = state['given'] != right
                theirs.send(b'<3>Trying to associate with 02:00:00:00:00:01')
    threading.Thread(target=serve, daemon=True).start()
    wifi = net.Wifi.__new__(net.Wifi)
    wifi.socket, wifi.events, wifi.name = ours, net.deque(), 'wlan0'
    leased, net.lease = net.lease, lambda name: None
    try:
        began = time.monotonic()
        try:
            wifi.connect('home', 'a wrong one')
            why = ''
        except net.Failed as problem:
            why = problem.why
        expect(why == 'password' and time.monotonic() - began < 10, f'a wrong password was reported as "{why}"')
        wifi.connect('home', right)      # nothing of the first attempt counts any more
    finally:
        net.lease = leased
    theirs.close(), ours.close()
    print('PASS: a wrong password is told from a network out of reach')


def releases(folder):
    """The installer looks for the newest release: GitHub's interface, its website when that does not help, and the file in pieces."""
    asked, image = [], os.urandom(3 << 20)

    class GitHub(http.server.BaseHTTPRequestHandler):
        broken, pieces = set(), 0

        def do_GET(self):
            name = self.path.strip('/')
            asked.append(name)
            place = f'http://127.0.0.1:{self.server.server_port}/'
            files = {'api': json.dumps(dict(assets=[dict(name=n, url=place + 'asset-' + n) for n in ('installer.img', 'installer.json')])).encode(),
                     'files-installer.json': b'{"version": "0.2.0"}', 'files-installer.img': image}
            if name.partition('-')[0] in self.broken:
                self.send_response(403)
                self.end_headers()
            elif name.startswith(('asset-', 'site-')):
                if name.startswith('asset-') and self.headers['Accept'] != 'application/octet-stream':
                    return self.send_error(400)
                self.send_response(302)
                self.send_header('Location', place + 'files-' + name.partition('-')[2])
                self.end_headers()
            else:
                data, first = files[name], int((self.headers['Range'] or 'bytes=0-')[6:-1])
                self.send_response(206 if first else 200)
                self.send_header('Content-Length', str(len(data) - first))
                self.end_headers()
                self.wfile.write(data[first:first + (1 << 20)])      # and the connection ends

        def log_message(self, *_):
            pass
    server = http.server.ThreadingHTTPServer(('127.0.0.1', 0), GitHub)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    place = f'http://127.0.0.1:{server.server_port}/'
    source = dict(setup.RELEASES[0], release=place + 'api', latest=place + 'site-')

    class Work:
        def report(self, *_, **__):
            pass

    def fetched(path):
        one = setup.Installer(None, None, None)
        expect(one.web('installer.json', 99, source) == b'{"version": "0.2.0"}', 'the newest version was not found')
        waited, apple.time.sleep = apple.time.sleep, lambda seconds: None
        try:
            apple.persistent(lambda: one.download('installer.img', path, len(image), Work(), source))
            if path.name == 'again':      # the address it led to stops to hold
                GitHub.broken = {'files'}
                path.write_bytes(image[:99])
                refused(lambda: one.download('installer.img', path, len(image), Work(), source), 'the old address held')
                GitHub.broken = set()
                apple.persistent(lambda: one.download('installer.img', path, len(image), Work(), source))
        finally:
            apple.time.sleep = waited
        expect(path.read_bytes() == image, 'the download differs')
        return ' '.join(asked), asked.clear()
    first = 'api asset-installer.json files-installer.json asset-installer.img files-installer.img files-installer.img files-installer.img'
    got = fetched(folder / 'release')[0]
    expect(got == first, f'asked for {got}')
    got = fetched(folder / 'again')[0]
    expect(got == first + ' files-installer.img asset-installer.img files-installer.img files-installer.img files-installer.img', f'asked for {got}')
    left, digest = folder / 'left', hashlib.sha256(image).hexdigest()
    left.write_bytes(bytes(len(image)))      # an earlier download, whole but damaged
    setup.Installer(None, None, None).image(left, len(image), digest, Work(), source)
    expect(left.read_bytes() == image, 'the download before this one was kept')
    refused(lambda: setup.Installer(None, None, None).image(left, len(image), '0' * 64, Work(), source), 'a damaged download was accepted', (apple.Invalid,))
    asked.clear()
    for broken in ('api', 'asset'):
        GitHub.broken = {broken}
        got = fetched(folder / broken)[0]
        expect(got.count('site-') == 2 and got.count('files-installer.img') == 3, f'asked for {got}')
    GitHub.broken = {'api', 'site'}
    refused(lambda: setup.Installer(None, None, None).web('installer.json', 99, source), 'nothing answered, and nobody noticed')
    server.shutdown()
    server.server_close()
    print("PASS: the newest release is found by GitHub's interface or its website and fetched in pieces")


def updates():
    """Checking updates looks at our release and the upstream one; both can be chosen, and upstream says what it leaves out."""
    class Ui:
        def __init__(self, *answers):
            self.answers, self.seen = list(answers), []
            self.status, self.page = '', ''
            self.program = type('', (), dict(stdout=None))()

        def show(self, *_, **__):
            pass

        def choose(self, title, text='', items=(), **more):
            self.seen.append((title, text, [(item['id'], item['title'], item.get('text', '')) for item in items], more.get('note', '')))
            answer = self.answers.pop(0)
            if answer == 'back':
                raise setup.Back
            return answer

    class Tablet:
        def __init__(self, version):
            self.model = model.Model(12 * GIB - GIB // 2, 256 * 10 ** 9, PANEL.format(CSOT))
            self.present = type('', (), dict(about={'version': version}))
            self.battery = lambda: None

    def run(version, answers, infos):
        ui = Ui(*answers)
        one = setup.Installer(ui, Tablet(version), None)
        one.network = lambda: None
        one.proxy = lambda: None
        chosen = []

        def web(name, most, source):
            info = infos[source['id']]
            if isinstance(info, Exception):
                raise info
            return json.dumps(info).encode()

        def image(path, size, digest, work, source):
            chosen.append(source['id'])
            expect(digest == 'ab' * 32 and size == 5000000, 'the chosen release was not used')

        one.web = web
        one.image = image
        one.run = lambda path: (_ for _ in ()).throw(setup.Back)
        refused(one.newer, 'the update did not stop after downloading', setup.Back)
        return ui, chosen

    def info(version, **more):
        return dict(version=version, size=5000000, sha256='ab' * 32, changes=version + ' 的更新', models=dict(memory=[12], touch=[0, 1]), **more)

    # Both are newer: the page lets one choose the source, and upstream carries the warning.
    ui, chosen = run('0.4.12', ['go:ours', 'go'], dict(ours=info('0.4.13'), upstream=info('0.5.26')))
    title, text, items, note = ui.seen[0]
    expect(title == '选择要更新的版本' and [one[0] for one in items] == ['go:ours', 'go:upstream'], f'the source choices are {ui.seen}')
    expect([one[1] for one in items] == ['我们的版本 0.4.13', '上游 fangjiejiee 版本 0.5.26'], f'the source titles are {items}')
    expect('手动刷入' in items[1][2] and '现在 0.4.12' in note, f'the upstream warning or current version is missing: {ui.seen[0]}')
    expect(ui.seen[1][0] == '有新版本 0.4.13' and '0.4.13 的更新' in ui.seen[1][1] and '上游' not in ui.seen[1][1] and chosen == ['ours'],
           f'our update page is {ui.seen}')
    ui, chosen = run('0.4.12', ['go:upstream', 'go'], dict(ours=info('0.4.13'), upstream=info('0.5.26')))
    expect('上游 fangjiejiee 不带我们的版本' in ui.seen[1][1] and '手动刷入' in ui.seen[1][1] and '0.5.26 的更新' in ui.seen[1][1] and chosen == ['upstream'],
           f'the upstream update page is {ui.seen}')
    # Only the upstream one is newer: both channels are still shown, ours as a placeholder, which does nothing when tapped.
    ui, chosen = run('0.4.12', ['none:ours', 'go:upstream', 'go'], dict(ours=info('0.4.12'), upstream=info('0.5.26')))
    expect([page[0] for page in ui.seen[:3]] == ['选择要更新的版本'] * 2 + ['有新版本 0.5.26'], f'the upstream pages are {ui.seen}')
    expect([one[0] for one in ui.seen[0][2]] == ['none:ours', 'go:upstream'], f'the one-sided channels are {ui.seen[0]}')
    expect(ui.seen[0][2][0][1] == '我们的版本 0.4.12' and ui.seen[0][2][0][2] == '暂无更新', f'the placeholder is {ui.seen[0]}')
    expect('手动刷入' in ui.seen[2][1] and chosen == ['upstream'], f'the upstream page is {ui.seen}')
    # Only ours is newer: upstream is the placeholder.
    ui, chosen = run('0.4.12', ['go:ours', 'go'], dict(ours=info('0.4.13'), upstream=info('0.4.12')))
    expect([one[0] for one in ui.seen[0][2]] == ['go:ours', 'none:upstream'] and ui.seen[0][2][1][1:] == ('上游 fangjiejiee 版本 0.4.12', '暂无更新'),
           f'the other one-sided channels are {ui.seen[0]}')
    expect(ui.seen[1][0] == '有新版本 0.4.13' and chosen == ['ours'], f'our one-sided update page is {ui.seen}')
    # Neither is newer.
    ui, chosen = run('0.5.26', ['back'], dict(ours=info('0.4.12'), upstream=info('0.5.26')))
    expect(ui.seen[0][0] == '已经是最新版本' and not chosen, f'the up-to-date page is {ui.seen}')
    # One source fails: the other is still offered, and the page says which was not checked.
    ui, chosen = run('0.4.12', ['go:ours', 'go'], dict(ours=info('0.4.13'), upstream=OSError('down')))
    expect([one[0] for one in ui.seen[0][2]] == ['go:ours', 'none:upstream'] and ui.seen[0][2][1][2] == '暂无更新', f'the partial channels are {ui.seen[0]}')
    expect('未能检查：上游 fangjiejiee 版本' in ui.seen[1][1] and chosen == ['ours'], f'the partial check is {ui.seen}')
    # Nothing can be checked: the retry page appears.
    ui, chosen = run('0.4.12', ['back'], dict(ours=OSError('down'), upstream=OSError('down')))
    expect(ui.seen[0][0] == '检查更新没有成功' and not chosen, f'the failed check page is {ui.seen}')
    print('PASS: updates check our release and the upstream one, can choose either, and warn before leaving for upstream')


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--seed', type=Path)
    parser.add_argument('--core', type=Path, default=REPO.parent / 'UniXNU')
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix='check-installer-') as folder:
        folder = Path(folder)
        networks()
        wifi_proxy()
        wifi_saved()
        crowded()
        passwords()
        releases(folder)
        updates()
        tablets()
        pages()
        accounts()
        panels(folder)
        partitions(folder)
        given_back(folder)
        (folder / 'variants').mkdir()
        variants(folder / 'variants')
        volumes(folder)
        systems(folder, args.core, args.seed)
        if args.seed:
            seeds_of_all_sizes(args.seed)


if __name__ == '__main__':
    main()
