#!/usr/bin/env python3
"""Put the video processor's firmware into the Data addon, under the path drivers/LiuqinVideo/LiuqinVideo.cpp reads it from.

The file is Xiaomi's own for this tablet, signed for it. It is fetched once by its commit and checked against its SHA-256 below, kept in
.cache/firmware/ and never part of this repository. OUTPUT gets firmware/... and report.json, as the core's build-boot-runtime.py wants it
of a firmware tool (board.toml, firmware_tools)."""
import argparse
import hashlib
import json
from pathlib import Path
import re
import runpy

ROOT = Path(__file__).resolve().parents[1]
FETCH = ROOT / 'scripts/fetch-liuqin-adreno-firmware.py'   # the same package, commit and download
BYTES, SHA256 = 2023560, 'e9a6d9198efe22646fa7becc638cda5da9e4f7949b9f12b57cfdaf2ec8732ab9'


def firmware():
    name = 'vpu20_4v.mbn'
    path = ROOT / '.cache/firmware/liuqin-video' / name
    known = path.is_file()
    if known:
        data = path.read_bytes()
    else:
        fetch = runpy.run_path(str(FETCH))
        data = fetch['download'](f'{fetch["BASE_URL"]}/{name}')
    if len(data) != BYTES or hashlib.sha256(data).hexdigest() != SHA256:
        raise SystemExit(f'{name}: {len(data)} bytes, sha256 {hashlib.sha256(data).hexdigest()}: not the pinned file')
    if not known:
        path.parent.mkdir(parents=True, exist_ok=True)
        part = path.with_suffix('.part')
        part.write_bytes(data)
        part.replace(path)
    return data


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('output', type=Path)
    out = p.parse_args().output.resolve()
    source = (ROOT / 'drivers/LiuqinVideo/LiuqinVideo.cpp').read_text()
    prefix, name = re.search(r'^const char kFirmware\[\] = "/private/var/ngpu/(firmware/[^"]+)/([^"/]+)";$', source, re.M).groups()
    data = firmware()
    (out / prefix).mkdir(parents=True, exist_ok=True)
    (out / prefix / name).write_bytes(data)
    (out / 'report.json').write_text(json.dumps(dict(staged=True, firmware_prefix=prefix, directory=prefix, file=name, bytes=len(data),
                                                     sha256=SHA256, hardware_verified=False), indent=2) + '\n')
    print(f'Staged the video firmware: {out / prefix / name}')


if __name__ == '__main__':
    main()
