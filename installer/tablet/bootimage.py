# SPDX-License-Identifier: BSD-2-Clause-Patent
"""The boot image of this tablet: the start page, macOS with this tablet's number and data seed, Android's own kernel, and this installer.

PACK is the folder scripts/make-installer-pack.py wrote. It has no Apple file as such: the payload is the difference to Apple's own kernel,
which is read from Apple's server like the system is. Beside the build it was made from it can hold those for other sizes of memory, each as
the difference to the first (scripts/make-installer-pack.py --add-to)."""
import hashlib
import json
import os
import re
import secrets
import struct
import subprocess
import tempfile
import zlib
from pathlib import Path

import apple
import payload
import start_image
from disk import Refused, need

BOOT_BYTES = start_image.PARTITION
NONE = 2      # the placeholder for the device number in the pack
TOUCH = 'novatek/liuqin/novatek_nt36532_m81_fw_{}.bin'      # the touch firmware's file for Linux, by touch-fw=
TOUCH_NAMES = ('csot', 'tm')


class Pack:
    def __init__(self, folder):
        self.folder = Path(folder)
        self.info = json.loads((self.folder / 'pack.json').read_text())
        self.version, self.system, self.seeds = self.info['version'], self.info['system'], self.folder / 'seed'
        self.memory = self.info['memory']      # GB; choose() takes another build
        self.models = models_of(self.info)

    def choose(self, memory):
        need(memory in self.models['memory'], f'the installer has no build for {memory} GB of memory')
        self.memory = memory

    def part(self, name):
        """A file of the build for the chosen memory."""
        return self.file(name if self.memory == self.info['memory'] else f'memory-{self.memory}/{name}')

    def file(self, name):
        data = (self.folder / name).read_bytes()
        need(hashlib.sha256(data).hexdigest() == self.info['files'][name], f'the installer is damaged: {name}')
        return data

    def ready(self):
        """Everything is there and as it was built; asked before anything is written."""
        build = {'front.bin', 'tail.dtb', 'page.bin', 'payload.zst'}
        wanted = {'start.bin', 'manifest.bin', 'linux.gz', 'installer.dtb', 'touch-0.bin', 'touch-1.bin'} | build
        for memory in self.info.get('variants', {}):
            wanted |= {f'memory-{memory}/{name}' for name in build}
        need(wanted <= self.info['files'].keys(), 'the installer is not complete')
        for name in self.info['files']:
            self.file(name)

    def manifest(self):
        return self.file('manifest.bin')

    def volume(self, fetch, folder):
        """The payload's volume, from Apple's kernel and what the pack knows to change in it."""
        source = self.info['kernelcache']
        packed = fetch(source['start'], source['size'])
        member = zlib.decompress(packed, -15) if source['method'] == 8 else packed
        kernel = apple.kernelcache(member, source['plain'])
        need(hashlib.sha256(kernel).hexdigest() == source['sha256'], "Apple's kernel is not the expected one")
        base, change, out = (Path(folder, name) for name in ('kernel', 'change.zst', 'volume'))
        volume, steps = kernel, [(self.file('payload.zst'), self.info['payload_sha256'])]
        if self.memory != self.info['memory']:
            steps.append((self.part('payload.zst'), self.info['variants'][str(self.memory)]['payload_sha256']))
        for difference, digest in steps:
            base.write_bytes(volume)
            change.write_bytes(difference)
            subprocess.run(['zstd', '-d', '-q', '-f', '--long=31', f'--patch-from={base}', change, '-o', out], check=True, capture_output=True)
            volume = out.read_bytes()
            for path in (base, change, out):
                path.unlink()
            need(hashlib.sha256(volume).hexdigest() == digest, 'the payload is not the expected one')
        return volume


def models_of(info):
    """The tablets a pack is for, as model.Model.lacks() takes them."""
    return dict(memory=[info['memory'], *sorted(map(int, info.get('variants', {})))], touch=list(range(len(TOUCH_NAMES))))


def touch_argument(volume, touch):
    """The payload's volume with the kernel's arguments for this panel."""
    found = set(re.findall(rb'touch-fw=(\d)', volume))
    need(len(found) == 1, 'the payload does not say which touch firmware it takes')
    return re.sub(rb'touch-fw=\d', b'touch-fw=%d' % touch, volume)


def touch_stage(stage, firmwares, touch):
    """The start page with this panel's touch firmware; all of them have one size."""
    need(len(set(map(len, firmwares))) == 1, 'the touch firmwares differ in size')
    found = [firmware for firmware in firmwares if stage.count(firmware) == 1]
    need(len(found) == 1, 'the start page has no touch firmware that is known')
    return stage.replace(found[0], firmwares[touch])


def touch_tree(tree, touch):
    """Linux's device tree, which names the file of the touch firmware."""
    names = [TOUCH.format(name).encode() + b'\0' for name in TOUCH_NAMES]
    found = [name for name in names if tree.count(name) == 1]
    need(len(found) == 1, "the installer's device tree names no touch firmware that is known")
    old, new = found[0], names[touch]
    at, room = tree.index(old), -(-len(old) // 4) * 4
    need(struct.unpack_from('>II', tree, at - 12) == (3, len(old)) and len(new) <= room and -(-len(new) // 4) * 4 == room,
         "the installer's device tree is not the expected one")
    return tree[:at - 8] + struct.pack('>I', len(new)) + tree[at - 4:at] + new.ljust(room, b'\0') + tree[at + room:]


def environment(pack, initrd, touch):
    """This installer's own kernel, device tree and first files, for the start page's third choice."""
    info = pack.info['environment']
    first = initrd[:info['initrd']]
    need(hashlib.sha256(first).hexdigest() == info['initrd_sha256'], "the installer's own files are not as they were built")
    linux = pack.file('linux.gz')
    return dict(linux=linux, linuxImage=info['image'], initrd=first, dtb=touch_tree(pack.file('installer.dtb'), touch), cmdline=info['cmdline'])


def new_number(serial=None):
    """A device number for macOS: always the same for one tablet, so that a new installation is no new device for Apple."""
    raw = hashlib.sha256(b'liuqin macOS device number\0' + serial.encode()).digest()[:6] if serial else secrets.token_bytes(6)
    return int.from_bytes(raw, 'big') | 1 << 40


class Present:
    """What the boot partition holds now."""

    def __init__(self, image):
        self.parts = start_image.read(image)
        self.android, self.macos = None, None
        try:
            if self.parts:
                self.macos = self.parts['macos']
                if 'keep' in self.parts:
                    self.android = {name: self.parts[name] for name in ('android', 'ramdisk', 'page', 'keep')}
            else:
                kernel = start_image.boot_parts(image)[1]
                raw = start_image.unpacked_kernel(kernel)
                if raw.find(payload.MAGIC, 0x100000) > 0:
                    self.macos = raw         # an image that only starts macOS, as they were before the installer
                else:
                    self.android = start_image.android_parts(image)
        except (start_image.Bad, Refused) as error:
            print('the boot partition:', error, flush=True)

    @property
    def about(self):
        return (self.parts or {}).get('about') or {}

    def volume(self):
        """What the macOS in this boot partition uses: (its data seed, its device number)."""
        fat = payload.Fat(payload.decode(payload.split(self.macos)[1]))
        return fat.read(payload.SEED), payload.number_of(fat.read(payload.TREE))

    def touch(self):
        """The touch firmware the macOS in this boot partition takes, or None."""
        found = set(re.findall(rb'touch-fw=(\d)', payload.decode(payload.split(self.macos)[1])))
        return int(found.pop()) if len(found) == 1 else None


def build(pack, volume, seed, number, android, installer, touch, report=lambda done, total: None, charger_only=False):
    """The boot image as bytes. TOUCH: the number of this panel's touch firmware.
    CHARGER_ONLY: ANDROID is kept only for the charging screen, not shown in the start menu."""
    fat = payload.Fat(touch_argument(volume, touch))
    fat.write(payload.SEED, seed)
    fat.write(payload.TREE, payload.with_number(fat.read(payload.TREE), number))
    raw = payload.join(pack.part('front.bin'), payload.encode(fat.v, report))
    about = dict(version=pack.version, system=pack.info['name'], manifest=pack.system['manifest_sha256'])
    if charger_only and android:
        about['charger_only'] = True
    stage = touch_stage(pack.file('start.bin'), [pack.file(f'touch-{index}.bin') for index in range(len(TOUCH_NAMES))], touch)
    return start_image.make(stage, (raw, pack.part('tail.dtb'), pack.part('page.bin')), android, installer, about, level=6)


def write(device, image):
    """Write the boot partition and read it back; the old content returns if that fails."""
    need(len(image) <= BOOT_BYTES, 'the boot image is too large')
    fd = os.open(device, os.O_RDWR)
    try:
        need(os.lseek(fd, 0, os.SEEK_END) == BOOT_BYTES, 'the boot partition has another size than on a Xiaomi Pad 6 Pro')
        from system import read_all, write_all
        old = read_all(fd, BOOT_BYTES, 0)

        def put(data):
            data = data.ljust(BOOT_BYTES, b'\0')
            write_all(fd, data, 0)
            os.fsync(fd)
            os.posix_fadvise(fd, 0, 0, os.POSIX_FADV_DONTNEED)
            need(read_all(fd, BOOT_BYTES, 0) == data, 'the boot partition does not read back as it was written')
        try:
            put(image)
        except Exception:
            put(old)
            raise
    finally:
        os.close(fd)


def scratch():
    return tempfile.TemporaryDirectory(dir='/run' if os.access('/run', os.W_OK) else None, prefix='installer-')
