#!/usr/bin/env python3
"""用合成 GLINK 帧验证 liuqin 的充电属性、限流所有权和状态转换。"""
import os
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
with tempfile.TemporaryDirectory() as folder:
    binary = Path(folder, "battery")
    subprocess.run(
        [os.environ.get("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror",
         "-fsanitize=undefined", "-fno-sanitize-recover=all", "-I", ROOT / "package",
         ROOT / "package/tests/liuqin_battery_host.c", ROOT / "package/ShengBattmgr.c", "-o", binary],
        check=True,
    )
    subprocess.run([binary], check=True)
