#!/usr/bin/env python3
"""Exercise the SM8475 video clock controller sequences and the apps SMMU domain with register models."""
from pathlib import Path
import argparse, hashlib, json, subprocess
root = Path(__file__).resolve().parents[1]
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--tree', type=Path, default=root, help='resolved tree whose kits/sheng (or package/) holds the video platform sources')
args = parser.parse_args()
tree = args.tree.resolve()
package = tree / 'kits/sheng' if (tree / 'kits/sheng/tests/video_platform.c').is_file() else tree / 'package'
out = root / 'out/video-platform-test'
out.mkdir(parents=True, exist_ok=True)
sources = [package / 'Sm8475VideoCc.c', package / 'LiuqinAppsSmmu.c', package / 'tests/video_platform.c']
subprocess.run(['clang', '-std=c11', '-O1', '-g', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined',
                '-I' + str(package), *map(str, sources), '-o', str(out / 'platform')], check=True)
r = subprocess.run([out / 'platform'], text=True, capture_output=True)
(out / 'output.txt').write_text(r.stdout + r.stderr)
if r.returncode:
    raise SystemExit(r.stdout + r.stderr)
(out / 'report.json').write_text(json.dumps(dict(passed=True, registers_simulated=True, hardware_verified=False,
    inputs={str(s): hashlib.sha256(s.read_bytes()).hexdigest() for s in sources}, output=r.stdout), indent=2) + '\n')
print(r.stdout, end='')
