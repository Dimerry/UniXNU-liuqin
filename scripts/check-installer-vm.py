#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""The whole installer.img in a virtual tablet: its own Linux, its own interface on a panel of the tablet's size, touched by a finger, a storage
with the factory's partitions, and a small server in Apple's place.

  check-installer-vm.py INSTALLER --ui HOST_UI --font FONT [--core UNIXNU] [--work FOLDER] [--memory 8] [--panel tm] [--default-account]
                        [fits|install|look|asked|online|restore ...]

fits      installer.img is started on tablets with other memory and another panel: it is refused, or called one that contributors adapted
install   installer.img is started, Android gets 32 GB, macOS is installed
          (the tablet is switched off in the middle of the download, and goes on), with an account and a region other than the default ones
look      the storage and the boot partition it left are checked here; without --core not with the kernel's own code
asked     the boot partition it wrote is started, with macOS having asked for an update: start page, real Linux; it finds a newer installer,
          fetches it and updates macOS without another question
online    the same with the installer chosen by its key, and a newer version of macOS itself
restore   from the start page again; there Android gets everything back
install-single, look-single, restore-single   the same with 0 GB for Android: macOS has everything, and Android's partition comes back at the end
--memory and --panel are the virtual tablet's; other than 12 and csot it is one that contributors adapted, and INSTALLER needs a build for it.
The system is a small one; Apple's kernel, the payload and the boot image are the real ones, so this takes several minutes.
HOST_UI is the interface built for this computer (installer/ui/Makefile), which tells where a word is on a page."""
import argparse
import hashlib
import importlib.util
import json
import os
import random
import shutil
import struct
import subprocess
import sys
import threading
import time
import urllib.request
import uuid
import zlib
from http.server import ThreadingHTTPServer
from pathlib import Path

REPO = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(REPO / 'scripts'), str(REPO / 'installer/tablet')]
import bootimage  # noqa: E402
import disk  # noqa: E402
import payload  # noqa: E402
import seed  # noqa: E402
import seedcfg  # noqa: E402
import start_image  # noqa: E402
import system  # noqa: E402


def module(name):
    spec = importlib.util.spec_from_file_location(name.replace('-', '_'), REPO / f'scripts/{name}.py')
    found = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(found)
    return found


check, builder = module('check-installer'), module('build-installer')
expect = check.expect
PANEL, WIDTH, HEIGHT = 0xb8000000, 1800, 2880
KEY = bytes(range(32))
ACCOUNT = 'tester', 'Pass word 123!'
# Runs in place of setup.py: the same program, with the test's server allowed, its pages told to the outside, and a finger from there.
WRAPPER = r'''
import ctypes, fcntl, json, os, struct, sys, threading, time
sys.path[:0] = ['/opt/installer/installer/tablet', '/opt/installer/scripts']
line = open('/dev/ttyAMA0', 'r+b', buffering=0)
import tty; tty.setraw(line.fileno())
import hashlib
touch = hashlib.sha256(open('/usr/lib/firmware/novatek/liuqin/novatek_nt36532_m81_fw_csot.bin', 'rb').read()).hexdigest()
def say(kind, value): line.write((json.dumps({kind: value}, ensure_ascii=False) + '\n').encode())
def panel(name, width, height, kind):
    ui = os.open('/dev/uinput', os.O_WRONLY)
    for request, value in ((0x40045564, 1), (0x40045564, 3), (0x40045565, 330), (0x4004556e, kind), (0x40045567, 0x2f), (0x40045567, 0x35), (0x40045567, 0x36), (0x40045567, 0x39)):
        fcntl.ioctl(ui, request, value)
    for code, most in ((0x2f, 9), (0x35, width - 1), (0x36, height - 1), (0x39, 65535)):
        fcntl.ioctl(ui, 0x401c5504, struct.pack('<Hxxiiiiii', code, 0, 0, most, 0, 0, 0))
    fcntl.ioctl(ui, 0x405c5503, struct.pack('<HHHH80sI', 0x18, 1, 1, 1, name, 0))
    fcntl.ioctl(ui, 0x5501)
    return ui
cover = panel(b'trackpad', 1200, 700, 0)      # the keyboard cover's, which comes first and is not the screen
ui = panel(b'finger', WIDTH, HEIGHT, 1)       # a touch panel like the tablet's: portrait, 1800 x 2880
def event(*all_):
    os.write(ui, b''.join(struct.pack('<qqHHi', 0, 0, *one) for one in (*all_, (0, 0, 0))))
def finger():
    number = 0
    for text in line:
        got = json.loads(text)
        if 'tap' in got:
            number += 1
            x, y = got['tap']
            event((3, 0x2f, 0), (3, 0x39, number), (3, 0x35, x), (3, 0x36, y), (1, 330, 1))
            time.sleep(0.25)
            event((3, 0x39, -1), (1, 330, 0))
import apple, setup, net
_TEST_TYPES = {'用户名': 'ACCOUNT0', '密码': 'ACCOUNT1', '确认密码': 'ACCOUNT1'}
_ask = setup.Ui.ask
def _asked(self, page, **fields):
    if page == 'type' and fields.get('title') in _TEST_TYPES:
        self.show(page, **fields)
        time.sleep(0.2)
        return {'text': _TEST_TYPES[fields['title']]}
    return _ask(self, page, **fields)
setup.Ui.ask = _asked
apple.official = lambda url: url
if os.path.exists('/latest'):
    base = open('/latest').read().rstrip('/') + '/'
    for source in setup.RELEASES:
        source['latest'] = base + source['id'] + '/'
        source['release'] = source['latest'] + 'release'
archive = apple.Archive.__init__
apple.Archive.__init__ = lambda self, stream, total, key=None, workers=4: archive(self, stream, total, bytes(range(32)), workers)
net.reach = lambda: None
show = setup.Ui.show
def shown(self, page, **fields):
    show(self, page, **fields)
    say('page', dict(fields, page=page, status=self.status, touch=touch))
setup.Ui.show = shown
restart = setup.restart
def told(how=''):
    say('restart', how)
    time.sleep(1)
    restart(how)
setup.restart = told
def later():
    time.sleep(3)      # the interface looks for a touch panel once a second
    finger()
threading.Thread(target=later, daemon=True).start()
try:
    setup.main()
except BaseException as error:
    say('end', repr(error))
    raise
'''.replace('WIDTH', str(WIDTH)).replace('HEIGHT', str(HEIGHT))


def tree(work, line):
    """QEMU's own device tree with the tablet's panel."""
    raw = work / 'virt.dtb'
    subprocess.run(['qemu-system-aarch64', *MACHINE, '-machine', f'dumpdtb={raw}'], check=True, capture_output=True)
    text = subprocess.run(['dtc', '-q', '-I', 'dtb', '-O', 'dts', raw], check=True, capture_output=True, text=True).stdout
    start = text.index('chosen {')
    end = text.index('};', start)
    text = f'''{text[:start]}reserved-memory {{ #address-cells = <2>; #size-cells = <2>; ranges; panel@{PANEL:x} {{ reg = <0 {PANEL:#x} 0 0x2000000>; no-map; }}; }};
    {text[start:end]} bootargs = "{line}"; #address-cells = <2>; #size-cells = <2>; ranges;
      framebuffer@{PANEL:x} {{ compatible = "simple-framebuffer"; reg = <0 {PANEL:#x} 0 {WIDTH * HEIGHT * 4:#x}>; width = <{WIDTH}>; height = <{HEIGHT}>;
        stride = <{WIDTH * 4}>; format = "a8r8g8b8"; }};
    {text[end:]}'''
    out = work / 'tablet.dtb'
    subprocess.run(['dtc', '-q', '-I', 'dts', '-O', 'dtb', '-o', out], input=text, text=True, check=True)
    return out.read_bytes()


MACHINE = ['-machine', 'virt,gic-version=3', '-cpu', 'cortex-a76', '-smp', '4', '-m', '12G', '-display', 'none']
LINE = 'console=tty0 retain_initrd panic=5 vt.global_cursor_default=0 consoleblank=0'
PANELS = dict(csot=check.CSOT, tm=check.TIANMA)
SAID = ' androidboot.slot_suffix=_b androidboot.serialno=0123abcd '


def boot_disk(path, android):
    """The storage unit with the two boot partitions; b is the one in use."""
    entries = bytearray(32 * 128)
    size, at = start_image.PARTITION // 4096, 1024
    for index, name in enumerate(('boot_a', 'boot_b')):
        flags = 1 << 54 | 7 << 48 | (disk.ACTIVE if name == 'boot_b' else 0)
        disk.ENTRY.pack_into(entries, 128 * index, uuid.uuid4().bytes_le, uuid.uuid4().bytes_le, at, at + size - 1, flags, name.encode('utf-16-le'))
        at += size
    sectors, guid = at + 1024, uuid.uuid4().bytes_le
    with open(path, 'wb') as out:
        out.truncate(sectors * 4096)
        out.write(check.protective(sectors))
        for lba, other, table in ((1, sectors - 1, 2), (sectors - 1, 1, sectors - 2)):
            header = bytearray(4096)
            disk.HEADER.pack_into(header, 0, b'EFI PART', 0x10000, 92, 0, 0, lba, other, 6, sectors - 6, guid, table, 32, 128, zlib.crc32(entries))
            struct.pack_into('<I', header, 16, disk.header_crc(bytes(header), 92))
            out.seek(table * 4096)
            out.write(entries)
            out.seek(lba * 4096)
            out.write(header)
        out.seek((1024 + size) * 4096)
        out.write(android)


def android_image():
    """A boot image as the tablet's Android has one: a raw kernel, a ramdisk, and something behind them to the partition's end."""
    kernel = bytearray(os.urandom(5 << 20) + bytes(30 << 20))
    kernel[56:60] = b'ARM\x64'
    struct.pack_into('<Q', kernel, 16, 40 << 20)
    ramdisk = os.urandom(1 << 20)
    head = bytearray(4096)
    struct.pack_into('<8s4I', head, 0, b'ANDROID!', len(kernel), len(ramdisk), 0x1a0001b9, 1584)
    struct.pack_into('<I', head, 40, 4)
    struct.pack_into('<I', head, 1580, 4096)
    data = bytes(head) + kernel + ramdisk
    return data.ljust(start_image.PARTITION - 64, b'\0') + b'AVBf' + bytes(60)


class Tablet:
    """A running virtual tablet, seen by its pages and touched by its words."""

    def __init__(self, work, arguments, ui, font):
        self.work, self.page, self.done, self.pages, self.leaked = work, None, None, 0, False
        self.log = open(work / 'pages.log', 'a')
        self.where = subprocess.Popen([ui, '--headless', '--font', font], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True, bufsize=1)
        self.qemu = subprocess.Popen(['qemu-system-aarch64', *MACHINE, '-no-reboot', '-serial', 'stdio', '-monitor', f'unix:{work}/monitor,server,nowait',
                                      *arguments], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=open(work / 'qemu.log', 'a'))
        self.changed = threading.Condition()
        threading.Thread(target=self._read, daemon=True).start()

    def _read(self):
        for line in self.qemu.stdout:
            self.leaked |= ACCOUNT[1].encode() in line
            try:
                got = json.loads(line)
            except ValueError:
                continue
            with self.changed:
                if 'page' in got:
                    self.page, self.pages = got['page'], self.pages + 1
                    if got['page'].get('page') != 'work':
                        print(f'  {time.strftime("%X")} {got["page"]["title"]}', flush=True)
                    self.log.write(json.dumps(got['page'], ensure_ascii=False) + '\n')
                    self.log.flush()
                else:
                    self.done = got
                self.changed.notify_all()

    def wait(self, title, seconds=120):
        end = time.monotonic() + seconds
        with self.changed:
            while not (self.page and self.page['title'].startswith(title)):
                expect(not (self.page and self.page['title'] == '没有完成'), f'the installer stopped: {self.page and self.page.get("text")}')
                expect(self.qemu.poll() is None and self.done is None, f'the tablet stopped before the page "{title}": {self.done}')
                expect(self.changed.wait(max(0.1, end - time.monotonic())) or time.monotonic() < end, f'no page "{title}" after {seconds} s; there is {self.page}')
        return self.page

    def tap(self, word, render=True):
        """Touch the word: the finger is reported in the panel's own, upright frame."""
        time.sleep(1.5)
        page = json.dumps(self.page, ensure_ascii=False) + '\n' if render else ''
        self.where.stdin.write(page + json.dumps({'where': word}, ensure_ascii=False) + '\n')
        at = json.loads(self.where.stdout.readline())
        expect(at['x'] >= 0, f'"{word}" is not on the page {self.page["title"]}')
        x, y = panel_place(at['x'], at['y'])
        self.qemu.stdin.write((json.dumps({'tap': [x, y]}) + '\n').encode())
        self.qemu.stdin.flush()

    def picture(self, name):
        import socket
        time.sleep(1)
        out = self.work / 'panel.raw'
        with socket.socket(socket.AF_UNIX) as monitor:
            monitor.connect(f'{self.work}/monitor')
            monitor.sendall(f'pmemsave {PANEL:#x} {WIDTH * HEIGHT * 4} "{out}"\n'.encode())
            end = time.monotonic() + 20
            while (not out.exists() or out.stat().st_size < WIDTH * HEIGHT * 4) and time.monotonic() < end:
                time.sleep(0.2)
            time.sleep(0.3)
        try:
            from PIL import Image
        except ImportError:
            return
        Image.frombytes('RGB', (WIDTH, HEIGHT), out.read_bytes(), 'raw', 'BGRX').save(self.work / f'{name}.png')
        out.unlink()

    def end(self, how='', seconds=60):
        end = time.monotonic() + seconds
        while self.done is None and time.monotonic() < end:
            time.sleep(0.2)
        expect(self.done == {'restart': how}, f'the tablet did not restart: {self.done}')
        expect(not self.leaked, 'the password is in the log')
        self.qemu.wait(60)
        self.where.stdin.close()

    def stop(self):
        self.qemu.kill()
        self.where.kill()


def panel_place(x, y):
    """Where a point of the 2880 x 1800 picture is on the upright 1800 x 2880 panel; as macOS and the start page have it."""
    return WIDTH - 1 - y, x


def layer(files):
    """More first files, behind the installer's own: later ones replace earlier ones."""
    import tempfile
    with tempfile.TemporaryDirectory() as folder:
        for name, data in files.items():
            path = Path(folder, name)
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(data)
        return builder.packed(builder.cpio(Path(folder)), 3)


def plain_system(other=False):
    """What the three images of the small system hold; OTHER: a later version of it."""
    rng = random.Random(7)
    plains = {'OS': (b''.join(rng.randbytes(3000) + bytes(5192) for _ in range(9000)), 'aea'), 'SystemOS': (rng.randbytes(20 << 20), 'aea'),
              'App': (rng.randbytes(5 << 20) + bytes(1 << 20), 'deflate')}
    if other:
        plains['SystemOS'] = (rng.randbytes(20 << 20), 'aea')
    return plains


class Server(check.Apple):
    """Apple's place and GitHub's: the IPSW with dropped connections, and whole files."""
    files, slow = {}, 0

    def do_GET(self):
        name = self.path.rpartition('/')[2]
        if name not in self.files:
            time.sleep(self.slow)
            return super().do_GET()
        data, range_ = self.files[name], self.headers.get('Range')
        first = int(range_.removeprefix('bytes=').split('-')[0]) if range_ else 0
        self.send_response(206 if range_ else 200)
        self.send_header('Content-Length', str(len(data) - first))
        self.end_headers()
        # half of a large file at first, so that the rest has to be asked for
        self.wfile.write(data[first:first + len(data) // 2] if len(data) > 1 << 20 and not range_ else data[first:])

    def handle(self):
        try:
            super().handle()
        except (ConnectionError, BrokenPipeError):      # the tablet was switched off
            pass


def small_system(info, work, other=False):
    """The pack's description with a small system on this computer's server, and Apple's real kernel behind it."""
    kernel = work / 'kernelcache.im4p'
    source = info['kernelcache']
    if not kernel.exists() or kernel.stat().st_size != source['size']:
        request = urllib.request.Request(info['system']['url'], headers={'Range': f'bytes={source["start"]}-{source["start"] + source["size"] - 1}'})
        with urllib.request.urlopen(request, timeout=60) as reply:
            kernel.write_bytes(reply.read())
    system_, manifest, ipsw = check.pack_of('', plain_system(other), KEY)
    Server.image, Server.drops, Server.files = ipsw + kernel.read_bytes(), 5, {}
    server = ThreadingHTTPServer(('127.0.0.1', 0), Server)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    place = f'http://10.0.2.2:{server.server_port}/'
    system_['url'] = place + 'system.ipsw'
    info = dict(info, system=system_, kernelcache=dict(source, start=len(ipsw)), files=dict(info['files'], **{'manifest.bin': hashlib.sha256(manifest).hexdigest()}))
    return info, manifest, place


def with_wrapper(archive, more):
    """The test's files behind the first files of an installer: the wrapper, and MORE."""
    name = 'opt/installer/installer/tablet/setup.py'
    plain = subprocess.run(['zstd', '-dcq'], input=archive, capture_output=True, check=True).stdout
    ours = plain_file(plain, name).replace(b"if __name__ == '__main__':\n    main()", b"if __name__ == '__main__':\n    exec(open('/wrapper.py').read())")
    return archive + layer({name: ours, 'wrapper.py': WRAPPER.replace('ACCOUNT0', ACCOUNT[0]).replace('ACCOUNT1', ACCOUNT[1]).encode(), **more})


def disks(work):
    out = []
    for name in ('ufs.img', 'boot-unit.img'):
        out += ['-drive', f'file={work / name},if=none,id={name[:3]},format=raw,cache=unsafe,discard=unmap',
                '-device', f'virtio-blk-pci,drive={name[:3]},logical_block_size=4096,physical_block_size=4096']
    return [*out, '-netdev', 'user,id=net', '-device', 'virtio-net-pci,netdev=net']


def enter_settings(args, tablet):
    """The pages for the language, the region and the account: ACCOUNT, or the default ones. WRAPPER types what they ask for."""
    tablet.wait('语言和地区')
    tablet.picture('2-region')
    tablet.tap('中国大陆（简体中文）' if args.default_account else '美国（英语）')
    tablet.wait('macOS 管理员')
    tablet.picture('2-account')
    tablet.tap('使用默认账户' if args.default_account else '自己设置用户名和密码')


def in_the_download(tablet, work, percent):
    """Wait until more than PERCENT is fetched and the installer has noted a first piece as written, from which it can go on."""
    while True:
        expect(tablet.page.get('step', 0) < 2, 'the download was over too soon to stop in it')
        if tablet.page.get('step') == 1 and tablet.page['percent'] > percent:
            with open(work / 'ufs.img', 'rb') as storage:
                storage.seek(disk.Storage(work / 'ufs.img').macos.first * 4096 + system.STATE)
                if any(storage.read(8)):
                    return
        time.sleep(0.1)


def prepare(args, work, blocks=61731840):
    """A tablet from the factory and installer.img with the test's files in it."""
    image = args.installer.read_bytes()
    _, kernel, initrd, _, _ = start_image.boot_parts(image)
    pack = work / 'pack'
    shutil.rmtree(pack, ignore_errors=True)
    pack.mkdir()
    builder.unpack_cpio(subprocess.run(['zstd', '-dcq'], input=initrd, capture_output=True, check=True).stdout, pack, lambda name: name.startswith('pack/'))
    info, manifest, place = small_system(json.loads((pack / 'pack/pack.json').read_text()), work)
    (work / 'kernel').write_bytes(start_image.gunzip(kernel)[0])
    (work / 'initrd').write_bytes(with_wrapper(initrd, {'pack/pack.json': json.dumps(info).encode(), 'pack/manifest.bin': manifest, 'latest': place.encode()}))
    android = android_image()
    (work / 'android.img').write_bytes(android)
    check.factory(work / 'ufs.img', blocks)
    with open(work / 'ufs.img', 'r+b') as storage:   # Android's data, which must be gone afterwards
        table = disk.Table(work / 'ufs.img')
        for name in ('userdata', 'metadata'):
            storage.seek(table.part(name).first * 4096)
            storage.write(b'\x5a' * 8192)
    boot_disk(work / 'boot-unit.img', android)
    first = disk.Table(work / 'ufs.img').entries
    (work / 'factory.gpt').write_bytes(first)
    return info, android, ['-kernel', str(work / 'kernel'), '-initrd', str(work / 'initrd'), '-dtb', str(work / 'tablet.dtb'), *disks(work)]


def fits(args, work):
    """Which tablets the installer goes on with. Nothing may be written on any of them."""
    touch = {name: hashlib.sha256((REPO / f'firmware/novatek/novatek_nt36532_m81_fw_{name}.bin').read_bytes()).hexdigest() for name in bootimage.TOUCH_NAMES}
    own = MACHINE[:]
    for number, (memory, blocks, panel) in enumerate(((8, 30491648, check.TIANMA), (12, 124000000, check.TIANMA), (12, 61731840, 'm99_00_00_00'))):
        info, android, arguments = prepare(args, work, blocks)
        there = memory in bootimage.models_of(info)['memory'] and panel in (check.CSOT, check.TIANMA)
        MACHINE[:] = [f'{memory}G' if word == own[own.index('-m') + 1] else word for word in own]
        (work / 'tablet.dtb').write_bytes(tree(work, LINE + SAID + check.PANEL.format(panel)))
        before = disk.Table(work / 'ufs.img').entries
        tablet = Tablet(work, arguments, args.ui, args.font)
        try:
            page = tablet.wait('你想做什么' if there else '没有适合这台平板的版本', 240)
            expect(page['touch'] == touch['tm' if panel == check.TIANMA else 'csot'], "Linux has the other panel's touch firmware")
            tablet.picture(f'0-fits-{number}')
            if there:
                expect('社区适配' in page['note'], page['note'])
                tablet.tap('安装 macOS')
                tablet.wait('社区适配的版本')
                tablet.picture(f'0-fits-{number}-community')
                tablet.tap('我知道了，继续')
                tablet.wait('给安卓留多少空间')
            else:
                expect([item['id'] for item in page['items']] == ['power'], f'the choices are {page["items"]}')
        finally:
            tablet.stop()
        expect(disk.Table(work / 'ufs.img').entries == before and android in (work / 'boot-unit.img').read_bytes(), 'something was written')
        MACHINE[:] = own
        print(f'PASS: {memory} GB, {blocks * 4096 // 10 ** 9} GB, {panel}: {"adapted by contributors" if there else "refused"}')


def community(args, tablet):
    """The page before everything else on a tablet that the project itself does not have."""
    if (args.memory, args.panel) != (12, 'csot'):
        tablet.wait('社区适配的版本')
        tablet.tap('我知道了，继续')


def install(args, work, single=False):
    _, android, arguments = prepare(args, work)
    Server.slow = 1      # there must be time to switch the tablet off in the middle
    (work / 'tablet.dtb').write_bytes(tree(work, LINE + SAID + check.PANEL.format(PANELS[args.panel])))
    tablet = Tablet(work, arguments, args.ui, args.font)
    try:
        tablet.wait('你想做什么', 240)
        tablet.picture('1-home')
        tablet.tap('安装 macOS')
        community(args, tablet)
        tablet.wait('给安卓留多少空间')
        tablet.tap('0 GB' if single else '32 GB')
        time.sleep(1)
        tablet.picture('2-share')
        tablet.tap('下一步')
        enter_settings(args, tablet)
        tablet.wait('最后确认')
        tablet.picture('3-confirm')
        tablet.tap('清空并安装')
        tablet.wait('正在安装 macOS')
        in_the_download(tablet, work, 20)
        tablet.picture('4-work')
        tablet.tap('停下')
        page = tablet.wait('你想做什么', 60)
        expect(page['items'][0]['id'] == 'continue', f'after the download was stopped the choices are {page["items"]}')
        tablet.tap('继续安装')
        community(args, tablet)
        enter_settings(args, tablet)
        tablet.wait('正在安装 macOS')
        in_the_download(tablet, work, 30)
    finally:
        tablet.stop()
    print('  (switched off in the middle of the download)')
    Server.slow = 0
    boot = (work / 'boot-unit.img').read_bytes()
    expect(android in boot, 'the boot partition was written before everything else was done')
    tablet = Tablet(work, arguments, args.ui, args.font)
    try:
        page = tablet.wait('你想做什么', 240)
        expect(page['items'][0]['id'] == 'continue', f'the choices are {page["items"]}')
        tablet.picture('5-continue')
        tablet.tap('继续安装')
        community(args, tablet)
        enter_settings(args, tablet)
        tablet.wait('装好了', 1500)
        tablet.picture('6-done')
        tablet.tap('重新启动')
        tablet.end()
    finally:
        tablet.stop()
    print('PASS: the installer went through all its pages, and went on after it was switched off')


def look(args, work, other=False, single=False):
    """What the installation, or the update to the OTHER version, left on the storage, read here."""
    pack, android, plains = work / 'pack', (work / 'android.img').read_bytes(), plain_system(other)
    info = {'system': check.pack_of('', plains, KEY)[0]}
    storage = disk.Storage(work / 'ufs.img')
    if single:
        expect(storage.tail == ['macos'] and storage.userdata is None and storage.macos.last == storage.table.last_usable and
               storage.macos.first % disk.ALIGN == 0, 'the single-system partition layout is wrong')
    else:
        expect(0 <= storage.userdata.bytes - (32 << 30) < disk.ALIGN * 4096 and storage.tail == ['userdata', 'macos'], 'the partitions are not as chosen')
    with open(work / 'ufs.img', 'rb') as file:
        for name in (('metadata',) if single else ('userdata', 'metadata')):
            file.seek(storage.table.part(name).first * 4096)
            expect(not any(file.read(8192)), f"Android's old {name} is still there")
        for window in info['system']['windows']:
            file.seek(storage.macos.first * 4096 + window['offset'])
            expect(file.read(window['size']) == plains[window['name']][0], f'{window["name"]} differs')
    blob, size, _ = seed.for_size(pack / 'pack/seed', system.largest_seed(storage.macos.bytes, info['system']['image_bytes']))
    table = disk.Table(work / 'boot-unit.img')
    with open(work / 'boot-unit.img', 'rb') as file:
        file.seek(table.part('boot_a').first * 4096)
        expect(not any(file.read(1 << 20)), 'the other boot partition was written')
        file.seek(table.part('boot_b').first * 4096)
        image = file.read(start_image.PARTITION)
    present = bootimage.Present(image)
    if single:
        expect(present.android is None and not start_image.read(image).get('android'), 'the single-system boot image still has Android')
    else:
        expect(start_image.android_boot(image) == android, "Android's boot image cannot be given back")
    got, number = present.volume()
    got_size, got_pages = seed.pages_of(got)
    expect(got_size == size, 'the boot image has a seed for another data size')
    identity = seed.identity(got_size, got_pages)
    if args.core:
        said = check.reader(work, args.core)(work / 'ufs.img', got_size, identity)
        expect(said == f'first={storage.macos.first} manifest=0 windows=3 objects=3 room=1 store=ready present=0', f'the kernel reads the storage as: {said}')
    else:
        print("  (not read with the kernel's own code: no --core)")
    # The account in the data volume.
    held = b''.join(got_pages[number] for number in sorted(got_pages))
    expect((got == blob) == (args.default_account and b'zh-Hans-CN' in blob), 'only the default settings leave the data volume as it is, where it has a language')
    user, password, language = (seedcfg.DEFAULT_USER, seedcfg.DEFAULT_PASSWORD, b'zh-Hans-CN') if args.default_account else (*ACCOUNT, b'en-US')
    for what in (seedcfg.kcpassword(password), b'/Users/' + user.encode(), language):
        expect(what in held, f'{what!r} is not in the data volume')
    seed.unpack(got, work / 'data.raw')      # for a look with another program
    expect(number == bootimage.new_number('0123abcd'), 'the boot image has another device number')
    volume = payload.Fat(payload.decode(payload.split(present.macos)[1]))
    touch = list(PANELS).index(args.panel)
    expect(present.touch() == touch, "macOS has the other panel's touch firmware")
    build = bootimage.Pack(pack / 'pack')
    build.choose(args.memory)
    expect(payload.split(present.macos)[0][24:] == build.part('front.bin')[24:], 'the firmware is not the one for this memory')
    parts = start_image.read(image)
    firmwares = [(REPO / f'firmware/novatek/novatek_nt36532_m81_fw_{name}.bin').read_bytes() for name in bootimage.TOUCH_NAMES]
    expect([start_image.gunzip(start_image.boot_parts(image)[1])[0].count(firmware) for firmware in firmwares] == [int(index == touch) for index in range(2)],
           "the start page has the other panel's touch firmware")
    expect([parts['dtb'].count(bootimage.TOUCH.format(name).encode() + b'\0') for name in bootimage.TOUCH_NAMES] == [int(index == touch) for index in range(2)],
           "the installer of the start page has the other panel's touch firmware")
    print(f'PASS: {"updated" if other else "installed"}; {len(image.rstrip(bytes(1)))} of {start_image.PARTITION} bytes of the boot partition used, data disk {size >> 30} GiB, '
          f'kernel {hashlib.sha256(volume.read("EFI/UniXNU/Payloads/kernel.macho")).hexdigest()[:16]}, version {present.about["version"]}')


def plain_file(archive, wanted):
    import tempfile
    with tempfile.TemporaryDirectory() as folder:
        builder.unpack_cpio(archive, Path(folder), lambda name: name == wanted)
        return (Path(folder) / wanted).read_bytes()


def from_start_page(args, work, more, asked=False, line=''):
    """The tablet with its written boot image, at the start page, where the installer was chosen, or ASKED for by macOS before. LINE is the
    bootloader's."""
    table = disk.Table(work / 'boot-unit.img')
    with open(work / 'boot-unit.img', 'rb') as file:
        file.seek(table.part('boot_b').first * 4096)
        parts = start_image.read(file.read(start_image.PARTITION))
    stages = module('check-start-stage')
    subprocess.run([REPO / 'scripts/build-start-stage.sh', work / 'stage.bin', *stages.FLAGS,
                    *(['-DSTART_TEST_CELLS=3,0xfc', '-DSTART_TEST_STUCK=0'] if asked else ['-DSTART_TEST_CHOICE=2'])], check=True)
    # QEMU's device tree and the test's own layer; everything else is what the installer wrote.
    parts['cmdline'] = LINE
    parts['dtb'] = start_image.tree_with_room(tree(work, LINE))
    parts['initrd'] = with_wrapper(parts['initrd'], more)
    page = bytearray(4096)
    struct.pack_into('<8s4I', page, 0, b'ANDROID!', 0, 0, 0, 1584)
    struct.pack_into('<I', page, 40, 4)
    image = start_image.make((work / 'stage.bin').read_bytes(), (parts['macos'], b'', bytes(page)), None, parts, parts.get('about'), level=1)
    (work / 'staged').write_bytes(start_image.gunzip(start_image.boot_parts(image)[1])[0])
    given = work / 'given.dts'
    config = 'androidboot.slot_suffix = "_b"\nandroidboot.serialno = "0123abcd"\n'.encode()
    ramdisk = b'ANDROIDRD' + bytes(4096) + config + struct.pack('<II', len(config), sum(config)) + b'#BOOTCONFIG\n'
    (work / 'given.rd').write_bytes(ramdisk)
    given.write_text(stages.TREE.format(line=line, end=0xb6000000 + len(ramdisk)).replace('<0 0x80000000 0 0x60000000>', f'<0 0x40000000 {args.memory // 4} 0x00000000>'))
    subprocess.run(['dtc', '-q', '-I', 'dts', '-O', 'dtb', given, '-o', work / 'given.dtb'], check=True)
    (work / 'loader.S').write_text(stages.LOADER % 0xa8000000)
    subprocess.run(['clang', '--target=aarch64-none-elf', '-c', 'loader.S', '-o', 'loader.o'], cwd=work, check=True)
    subprocess.run(['ld.lld', '-Ttext=0x40200000', 'loader.o', '-o', 'loader.elf'], cwd=work, check=True)
    files = [('staged', 0xa8000000), ('given.rd', 0xb6000000), ('given.dtb', 0xb7c00000)]
    for i, window in enumerate(stages.arbiter(0, 1)):
        if window is None:
            continue
        (work / f'spmi{i}').write_bytes(window)
        files.append((f'spmi{i}', stages.MODEL + i * 0x100000))
    arguments = ['-kernel', str(work / 'loader.elf')]
    for name, at in files:
        arguments += ['-device', f'loader,file={work / name},addr={at:#x},force-raw=on']
    return Tablet(work, [*arguments, *disks(work)], args.ui, args.font)


def asked(args, work):
    online(args, work, other=False)


def online(args, work, other=True):
    """The start page's installer finds a newer one on the internet, goes on inside it, and updates macOS; the user's data stay."""
    version = '9.9.10' if other else '9.9.9'
    storage = disk.Storage(work / 'ufs.img')
    size = seed.for_size(work / 'pack/pack/seed', system.largest_seed(storage.macos.bytes, check.pack_of('', plain_system(), KEY)[0]['image_bytes']))[1]
    pages = size // 4096      # the store: header, one bit for each page, the pages; the user's files are somewhere in the pages
    first = storage.macos.last + 1 - system.RESERVE // 4096 - pages
    marks = {first + at: os.urandom(4096) for at in (0, 1, pages // 3, pages - 1)}
    with open(work / 'ufs.img', 'r+b') as file:
        for at, data in marks.items():
            file.seek(at * 4096)
            file.write(data)
    image = args.installer.read_bytes()
    page, kernel, initrd, dtb, _ = start_image.boot_parts(image)
    info, manifest, place = small_system(dict(json.loads((work / 'pack/pack/pack.json').read_text()), version=version), work, other=other)
    both = with_wrapper(initrd, {'pack/pack.json': json.dumps(info).encode(), 'pack/manifest.bin': manifest, 'latest': place.encode()})
    head = bytearray(page)
    struct.pack_into('<I', head, 16, len(both))
    newer = b''.join(part + bytes(-len(part) % 4096) for part in (bytes(head), kernel, both, dtb))
    # GitHub's interface; once it only says that it was asked too often, and the website has to do.
    release = dict(message='rate limit') if other else dict(assets=[dict(name=n, url=place + n) for n in ('installer.img', 'installer.json')])
    Server.files = {'release': json.dumps(release).encode(), 'installer.img': newer, 'installer.json': json.dumps(dict(version=version, size=len(newer), sha256=hashlib.sha256(newer).hexdigest(), changes='测试',
                                                                                                                        models=bootimage.models_of(info))).encode()}
    tablet = from_start_page(args, work, {'latest': place.encode()}, not other, ' ' + check.PANEL.format(PANELS[args.panel]))
    try:
        if other:
            tablet.wait('你想做什么', 240)
            tablet.tap('检查更新')
        tablet.wait('选择要更新的版本', 240)
        tablet.tap(f'我们的版本 {version}')
        tablet.wait(f'有新版本 {version}', 240)
        expect(other or tablet.pages < 5, 'the first page was shown although macOS had asked for the update')
        tablet.picture('7-newer')
        tablet.tap('下载并更新')
        if other:
            page = tablet.wait('你想做什么', 300)
            expect(page['items'][0]['id'] == 'update', f'the choices are {page["items"]}')
            tablet.picture('8-update')
            tablet.tap('更新 macOS')
        community(args, tablet)
        tablet.wait('更新好了', 1500)
        tablet.tap('重新启动')
        tablet.end()
    finally:
        tablet.stop()
    with open(work / 'ufs.img', 'rb') as file:
        for at, data in marks.items():
            file.seek(at * 4096)
            expect(file.read(4096) == data, "the user's data changed")
    print(f'PASS: {version} was found, downloaded and run, and macOS updated around the data' + ('' if other else ', after one tap'))
    look(args, work, other)


def restore(args, work):
    """The start page of the written boot image, with the installer chosen, then Android gets everything back. The bootloader does not name the
    panel here: the installer goes by what macOS has."""
    tablet = from_start_page(args, work, {})
    try:
        page = tablet.wait('你想做什么', 240)
        expect([item['id'] for item in page['items']] == ['online', 'android', 'power'], f'the choices are {page["items"]}')
        expect({'csot': '华星屏', 'tm': '天马屏'}[args.panel] in page['note'], page['note'])
        tablet.picture('9-from-the-start-page')
        tablet.tap('恢复安卓')
        tablet.wait('最后确认')
        tablet.tap('清空并恢复安卓')
        tablet.wait('安卓恢复好了', 300)
        tablet.tap('重新启动')
        tablet.end()
    finally:
        tablet.stop()
    storage = disk.Storage(work / 'ufs.img')
    expect(storage.table.entries == (work / 'factory.gpt').read_bytes(), 'the partition table is not the first one again')
    with open(work / 'boot-unit.img', 'rb') as file:
        file.seek(disk.Table(work / 'boot-unit.img').part('boot_b').first * 4096)
        expect(file.read(start_image.PARTITION) == (work / 'android.img').read_bytes(), "Android's boot partition is not the first one again")
    print("PASS: the boot image's own installer started from the start page and gave Android everything back")


def restore_single(args, work):
    """Where macOS has everything there is no Android to start: its partition comes back as it was, the boot partition stays, and Fastboot is next."""
    before = (work / 'boot-unit.img').read_bytes()
    tablet = from_start_page(args, work, {})
    try:
        page = tablet.wait('你想做什么', 240)
        expect([item['title'] for item in page['items']] == ['检查更新', '把空间还给安卓', '重新启动或关机'], f'the choices are {page["items"]}')
        tablet.picture('9-single')
        tablet.tap('把空间还给安卓')
        tablet.wait('最后确认')
        tablet.picture('9-single-confirm')
        tablet.tap('清空并把空间还给安卓')
        tablet.wait('空间还给安卓了', 300)
        tablet.tap('进入 Fastboot')
        tablet.end('bootloader')
    finally:
        tablet.stop()
    storage = disk.Storage(work / 'ufs.img')
    expect(storage.table.entries == (work / 'factory.gpt').read_bytes(), 'the partition table is not the first one again')
    expect((work / 'boot-unit.img').read_bytes() == before, 'the boot partition was written')
    print("PASS: a tablet with macOS alone got Android's partition back as it was")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('installer', type=Path)
    parser.add_argument('--ui', type=Path, required=True)
    parser.add_argument('--font', type=Path, required=True)
    parser.add_argument('--core', type=Path)
    parser.add_argument('--memory', type=int, choices=(8, 12), default=12)
    parser.add_argument('--panel', choices=PANELS, default='csot')
    parser.add_argument('--default-account', action='store_true', help='install with admin, Chinese and China')
    parser.add_argument('--work', type=Path, default=REPO / 'build/installer-vm')
    parser.add_argument('steps', nargs='*', default=['fits', 'install', 'look', 'asked', 'online', 'restore'])
    args = parser.parse_args()
    args.work.mkdir(parents=True, exist_ok=True)
    MACHINE[MACHINE.index('-m') + 1] = f'{args.memory}G'
    for step in args.steps:
        print(step + ':', flush=True)
        if step in ('install', 'install-single'):
            install(args, args.work.resolve(), single=step == 'install-single')
        elif step in ('look', 'look-single'):
            look(args, args.work.resolve(), single=step == 'look-single')
        else:
            {'fits': fits, 'asked': asked, 'online': online, 'restore': restore, 'restore-single': restore_single}[step](args, args.work.resolve())


if __name__ == '__main__':
    main()
