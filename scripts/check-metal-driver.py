#!/usr/bin/env python3
"""Host checks of userland/metal's parts that need neither Metal nor a GPU: which waits go between encoders, when command buffers end, who hears
of an event, the variants of a pipeline, how a pass is drawn, and how the conformance program (tests/conformance) judges and runs its cases. With clang++ the shaders
of that program are checked, too. The backend's own test is userland/metal/tests/backend/run.py, which builds Mesa."""
import os
import shutil
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

TESTS = Path(__file__).resolve().parents[1] / 'userland/metal/tests'
PROGRAMS = {
    'hazards': ['hazards.cpp'],
    'retirement': ['retirement.cpp'],
    'notifications': ['notifications.cpp'],
    'pipeline variants': ['pipeline_variants.cpp'],
    'coded variants': ['coded_variants.cpp'],
    'drawing choice': ['drawing_choice.cpp'],
    'conformance, expectations': ['conformance/host/test_expect.cpp'],
    'conformance, runner': ['conformance/host/test_runner.cpp', 'conformance/Runner.cpp'],
}

with tempfile.TemporaryDirectory(prefix='liuqin-metal-') as directory:
    def check(item):
        name, sources = item
        program = Path(directory) / name.replace(' ', '-')
        built = subprocess.run([os.environ.get('CXX', 'c++'), '-std=c++20', '-Wall', '-Wextra', '-Werror', '-pthread', '-fsanitize=address,undefined',
                                '-fno-sanitize-recover=all', *(str(TESTS / source) for source in sources), '-o', str(program)], capture_output=True, text=True)
        ran = built if built.returncode else subprocess.run([str(program)], capture_output=True, text=True, timeout=120)
        return name, ran

    with ThreadPoolExecutor(os.cpu_count()) as pool:
        results = list(pool.map(check, PROGRAMS.items()))
if shutil.which('clang++'):
    results.append(('conformance, shaders', subprocess.run([sys.executable, '-B', str(TESTS / 'conformance/host/check_shaders.py'), 'clang++'],
                                                           capture_output=True, text=True)))
for name, ran in results:
    print(f'metal {name}: ' + ('ok' if not ran.returncode else 'FAILED\n' + (ran.stdout + ran.stderr)[-3000:]))
sys.exit(any(ran.returncode for _, ran in results))
