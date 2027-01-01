#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Runs the start stage (firmware/StartStage) in QEMU, from the image scripts/start_image.py puts together to the first instructions of
whatever it starts. The memory, the panel and the addresses are the tablet's; the key hardware is a model of the arbiter in memory, and
the touch controller one behind its four pins (firmware/StartStage/Test/TouchModel.h).

It needs clang, ld.lld, llvm-objcopy, dtc and qemu-system-aarch64."""
import gzip
import shutil
import struct
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'scripts'))
import start_image  # noqa: E402

MODEL = 0x90000000   # the arbiter's windows and the pins, 1 MiB apart
FLAGS = [f'-DSPMI_CORE={MODEL:#x}ull', f'-DSPMI_CNFG={MODEL + 0x100000:#x}ull', f'-DSPMI_OBSRVR={MODEL + 0x200000:#x}ull',
         f'-DSPMI_CHNLS={MODEL + 0x300000:#x}ull', f'-DTLMM_BASE={MODEL + 0x400000:#x}ull',
         '-DSPMI_DEVICE=1']

# A "system": says its name, the exception level, whether the translation is off, where it runs, and what the device tree says.
SYSTEM = r"""
#include <stdint.h>
__asm__(".section .head,\"ax\"\n b 1f\n .long 0\n .quad 0\n .quad " STRING(NEEDS) "\n .quad 10,0,0,0\n .ascii \"ARM\\x64\"\n .long 0\n"
        "1: adrp x9, stack_end\n add sp, x9, :lo12:stack_end\n adrp x1, _start\n bl go\n .globl _start\n .set _start, .head\n"
        ".section .bss\n .balign 16\n .space 65536\nstack_end:\n");
static void say(const char *s) {while (*s) *(volatile uint32_t *)0x09000000 = *s++;}
static void hex(uint64_t v) {char t[17]; for (int i = 0; i < 16; ++i) t[i] = "0123456789abcdef"[v >> (60 - 4 * i) & 15]; t[16] = 0; const char *p = t; while (*p == '0' && p[1]) ++p; say(p);}
static uint32_t be(const uint8_t *p) {return p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3];}
static const uint8_t filler[3 << 20] = {1, 2, 3};
void go(const uint8_t *tree, uint64_t base) {
  uint64_t level, control, sum = 0;
  __asm__("mrs %0, CurrentEL\n mrs %1, sctlr_el1" : "=r"(level), "=r"(control));
  for (unsigned i = 0; i < sizeof filler; i += 4096) sum += filler[i];
  say("\n@ " NAME " el "); hex(level >> 2); say(" caches "); hex(control & 0x5); say(" base "); hex(base); say(" sum "); hex(sum);
  say(" tree "); hex(be(tree)); say(" initrd ");
  const uint8_t *p = tree + be(tree + 8), *names = tree + be(tree + 12);
  uint64_t from = 0, to = 0;
  for (;;) {
    uint32_t token = be(p); p += 4;
    if (token == 1) {while (*p++) {} p = (const uint8_t *)((uintptr_t)(p + 3) & ~3ul);}
    else if (token == 3) {
      uint32_t n = be(p); const char *name = (const char *)names + be(p + 4); p += 8;
      if (name[0] == 'l' && name[6] == 'i' && name[13] == 's') from = n == 8 ? (uint64_t)be(p) << 32 | be(p + 4) : be(p);
      if (name[0] == 'l' && name[6] == 'i' && name[13] == 'e') to = n == 8 ? (uint64_t)be(p) << 32 | be(p + 4) : be(p);
      if (name[0] == 'b' && name[4] == 'a') {say(" line '"); say((const char *)p); say("' ");}
      if (name[0] == 'l' && name[7] == 'a') {say(name[15] == 'c' ? " config '" : " given '"); say((const char *)p); say("' ");}
      if (name[0] == 'r' && name[1] == 'e' && name[2] == 'g' && !name[3] && n >= 256) {say(" memory "); hex(be(p + 4)); say("+"); hex(be(p + 12)); say(" ");}
      p += (n + 3) & ~3u;
    } else if (token == 9) break;
  }
  say(PINS_AS_FOUND ? " pins as found " : " pins changed ");
  hex(to - from); say(":");
  if (to > from && from) for (const char *q = (const char *)from; q < (const char *)from + 9; ++q) {char t[2] = {*q, 0}; say(t);}
  say(" .\n");
  __asm__("mov x0, %0\n hvc #0" :: "r"(0x84000008ul));
  for (;;) {}
}
"""
PINS = [(0x1c4 + pin, pin & 1 and 2) for pin in range(4)]   # what the bootloader left in the touch bus's pins
LINK = 'ENTRY(_start) SECTIONS { . = 0; .head : {*(.head)} .text : {*(.text*)} .rodata : {*(.rodata*)} .data : {*(.data*)} .bss : {*(.bss*)} }'
# What the bootloader does: the kernel at 0xa8000000, its device tree in x0.
LOADER = '.globl _start\n_start: ldr x0, =0xb7c00000\n ldr x9, =%#x\n br x9\n'
TREE = """/dts-v1/;
/ {{ #address-cells = <2>; #size-cells = <2>;
  chosen {{ bootargs = "androidboot.slot_suffix=_b{line}"; linux,initrd-start = <0 0xb6000000>; linux,initrd-end = <0 {end:#x}>; }};
  memory {{ device_type = "memory"; reg = <0 0x80000000 0 0x60000000>; }};
}};
"""


def compile_system(work, name, needs):
    (work / f'{name}.c').write_text(f'#define NAME "{name}"\n#define S(x) #x\n#define STRING(x) S(x)\n#define NEEDS {needs}\n'
                                    '#define PINS_AS_FOUND (' + ' && '.join(f'*(volatile uint32_t *){MODEL + 0x400000 + (16 + pin) * 0x1000 + 4 * i:#x} == {word}'
                                                                            for pin, words in enumerate(PINS) for i, word in enumerate(words)) + ')\n' + SYSTEM)
    (work / 'link.ld').write_text(LINK)
    subprocess.run(['clang', '--target=aarch64-none-elf', '-Os', '-ffreestanding', '-mgeneral-regs-only', '-mstrict-align', '-fno-builtin',
                    '-c', f'{name}.c', '-o', f'{name}.o'], cwd=work, check=True)
    subprocess.run(['ld.lld', '-T', 'link.ld', f'{name}.o', '-o', f'{name}.elf'], cwd=work, check=True)
    subprocess.run(['llvm-objcopy', '-O', 'binary', f'{name}.elf', f'{name}.bin'], cwd=work, check=True)
    return (work / f'{name}.bin').read_bytes()


def boot_image(kernel, ramdisk=b'', version=4, dtb=b'', line=''):
    head = bytearray(4096)
    if version >= 3:
        struct.pack_into('<8s4I', head, 0, b'ANDROID!', len(kernel), len(ramdisk), 0, 1580)
    else:
        struct.pack_into('<8s8I', head, 0, b'ANDROID!', len(kernel), 0, len(ramdisk), 0, 0, 0, 0, 4096)
        struct.pack_into('<I', head, 1648, len(dtb))
        head[64:64 + len(line)] = line.encode()
    struct.pack_into('<I', head, 40, version)
    parts = [bytes(head)] + [p + bytes(-len(p) % 4096) for p in (kernel, ramdisk, dtb)]
    return b''.join(parts) + b'the end of the partition'


def arbiter(pon, gpio):
    """The windows as the stage reads them: a map entry each, and answers that are always there."""
    core, cnfg, obs = bytearray(0x3000), bytearray(0x1000), bytearray(0x4000)
    struct.pack_into('<II', core, 0, 0x70010000, 300)
    for apid, ppid, owner in ((7, 0x013, 3), (20, 0x013, 0), (31, 0x18d, 0), (40, 0x071, 0)):
        struct.pack_into('<I', core, 0x2000 + 4 * apid, ppid << 8)
        struct.pack_into('<I', cnfg, 4 * apid, owner)
    for apid, value in ((7, 0xff), (20, pon), (31, gpio), (40, 0x03)):   # 40: the same byte in every cell, which is no request
        struct.pack_into('<I', obs, 0x20 * apid + 0x08, 1)
        struct.pack_into('<I', obs, 0x20 * apid + 0x18, value)
    pins = bytearray(0x14000)
    for pin, words in enumerate(PINS):
        struct.pack_into('<II', pins, (16 + pin) * 0x1000, *words)
    return core, cnfg, obs, None, pins


def run(work, case, image, base=0xa8000000, pon=0, gpio=1, line='', config='', wait=100):
    here = work / case
    here.mkdir()
    page, kernel, *_ = start_image.boot_parts(image)
    (here / 'kernel').write_bytes(start_image.gunzip(kernel)[0])
    ramdisk = b'ANDROIDRD' + bytes(4096)
    if config:
        text = config.encode()
        ramdisk += text + struct.pack('<II', len(text), sum(text)) + b'#BOOTCONFIG\n'
    (here / 'ramdisk').write_bytes(ramdisk)
    (here / 'tree.dts').write_text(TREE.format(line=line, end=0xb6000000 + len(ramdisk)))
    subprocess.run(['dtc', '-I', 'dts', '-O', 'dtb', 'tree.dts', '-o', 'tree.dtb'], cwd=here, check=True, capture_output=True)
    (here / 'loader.S').write_text(LOADER % base)
    subprocess.run(['clang', '--target=aarch64-none-elf', '-c', 'loader.S', '-o', 'loader.o'], cwd=here, check=True)
    subprocess.run(['ld.lld', '-Ttext=0x40200000', 'loader.o', '-o', 'loader.elf'], cwd=here, check=True)
    files = [('kernel', base), ('ramdisk', 0xb6000000), ('tree.dtb', 0xb7c00000)]
    for i, window in enumerate(arbiter(pon, gpio)):
        if window is None:
            continue
        (here / f'spmi{i}').write_bytes(window)
        files.append((f'spmi{i}', MODEL + i * 0x100000))
    command = ['qemu-system-aarch64', '-machine', 'virt', '-cpu', 'cortex-a76', '-m', '3G', '-display', 'none',
               '-monitor', 'none', '-serial', 'stdio', '-no-reboot', '-kernel', 'loader.elf']
    for name, at in files:
        command += ['-device', f'loader,file={name},addr={at:#x},force-raw=on']
    try:
        got = subprocess.run(command, cwd=here, capture_output=True, text=True, timeout=wait, check=False)
    except subprocess.TimeoutExpired as late:
        return 'still waiting' if not late.stdout else f'late: {late.stdout[-200:]!r}'
    said = got.stdout.replace('\n', ' ').split('@ ')[1:]
    return said[0] if len(said) == 1 else f'nothing: {got.stdout[-200:]!r} {got.stderr[-300:]!r}'


def main():
    with tempfile.TemporaryDirectory() as name:
        work = Path(name)
        subprocess.run([ROOT / 'scripts/build-start-stage.sh', work / 'start.bin', *FLAGS], check=True)
        stage = (work / 'start.bin').read_bytes()
        macos, android, linux = (compile_system(work, n, 0x500000) for n in ('macos', 'android', 'linux'))
        (work / 'linux.dts').write_text('/dts-v1/; / { #address-cells = <2>; #size-cells = <2>; chosen { bootargs = "old"; };'
                                        ' memory@a0000000 { device_type = "memory"; reg = <0 0xa0000000 0 0>; }; };')
        subprocess.run(['dtc', '-I', 'dts', '-O', 'dtb', 'linux.dts', '-o', 'linux.dtb'], cwd=work, check=True, capture_output=True)
        mac = boot_image(gzip.compress(macos, mtime=0) + b'\xd0\x0d\xfe\xed tail')
        droid = boot_image(android, b"Android's first program" * 999)
        setup = boot_image(gzip.compress(linux, mtime=0), b'INSTALLRD' + bytes(5000), 2, (work / 'linux.dtb').read_bytes(), 'console=tty0 quiet')
        full = start_image.make(stage, mac, droid, setup, {'version': 'test'})
        if start_image.android_boot(full) != droid:
            raise SystemExit("Android's boot image does not come back as it was")
        line = start_image.read(start_image.make(stage, mac, None, boot_image(gzip.compress(linux, mtime=0), b'INSTALLRD', 2, (work / 'linux.dtb').read_bytes())))['cmdline']
        if line != 'old':
            raise SystemExit(f"an installer whose command line is in its device tree starts with '{line}'")
        head, _, first, *_ = start_image.boot_parts(full)
        if first != b"Android's first program" * 999 or head[12:44] != droid[12:44]:
            raise SystemExit("the bootloader does not get Android's ramdisk and versions from the new image")
        lz4 = subprocess.run(['lz4', '-l', '-c'], input=android, capture_output=True, check=True).stdout if shutil.which('lz4') else None
        for packed in filter(None, (gzip.compress(android, mtime=0), lz4)):
            other = boot_image(packed, b'another ramdisk' * 99)
            image = start_image.make(stage, mac, other)
            if start_image.read(image)['android'] != android or start_image.android_boot(image) != other:
                raise SystemExit('a boot image with a packed kernel does not come back as it was')
        again = start_image.read(full)
        if start_image.make(again['stage'], full, again, again, again['about']) != full:
            raise SystemExit('an image taken apart and put together again is another one')
        broken = dict(again, linux=again['linux'][:-9] + b'\0' + again['linux'][-8:])
        def built(name, *flags):
            subprocess.run([ROOT / 'scripts/build-start-stage.sh', work / name, *FLAGS, *flags], check=True)
            return (work / name).read_bytes()

        # Each: what to run, what has to come.
        images = {'plain': (dict(image=start_image.make(stage, mac)), 'macos el 1 caches 0 base a8'),
                  'charger, macOS only': (dict(image=start_image.make(stage, mac), config='androidboot.mode = "charger"\n', wait=12), 'still waiting'),
                  'charger-only Android, normal': (dict(image=start_image.make(stage, mac, droid, setup, {'version': 'test', 'charger_only': True}), wait=12), 'still waiting'),
                  'charger-only Android, charger': (dict(image=start_image.make(stage, mac, droid, setup, {'version': 'test', 'charger_only': True}), config='androidboot.mode = "charger"\n'), 'android el 1 caches 0'),
                  'nothing pressed': (dict(image=full, wait=12), 'still waiting'),
                  'down since power on': (dict(image=full, pon=0x40, wait=12), 'still waiting'),
                  'charger': (dict(image=full, config='androidboot.mode = "charger"\nandroidboot.x="1"\n'), 'android el 1 caches 0'),
                  'charger, old style': (dict(image=full, line=' androidboot.mode=charger'), 'android el 1 caches 0'),
                  'charger, off a boundary': (dict(image=full, base=0xa8080000, line=' androidboot.mode=charger'), 'android el 1 caches 0')}
        sayings = ('macos el 1 caches 0 base a8', 'android el 1 caches 0 base a8', 'linux el 1 caches 0 base c0000000')
        for wanted, saying in enumerate(sayings):
            pressed = built(f'pressed{wanted}', f'-DSTART_TEST_CHOICE={wanted}')
            images[f'pressed {wanted}'] = (dict(image=start_image.make(pressed, mac, droid, setup, None), config='androidboot.mode = "normal"\nandroidboot.a = "b"\n'), saying)
            touched = built(f'touched{wanted}', f'-DSTART_TEST_TOUCH={wanted}')
            images[f'touched {wanted}'] = (dict(image=start_image.make(touched, mac, droid, setup, None), config='androidboot.a = "b"\n'), saying)
        images['damaged installer'] = (dict(image=start_image.make(pressed, mac, droid, broken, None)), sayings[0])
        # What macOS asked for: the installer at once, with the word for it; nothing else in the two cells counts, and the key is waited for.
        for case, cells, stuck, saying in (('asked', '3,0xfc', 0, sayings[2]), ('not a pair', '3,3', 0, sayings[0]), ('empty', '0,0', 0, sayings[0]),
                                           ('cannot be taken', '3,0xfc', 1, sayings[0])):
            asked = built('asked' + str(len(images)), '-DSTART_TEST_CHOICE=0', f'-DSTART_TEST_CELLS={cells}', f'-DSTART_TEST_STUCK={stuck}')
            images[case] = (dict(image=start_image.make(asked, mac, droid, setup, None)), saying)
        with ThreadPoolExecutor(4) as pool:
            jobs = {k: pool.submit(run, work, k.replace(' ', '-').replace(',', ''), **v[0]) for k, v in images.items()}
            failed = 0
            for key, job in jobs.items():
                said = job.result()
                good = said.startswith(images[key][1])
                if said != 'still waiting':
                    good = good and ' sum 1 tree d00dfeed' in said and ' pins as found ' in said
                if key in ('pressed 2', 'touched 2'):
                    good = good and "line 'console=tty0 quiet'" in said and 'memory 80000000+60000000' in said and ':INSTALLRD' in said \
                        and 'androidboot.a = "b"' in said and 'slot_suffix=_b' in said
                elif key == 'asked':
                    good = good and "line 'console=tty0 quiet liuqin.wish=update'" in said and ':INSTALLRD' in said
                elif key != 'plain' and said != 'still waiting':
                    good = good and ':ANDROIDRD' in said
                failed += not good
                print('ok  ' if good else 'FAIL', key + ':', said)
    if failed:
        raise SystemExit(f'{failed} of {len(jobs)} failed')
    print('the start stage starts what was chosen, the way the bootloader would')


if __name__ == '__main__':
    main()
