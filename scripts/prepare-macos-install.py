#!/usr/bin/env python3
"""Prepare the preserved macOS Data seed and signed root policy windows for liuqin packaging."""
import argparse
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tomllib

DEVICE = Path(__file__).resolve().parents[1]
ROOT = Path(os.environ.get('UNIXNU_ROOT') or
            (DEVICE / tomllib.loads((DEVICE / 'board.toml').read_text())['package']['unixnu'])).resolve()
sys.path.insert(0, str(ROOT / 'scripts'))
from unixnu.cli import parser as cli_parser, prepare, cmd_defconfig
from unixnu import config as cfg
from unixnu.config import Context
from unixnu.ipsw import Ipsw
from unixnu.userdata import disk_blocks, image_size


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--page-size', choices=('16k', '4k'), default='16k',
                        help='target CPU page size (selects liuqin_macos[_4k]_defconfig)')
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

    # The standard Format 2 flow starts with defconfig: write the selected
    # configuration (fragments + defconfig) before preparing kernel inputs.
    config_args = cli_parser().parse_args(['defconfig', defconfig, '-D', str(DEVICE), '--os', 'macos-27'])
    cmd_defconfig(Context(config_args))

    ctx = Context(cli_parser().parse_args(['build', 'kernel', '-D', str(DEVICE), '--os', 'macos-27']))
    prepare(ctx, ['kernel'])
    source = Ipsw(ctx)
    runtime = ctx.work / 'runtime'
    runtime.mkdir(parents=True, exist_ok=True)
    seed = runtime / 'data.dbr'
    supplied = os.environ.get('UNIXNU_DATA_RAMDISK')
    if supplied:
        source_seed = Path(supplied).expanduser().resolve()
        if not source_seed.is_file():
            raise SystemExit(f'Preserved Data seed not found: {source_seed}')
        if not seed.is_file() or seed.resolve() != source_seed:
            shutil.copy2(source_seed, seed)
    if not seed.exists():
        config_uuid = next(line.split('"')[1] for line in (DEVICE / 'configs' / 'liuqin_macos_defconfig').read_text().splitlines()
                           if line.startswith('CONFIG_XNU_OWNER_DATA_VOLUME_UUID='))
        command = ['sudo', sys.executable, str(ROOT / 'scripts/make-macos-data-seed.py'),
                   str(source.disk_image('OS')), str(seed), '--gib',
                   str(ctx.board['payload']['runtime']['data_gib']), '--volume-uuid', config_uuid]
        if ctx.board['payload']['runtime'].get('skip_setup'):
            command.append('--skip-setup')
        subprocess.run(command, check=True)
        subprocess.run(['sudo', 'chown', str(os.getuid()), str(seed)], check=True)

    policies = ctx.work / 'policies'

    # Re-running with already generated local policies and hash tables is a no-op.
    local_build = ctx.tree / 'build'
    complete = True
    for window in ctx.board['userdata']['windows']:
        name = window['name']
        tree_dir = local_build / ('verified-root-' + name)
        if not all((tree_dir / file).is_file() for file in ('manifest.bin', 'hashes.bin', 'trusted-key.bin', 'verification.json')) \
                or not all((policies / name / file).is_file() for file in ('manifest.header.bin', 'trusted-key.bin', 'verification.json')):
            complete = False
            break
    if complete:
        print('Local root policies and hash tables are already present.')
        return

    policies.mkdir(parents=True, exist_ok=True)
    for window in ctx.board['userdata']['windows']:
        name = window['name']
        image = source.disk_image(window['component'])
        raw = runtime / f'{name}.raw'
        size = image_size(image)
        try:
            with raw.open('wb') as output:
                for block in disk_blocks(image, size):
                    output.write(block)
            volume = ctx.board['root'][name.lower() + '_volume_uuid']
            subprocess.run([sys.executable, str(ROOT / 'scripts/make-root-policies.py'),
                            '--tree', str(ctx.tree), '--output', str(policies),
                            '--window', f'{name}={raw}:{volume}'], check=True)
        finally:
            raw.unlink(missing_ok=True)


if __name__ == '__main__':
    main()