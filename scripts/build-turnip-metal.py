#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Build TurnipMetal.bundle, the Metal driver of userland/metal, for the tablet's Adreno 730. Runs on a Mac with Xcode.

  build-turnip-metal.py WORK [--jobs N]

WORK keeps the sources (Mesa and LLVM, userland/metal/build/sources.json, about 140 MB to fetch the first time) and every build; the result is
WORK/TurnipMetal.bundle. Needs meson, ninja, cmake, bison, flex, glslangValidator, LLVM's llvm-ar and llvm-nm, and Python's mako, PyYAML and
packaging. Three parts: Mesa's Turnip as two static libraries (userland/metal/build/backend.py), the shader compiler that macOS's own Metal
compiler service loads (libAdrenoCompiler.dylib), and the driver (the bundle's executable)."""
import argparse
from concurrent.futures import ThreadPoolExecutor
import hashlib
import json
import os
from pathlib import Path
import runpy
import shutil
import subprocess
import sys
import tarfile
import urllib.request

REPO = Path(__file__).resolve().parents[1]
METAL = REPO / 'userland/metal'
SOURCES = json.loads((METAL / 'build/sources.json').read_text())
TARGET = 'arm64e-apple-macos26.0'                      # as the system's own libraries in macOS 27.3, which run back to 26
LLVM_LIBRARIES = ('BitReader', 'ScalarOpts', 'TransformUtils', 'Analysis', 'ProfileData', 'Core', 'Remarks', 'BitstreamReader', 'BinaryFormat',
                  'TargetParser', 'Support', 'Demangle')
PRINCIPAL = '_OBJC_CLASS_$_TurnipMetalDevice'
# IOGPU is a private framework, absent from the SDK. The driver's device class has its device class for a parent.
IOGPU_TBD = """--- !tapi-tbd
tbd-version:     4
targets:         [ arm64e-macos ]
install-name:    '/System/Library/PrivateFrameworks/IOGPU.framework/Versions/A/IOGPU'
exports:
  - targets:         [ arm64e-macos ]
    objc-classes:    [ IOGPUMetalDevice ]
...
"""


def run(*command, **options):
    return subprocess.run([str(c) for c in command], check=True, **options)


def output_of(*command, **options):
    return run(*command, stdout=subprocess.PIPE, text=True, **options).stdout.strip()


def fetch(work):
    """The pinned Mesa as a git store, and LLVM's archives, unpacked under their names."""
    store, commit = work / 'mesa-store', SOURCES['mesa']['commit']
    if subprocess.run(['git', '-C', store, 'cat-file', '-e', commit], stderr=subprocess.DEVNULL).returncode:
        store.mkdir(parents=True, exist_ok=True)
        run('git', '-C', store, 'init', '-q', '.')
        run('git', '-C', store, 'fetch', '-q', '--depth', '1', SOURCES['mesa']['url'], commit)
    llvm = work / 'llvm'
    llvm.mkdir(exist_ok=True)
    for name, digest in SOURCES['llvm']['sha256'].items():
        stamp = llvm / f'{name}.sha256'
        if stamp.is_file() and stamp.read_text() == digest:
            continue
        archive = llvm / f'{name}.tar.xz'
        if not archive.is_file():
            urllib.request.urlretrieve(SOURCES['llvm']['url'].format(name=name), archive)
        if hashlib.sha256(archive.read_bytes()).hexdigest() != digest:
            archive.unlink()
            sys.exit(f'LLVM archive {name} has another digest than userland/metal/build/sources.json')
        shutil.rmtree(llvm / name, ignore_errors=True)
        with tarfile.open(archive) as tar:
            for member in tar:
                member.name = str(Path(name, *Path(member.name).parts[1:]))
                tar.extract(member, llvm, filter='data')
        archive.unlink()
        stamp.write_text(digest)
    return store, llvm


def build_llvm(work, llvm, target, jobs):
    """Only what reads bitcode. LLVM writes some of its headers with its own tools, which run here and so are built for this Mac first."""
    common = dict(CMAKE_BUILD_TYPE='MinSizeRel', LLVM_TARGETS_TO_BUILD='', LLVM_INCLUDE_TESTS='OFF', LLVM_INCLUDE_UTILS='OFF',
                  LLVM_INCLUDE_EXAMPLES='OFF', LLVM_INCLUDE_BENCHMARKS='OFF', LLVM_INCLUDE_DOCS='OFF', LLVM_ENABLE_ZLIB='OFF', LLVM_ENABLE_ZSTD='OFF',
                  LLVM_ENABLE_LIBXML2='OFF', LLVM_ENABLE_LIBEDIT='OFF', LLVM_ENABLE_LIBPFM='OFF', LLVM_ENABLE_ASSERTIONS='OFF', LLVM_ENABLE_BACKTRACES='OFF',
                  LLVM_ENABLE_CRASH_OVERRIDES='OFF', CMAKE_C_COMPILER=output_of('xcrun', '--find', 'clang'), CMAKE_CXX_COMPILER=output_of('xcrun', '--find', 'clang++'))
    flags = ' '.join(target)

    def configured(build, targets, **options):
        options = {**common, **options}
        stamp, wanted = build / 'options', '\n'.join([SOURCES['llvm']['version'], *(f'{k}={v}' for k, v in options.items())])
        if not stamp.is_file() or stamp.read_text() != wanted:
            shutil.rmtree(build, ignore_errors=True)
            build.mkdir()
            run('cmake', '-G', 'Ninja', '-S', llvm / 'llvm', '-B', build, *(f'-D{k}={v}' for k, v in options.items()), stdout=subprocess.DEVNULL)
            stamp.write_text(wanted)
        run('ninja', '-C', build, f'-j{jobs}', *targets)

    tools, build = work / 'llvm-tools', work / 'llvm-build'
    configured(tools, ['llvm-tblgen', 'llvm-min-tblgen'], LLVM_BUILD_TOOLS='OFF')
    configured(build, ['LLVM' + name for name in LLVM_LIBRARIES], LLVM_BUILD_TOOLS='OFF', CMAKE_SYSTEM_NAME='Darwin', CMAKE_SYSTEM_PROCESSOR='arm64',
               CMAKE_OSX_SYSROOT=target[target.index('-isysroot') + 1], CMAKE_C_FLAGS=flags, CMAKE_CXX_FLAGS=flags, CMAKE_TRY_COMPILE_TARGET_TYPE='STATIC_LIBRARY',
               LLVM_NATIVE_TOOL_DIR=tools / 'bin', LLVM_TABLEGEN=tools / 'bin/llvm-tblgen', LLVM_HOST_TRIPLE='arm64e-apple-darwin25')
    return [build / f'lib/libLLVM{name}.a' for name in LLVM_LIBRARIES], [f'-isystem{llvm / "llvm/include"}', f'-isystem{build / "include"}']


def compile_all(sources, objects, flags, jobs):
    shutil.rmtree(objects, ignore_errors=True)
    objects.mkdir(parents=True)
    pairs = [(source, objects / (source.stem + '.o')) for source in sorted(sources)]
    clang = output_of('xcrun', '--find', 'clang++')
    with ThreadPoolExecutor(jobs) as pool:
        list(pool.map(lambda pair: run(clang, *flags, '-c', pair[0], '-o', pair[1]), pairs))
    return [target for _, target in pairs]


def build_compiler(work, turnip, llvm, target, jobs):
    libraries, includes = build_llvm(work, llvm, target, jobs)
    objects = compile_all((METAL / 'compiler').glob('*.cpp'), work / 'compiler-objects',
                          [*target, '-std=c++20', '-O2', '-fno-rtti', '-fvisibility=hidden', '-Wall', '-Werror', *(turnip / 'flags').read_text().split('\n')[:-1], *includes], jobs)
    product = work / 'libMetalCompiler.dylib'
    run('xcrun', 'clang++', *target, '-dynamiclib', '-Wl,-dead_strip', '-Wl,-S', '-Wl,-x', '-install_name', '@rpath/' + product.name,
        '-Wl,-exported_symbol,_MTLCompiler*', '-o', product, *objects, turnip / 'libturnip.a', *libraries, '-lz')
    return product


def build_driver(work, driver, target, jobs):
    flags = [*target, '-std=c++20', '-O2', '-fobjc-arc', '-fno-exceptions', '-fvisibility=hidden', '-Wall', '-Werror',
             f'-I{work / "mesa/include"}']
    objects = compile_all((METAL / 'driver').rglob('*.mm'), work / 'driver-objects', flags, jobs)
    iogpu = work / 'frameworks/IOGPU.framework'
    iogpu.mkdir(parents=True, exist_ok=True)
    (iogpu / 'IOGPU.tbd').write_text(IOGPU_TBD)
    names = ('Foundation', 'CoreFoundation', 'Metal', 'IOSurface', 'IOKit', 'IOGPU')
    product = work / 'TurnipMetal'
    run('xcrun', 'clang++', *target, '-bundle', '-Wl,-dead_strip', '-Wl,-S', f'-Wl,-exported_symbol,{PRINCIPAL}', '-F', iogpu.parent, '-o', product, *objects,
        driver / 'libadreno.a', *(argument for name in names for argument in ('-framework', name)), '-lobjc', '-lz')
    return product


def assemble(work, executable, plugin):
    """The identity names what a cached shader was compiled by. The plug-in contains the compiler's sources and its Mesa; the header is what
    the driver that runs the shader was built from."""
    bundle = work / 'TurnipMetal.bundle'
    shutil.rmtree(bundle, ignore_errors=True)
    contents, resources = bundle / 'Contents', bundle / 'Contents/Resources'
    (contents / 'MacOS').mkdir(parents=True)
    resources.mkdir()
    shutil.copyfile(METAL / 'driver/Info.plist', contents / 'Info.plist')
    shutil.copy(executable, contents / 'MacOS/TurnipMetal')
    shutil.copy(plugin, resources / 'libAdrenoCompiler.dylib')
    (resources / 'compiler.identity').write_bytes(hashlib.sha256(plugin.read_bytes() + (METAL / 'shader_abi.h').read_bytes()).digest())
    for part in (resources / 'libAdrenoCompiler.dylib', bundle):
        run('codesign', '--force', '--sign', '-', '--pagesize', '16384', part)      # the kernel's page
    run('codesign', '--verify', '--strict', bundle)
    return bundle


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('work', type=Path)
    parser.add_argument('--jobs', type=int, default=os.cpu_count())
    arguments = parser.parse_args()
    work, jobs = arguments.work.resolve(), arguments.jobs
    work.mkdir(parents=True, exist_ok=True)
    store, llvm = fetch(work)
    sdk = os.environ.get('UNIXNU_MACOS_SDK') or output_of('xcrun', '--sdk', 'macosx', '--show-sdk-path')
    backend = runpy.run_path(str(METAL / 'build/backend.py'))
    backend['prepare'](store, work / 'mesa')
    backend['build'](work / 'mesa', work, sdk=sdk, target=TARGET, jobs=str(jobs))
    target = ['-target', TARGET, '-isysroot', sdk, '-fstack-protector-strong']
    plugin = build_compiler(work, work / 'compiler', llvm, target, jobs)
    bundle = assemble(work, build_driver(work, work / 'driver', target, jobs), plugin)
    for file in ('Contents/MacOS/TurnipMetal', 'Contents/Resources/libAdrenoCompiler.dylib'):
        print(f'{file}: {(bundle / file).stat().st_size} bytes, sha256 {hashlib.sha256((bundle / file).read_bytes()).hexdigest()[:16]}')
    print('TURNIP METAL BUILT')


if __name__ == '__main__':
    main()
