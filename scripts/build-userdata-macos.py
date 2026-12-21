#!/usr/bin/env python3
"""Build the liuqin userdata SHNGROOT image with the generated VerifiedRoot hash-table objects."""
import argparse
import subprocess
import sys
import tomllib
from pathlib import Path

DEVICE = Path(__file__).resolve().parents[1]
SIBLING = DEVICE.parent / 'UniXNU'
ROOT = SIBLING.resolve() if SIBLING.is_dir() else Path(
    (DEVICE / tomllib.loads((DEVICE / 'board.toml').read_text())['package']['unixnu']).resolve())
sys.path.insert(0, str(ROOT / 'scripts'))
from unixnu import cli, config as cfg
from unixnu.cli import parser as cli_parser, cmd_defconfig
from unixnu.config import Context


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--page-size', choices=('16k', '4k'), default='16k')
    parser.add_argument('--dry-run', action='store_true')
    args = parser.parse_args()
    defconfig = 'liuqin_macos_4k_defconfig' if args.page_size == '4k' else 'liuqin_macos_defconfig'
    if args.page_size == '4k':
        board_path = (DEVICE / 'board.toml').resolve()
        orig_load_toml = cfg.load_toml

        def patched_load_toml(path):
            data = orig_load_toml(path)
            if Path(path).resolve() == board_path:
                pkg = data.setdefault('package', {}).setdefault('defconfig', {})
                for key in list(pkg):
                    if key.startswith('macos-'):
                        pkg[key] = 'liuqin_macos_4k_defconfig'
            return data

        cfg.load_toml = patched_load_toml
    config_args = cli_parser().parse_args(['defconfig', defconfig, '-D', str(DEVICE), '--os', 'macos-27'])
    cmd_defconfig(Context(config_args))
    ctx = Context(cli_parser().parse_args(['build', 'userdata', '-D', str(DEVICE), '--os', 'macos-27']))
    objects = []
    for window in ctx.board['userdata']['windows']:
        name = window['name']
        table = ctx.tree / 'build' / ('verified-root-' + name) / 'hashes.bin'
        if not table.is_file():
            raise SystemExit(f'{table} missing; run prepare-macos-install.py --page-size {args.page_size} first')
        objects += ['--object', f'{name}.vroot={table}']
    argv = ['build', 'userdata', '-D', str(DEVICE), '--os', 'macos-27', *objects]
    if args.dry_run:
        argv.append('--dry-run')
    cli.main(argv)


if __name__ == '__main__':
    main()