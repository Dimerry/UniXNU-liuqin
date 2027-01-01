#!/usr/bin/env python3
"""Stage optional owner-supplied fingerprint TAs for the liuqin Data addon.

The kernel also reads the stock split fpcliu TA directly and read-only from the
tablet's modem FAT (`modem:fpcliu`), so this script is allowed to stage nothing.
When the owner has extracted fpcliu.mdt/b00..b08 or keymint.mbn into
`.cache/firmware/qcom/sm8475/liuqin`, verify the pinned hashes and stage a
combined fpcliu.mbn (plus keymint.mbn when present) under the runtime path.
OUTPUT gets <prefix>/ and report.json; no firmware bytes are downloaded.
"""
import argparse
import hashlib
import json
import struct
from pathlib import Path

root = Path(__file__).resolve().parents[1]


def sha(data):
    return hashlib.sha256(data).hexdigest()


def combine_split(folder, hashes):
    for name, digest in hashes.items():
        path = folder / name
        if not path.is_file() or sha(path.read_bytes()) != digest:
            return None, f'missing or mismatched {name}'
    mdt = (folder / 'fpcliu.mdt').read_bytes()
    if len(mdt) < 64 or mdt[:4] != b'\x7fELF' or mdt[4] != 2 or mdt[5] != 1:
        raise SystemExit('fpcliu.mdt is not a 64-bit little-endian ELF')
    (e_type, e_machine, e_version, e_entry, e_phoff, e_shoff, e_flags,
     e_ehsize, e_phentsize, e_phnum) = struct.unpack_from('<HHIQQQIHHH', mdt, 16)
    if e_machine != 183 or e_phentsize != 56 or not e_phnum or e_phoff + e_phnum * e_phentsize > len(mdt):
        raise SystemExit('unexpected fpcliu.mdt ELF header')
    headers = []
    for index in range(e_phnum):
        p_type, p_flags, p_offset, p_vaddr, p_paddr, p_filesz, p_memsz, p_align = struct.unpack_from(
            '<IIQQQQQQ', mdt, e_phoff + index * e_phentsize)
        headers.append((p_offset, p_filesz))
    size = max(offset + filesz for offset, filesz in headers)
    out = bytearray(size)
    for index, (p_offset, p_filesz) in enumerate(headers):
        if not p_filesz:
            continue
        seg = (folder / f'fpcliu.b{index:02d}').read_bytes()
        if len(seg) != p_filesz:
            raise SystemExit(f'fpcliu.b{index:02d} size does not match ELF segment')
        out[p_offset:p_offset + p_filesz] = seg
    return bytes(out), None


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('output', type=Path)
    p.add_argument('--source', type=Path, default=root / '.cache/firmware/qcom/sm8475/liuqin')
    a = p.parse_args()
    manifest = json.loads((root / 'firmware/fingerprint/manifest.json').read_text())
    out = a.output / manifest['prefix']
    out.mkdir(parents=True, exist_ok=True)
    staged, skipped = [], []
    fpcliu, reason = combine_split(a.source, manifest['fpcliu_split'])
    if fpcliu is not None:
        (out / 'fpcliu.mbn').write_bytes(fpcliu)
        staged.append('fpcliu.mbn')
    else:
        skipped.append(f'fpcliu.mbn ({reason})')
    for name in manifest.get('optional_files', []):
        candidate = a.source / name
        if candidate.is_file():
            (out / name).write_bytes(candidate.read_bytes())
            staged.append(name)
        else:
            skipped.append(name)
    (a.output / 'report.json').write_text(json.dumps(dict(
        staged=bool(staged), staged_files=staged, skipped=skipped,
        directory=manifest['prefix'], firmware_prefix=manifest['prefix'],
    ), indent=2) + '\n')
    if staged:
        print(f'Staged fingerprint TAs: {", ".join(staged)}')
    else:
        print('Skipped optional fingerprint addon TAs; the kernel reads fpcliu read-only from modem_a')


if __name__ == '__main__':
    main()
