#!/usr/bin/env python3
"""Run the same launch job against synthetic boots in a disposable directory."""
from pathlib import Path
import subprocess
import tempfile

script = Path(__file__).with_name("archive-prev-log.sh").read_text()
with tempfile.TemporaryDirectory() as tmp:
    root = Path(tmp)
    archive = root / "logs"
    # Substitute only the archive root, clock-independent boot ID and sysctl payload.
    script = script.replace("/private/var/db/liuqin-bootlogs", '"$1/logs"')
    script = script.replace("$(/usr/sbin/sysctl -n kern.bootsessionuuid)", "$2")
    script = script.replace("/usr/sbin/sysctl -b kern.unixnu_prev_log", 'cat "$1/blob"').replace("sleep 2", ":")
    def run(boot, header=b"SHPREV01"):
        (root / "blob").write_bytes(header + bytes(8192))
        return subprocess.run(["/bin/sh", "-c", script, "test", tmp, boot], timeout=5).returncode
    for n in range(6):
        assert run(str(n)) == 0
    assert run("5") == 0 and run("6", b"bad") != 0
    assert (archive / "sessions").read_text().splitlines() == ["2", "3", "4", "5"]
    assert sorted(p.stem for p in archive.glob("*.bin")) == ["2", "3", "4", "5"]
    assert (archive / "5.bin").stat().st_mode & 0o077 == 0
    assert not list(archive.glob(".previous.*"))
print("Previous boot archive rotation, retry, permissions and malformed snapshot: PASS")
