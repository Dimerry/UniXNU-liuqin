#!/usr/bin/env python3
"""Host checks of the hardware codecs: the clock controller and the SMMU domain of drivers/LiuqinVideo against register models, and
QcomIris' own tests on the tree that the kernel is built from, with this chip's defines: the core, the sessions of the decoder and the
encoder, the buffers and VideoToolbox's host. No hardware is involved. Needs clang and the pinned source (fetched once).

--smmu: a checkout of UniXNU/ArmSmmu4K (default: kits/ArmSmmu4K of a UniXNU core beside this repository)."""
import argparse
from concurrent.futures import ThreadPoolExecutor
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

sys.dont_write_bytecode = True
ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'scripts'))
import liuqin_video_sources as sources   # noqa: E402

# macOS' libc has what Linux's lacks; only the test of VideoToolbox's host needs it.
LINUX_COMPAT = '''#pragma once
#include <functional>
#include <string.h>
static inline char *strnstr(const char *text, const char *word, size_t length) {
    const size_t n = strlen(word);
    for (size_t i = 0; i + n <= length && (!i || text[i - 1]); ++i) if (!strncmp(text + i, word, n)) return const_cast<char *>(text + i);
    return nullptr;
}
'''
SANITIZE = ['-O1', '-g', '-Wall', '-fsanitize=address,undefined', '-fno-sanitize-recover=undefined']


def run(*command):
    r = subprocess.run([str(c) for c in command], text=True, capture_output=True, timeout=300)
    if r.returncode:
        raise SystemExit(f'FAIL: {command[0]} {Path(str(command[-1])).name}\n{(r.stdout + r.stderr)[-6000:]}')
    return r.stdout


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--smmu', type=Path, default=Path(os.environ.get('ARM_SMMU_4K_DIR') or ROOT.parent / 'UniXNU/kits/ArmSmmu4K'))
    kit = p.parse_args().smmu.resolve()
    if not (kit / 'ArmSmmu4KLive.h').is_file():
        raise SystemExit(f'{kit}: no ArmSmmu4K (give --smmu)')
    iris = sources.prepare()
    linux = iris / sources.LINUX_IRIS
    c = ['clang', '-std=gnu11', *SANITIZE, '-Werror', *sources.DEFINES, *sources.include_flags(iris), '-I', iris / 'src', '-I', kit]
    with tempfile.TemporaryDirectory() as name, ThreadPoolExecutor(os.cpu_count()) as pool:
        out = Path(name)
        compat = out / 'compat.h'
        compat.write_text(LINUX_COMPAT if sys.platform != 'darwin' else '#include <functional>\n')
        cxx = ['clang++', '-std=gnu++20', *SANITIZE, '-Wno-format', '-Wno-unused-function', '-include', compat, *sources.DEFINES,
               '-I', iris / 'tests/vt-stub', *sources.include_flags(iris)]
        video = ROOT / 'drivers/LiuqinVideo'

        def platform():
            run('clang', '-std=gnu11', *SANITIZE, '-Wextra', '-Werror', '-I', video, video / 'LiuqinVideoCc.c', video / 'LiuqinVideoSmmu.c',
                video / 'tests/video_platform.c', '-o', out / 'platform')
            return run(out / 'platform')

        def iris_test(test):
            line = re.search(r'^/\* sources: (.*) \*/$', test.read_text(), re.M)
            files = [kit / s[4:] if s.startswith('kit:') else iris / s for s in (line.group(1).split() if line else ())]
            if test.stem == 'buffers_host':
                files = [linux / 'iris_vpu_buffer.c', iris / 'src/IrisBuffers.c']
            run(*c, *files, test, '-o', out / test.stem)
            text = run(out / test.stem)
            return ''.join(line + '\n' for line in text.splitlines() if ': ok' in line)

        def media():
            run('clang++', '-std=gnu++20', *SANITIZE, '-Wno-unused-function', *(d for d in sources.DEFINES if 'ENCODER' not in d),   # its stand-in session decodes only
                '-I', iris / 'tests/kernel-stub',
                *sources.include_flags(iris), iris / 'kernel/IrisMedia.cpp', iris / 'tests/media_host.cpp', '-o', out / 'media')
            return run(out / 'media')

        def host():
            parts = [linux / 'iris_vpu_buffer.c', *(iris / f'src/{n}.c' for n in ('IrisBuffers', 'IrisHfi', 'IrisSession'))]
            objects = [out / f'host-{p.stem}.o' for p in parts]
            units = [iris / 'kernel/IrisMedia.cpp', iris / 'kernel/VtHost.cpp', iris / 'tests/vthost_host.cpp']
            for part, obj in zip(parts, objects):
                run(*c, '-c', part, '-o', obj)
            run(*cxx, *units, *objects, '-pthread', '-o', out / 'host')
            return run(out / 'host')

        jobs = [pool.submit(platform), *(pool.submit(iris_test, t) for t in sorted((iris / 'tests').glob('*_host.c'))),
                pool.submit(media), pool.submit(host)]
        for job in jobs:
            print(job.result(), end='')
    print('PASS: the hardware codecs on the host; nothing of it says that the tablet does it')


if __name__ == '__main__':
    main()
