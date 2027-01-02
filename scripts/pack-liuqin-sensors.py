#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Pack Xiaomi Pad 6 Pro (liuqin) sensor registry & config files into a ZSF1 archive for SlpiProbe.cpp.

Format matches package/SlpiStd.h:
  4B magic "ZSF1", u32 entry count, then per entry:
    u16 path_len, u16 0, u32 data_len, path bytes (absolute, no NUL), data bytes.

Usage:
  python3 scripts/pack-liuqin-sensors.py --out sensors.zsf1 \
      [--vendor-config DIR] [--odm-config DIR] [--persist-registry DIR] [--soc0 DIR]
"""
import argparse
import re
import struct
from pathlib import Path

DEFAULT_SOC0 = {
    "/sys/devices/soc0/hw_platform": b"MTP\n",
    "/sys/devices/soc0/platform_subtype": b"Unknown\n",
    "/sys/devices/soc0/platform_subtype_id": b"0\n",
    "/sys/devices/soc0/platform_version": b"65536\n",
    "/sys/devices/soc0/soc_id": b"531\n",
    "/sys/devices/soc0/revision": b"2.0\n",
}


def collect(src: Path, prefix: str, entries: dict[str, bytes]) -> None:
    if not src or not src.is_dir():
        return
    for p in sorted(src.rglob("*")):
        if not p.is_file():
            continue
        rel = p.relative_to(src).as_posix()
        entries[f"{prefix.rstrip('/')}/{rel}"] = p.read_bytes()


def pack_zsf1(entries: dict[str, bytes]) -> bytes:
    out = bytearray(b"ZSF1")
    out += struct.pack("<I", len(entries))
    for path in sorted(entries):
        pb = path.encode("utf-8")
        db = entries[path]
        out += struct.pack("<HHI", len(pb), 0, len(db))
        out += pb
        out += db
    return bytes(out)


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--out", type=Path, required=True)
    ap.add_argument("--vendor-config", type=Path)
    ap.add_argument("--odm-config", type=Path)
    ap.add_argument("--persist-registry", type=Path)
    ap.add_argument("--sns-reg-config", type=Path)
    ap.add_argument("--soc0", type=Path)
    args = ap.parse_args()

    entries: dict[str, bytes] = dict(DEFAULT_SOC0)
    if args.soc0:
        collect(args.soc0, "/sys/devices/soc0", entries)
    if args.vendor_config:
        collect(args.vendor_config, "/vendor/etc/sensors/config", entries)
    if args.odm_config:
        collect(args.odm_config, "/odm/etc/sensors/config", entries)
    if args.persist_registry:
        collect(args.persist_registry, "/mnt/vendor/persist/sensors/registry", entries)
    if args.sns_reg_config and args.sns_reg_config.is_file():
        reg_bytes = args.sns_reg_config.read_bytes()
        entries["/vendor/etc/sensors/sns_reg_config"] = reg_bytes
        entries["/system/etc/sensors/sns_reg_config"] = reg_bytes
        entries["/mnt/vendor/persist/sensors/registry/sns_reg_config"] = reg_bytes
        # sensorspd checks this NUL-terminated version stamp before configuring the
        # registry; without it it takes the slow registry-creation path and misses
        # the persist files below on every start.
        match = re.search(rb"(?m)^version=(\d+)\s*$", reg_bytes)
        if match:
            entries["/mnt/vendor/persist/sensors/registry/sns_reg_version"] = b"version=" + match.group(1) + b"\0"
        for name in ("sensors_list.txt", "file1", "file2", "temp.json"):
            entries.setdefault(f"/mnt/vendor/persist/sensors/registry/{name}", b"")

    blob = pack_zsf1(entries)
    args.out.parent.mkdir(parents=True, exist_ok=True)
    args.out.write_bytes(blob)
    print(f"Packed {len(entries)} files ({len(blob)} bytes) into {args.out}")


if __name__ == "__main__":
    main()
