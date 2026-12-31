"""The public source of the video processor's driver (UniXNU/QcomIris), fetched once at a pinned commit, with the pinned Linux files it is
built from and patches/qcom-iris applied to a copy. Used by build-liuqin-video.py, the board's build and check-video.py."""
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys

DEVICE = Path(os.environ.get('UNIXNU_DEVICE') or Path(__file__).resolve().parents[1]).resolve()
CACHE = DEVICE / '.cache/liuqin-video'
URL, COMMIT = 'https://github.com/UniXNU/QcomIris.git', '3944d594347d39c4723e6fb41ac37018483e13e5'
PATCHES = sorted((DEVICE / 'patches/qcom-iris').glob('*.patch'))
# What the driver is built with here, in C and in C++: this chip's VPU, the encoder, and the sessions' tables on the heap.
DEFINES = ('-DQCOM_IRIS_VPU20=1', '-DQCOM_IRIS_ENABLE_ENCODER=1', '-DQCOM_IRIS_HEAP_TABLES=1')
LINUX_IRIS = 'deps/linux/drivers/media/platform/qcom/iris'


def prepare():
    """The patched tree, made anew when the commit or a patch changes."""
    state = json.dumps([COMMIT, *(hashlib.sha256(p.read_bytes()).hexdigest() for p in PATCHES)])
    tree, stamp = CACHE / 'QcomIris', CACHE / 'QcomIris.json'
    if stamp.is_file() and stamp.read_text() == state and tree.is_dir():
        return tree
    stamp.unlink(missing_ok=True)
    source = CACHE / 'source'

    def git(*args, cwd=source):
        return subprocess.run(['git', '-C', str(cwd), *map(str, args)], check=True, stdout=subprocess.PIPE, text=True).stdout.strip()

    if not (source / '.git').is_dir():
        source.mkdir(parents=True, exist_ok=True)
        git('init', '-q')
        git('remote', 'add', 'origin', URL)
    if subprocess.run(['git', '-C', str(source), 'rev-parse', '-q', '--verify', 'HEAD'], stdout=subprocess.PIPE, text=True).stdout.strip() != COMMIT:
        print(f'Fetching {URL} {COMMIT[:12]}', file=sys.stderr)
        git('fetch', '-q', '--depth', '1', 'origin', COMMIT)
        git('checkout', '-q', '--detach', COMMIT)
    if git('status', '--porcelain'):
        raise SystemExit(f'{source}: changed since it was fetched')
    # The four Linux files, each against its digest.
    subprocess.run([sys.executable, '-B', str(source / 'tools/fetch-sources.py')], check=True, stdout=subprocess.DEVNULL)
    shutil.rmtree(tree, ignore_errors=True)
    shutil.copytree(source, tree, ignore=shutil.ignore_patterns('.git', 'out', '__pycache__'))
    for patch in PATCHES:   # patch, not git apply: the copy lies inside the board's own repository
        subprocess.run(['patch', '-p1', '--fuzz=0', '-s', '-i', str(patch)], cwd=tree, check=True)
    stamp.write_text(state)
    return tree


def include_flags(tree):
    return [flag for folder in ('include', 'kernel', 'shim', LINUX_IRIS) for flag in ('-I', str(tree / folder))]


def source_files(tree):
    """Everything of the driver that goes into the kernel, for the build's fingerprint."""
    return sorted([*(tree / 'src').glob('*'), *(tree / 'include').glob('*'), *(tree / 'kernel').glob('*'), *(tree / LINUX_IRIS).glob('*'),
                   *(p for p in (tree / 'shim').rglob('*') if p.is_file()), *PATCHES])
