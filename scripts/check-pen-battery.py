#!/usr/bin/env python3
"""Host check of the pen's charge as the charging firmware tells it (package/ShengBattmgr.c): what is asked and when, what becomes of it,
a firmware that does not answer, and that nothing is written."""
import os
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
with tempfile.TemporaryDirectory() as folder:
    binary = Path(folder, 't')
    subprocess.run([os.environ.get('CC') or 'cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined',
                    '-fno-sanitize-recover=all', '-I', str(ROOT / 'package'), str(ROOT / 'package/tests/pen_battery_host.c'),
                    str(ROOT / 'package/ShengBattmgr.c'), '-o', str(binary)], check=True)
    done = subprocess.run([str(binary)], capture_output=True, text=True)
if done.returncode:
    raise SystemExit(done.stdout + done.stderr)
print(f'pen battery: PASS ({done.stdout} checks)')
