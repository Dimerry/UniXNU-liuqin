#!/usr/bin/env python3
"""Host checks of package/LiuqinDfps.h: guarded VFP-only 60->120 Hz DFPS planner."""
import os
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
MAIN = r"""
#include <stdio.h>
#include <stdlib.h>
#include "LiuqinDfps.h"

static unsigned checks;
static void check(int ok, const char *what) {
    ++checks;
    if (!ok) {
        fprintf(stderr, "FAIL: %s\n", what);
        exit(1);
    }
}

int main(void) {
    // 1. Extended-VFP 60 Hz on shared 120 Hz clock -> switch to 120 Hz (vtotal 6244 -> 3122).
    struct liuqin_dfps_plan p = liuqin_dfps_plan_switch(60000, 1048, 6244, 6244, 6244, 120);
    check(p.action == LIUQIN_DFPS_SWITCH_VFP, "ext-vfp 60->120 switch");
    check(p.to_vtotal == 3122u, "target vtotal is 3122");
    check(p.new_vsync_period == 3122u * 1048u, "new INTF_VSYNC_PERIOD_F0");

    // 2. DSI_TOTAL preserves horizontal total while replacing vertical total.
    uint32_t old_tot = ((6244u - 1u) << 16) | 1047u;
    uint32_t new_tot = liuqin_dfps_dsi_total(old_tot, 3122u);
    check((new_tot >> 16) == 3121u, "dsi total vtotal-1");
    check((new_tot & 0xffffu) == 1047u, "dsi total htotal-1 preserved");

    // 3. Already at 120 Hz -> no-op.
    p = liuqin_dfps_plan_switch(120000, 1048, 3122, 3122, 3122, 120);
    check(p.action == LIUQIN_DFPS_ALREADY_TARGET, "already 120 Hz");

    // 4. 60 Hz with short vtotal (60 Hz pixel clock) -> safe refuse.
    p = liuqin_dfps_plan_switch(60000, 1048, 3122, 3122, 3122, 120);
    check(p.action == LIUQIN_DFPS_REFUSE_CLOCK, "60 Hz clock refused safely");

    // 5. Mismatched dual-DSI links -> safe refuse.
    p = liuqin_dfps_plan_switch(60000, 1048, 6244, 6244, 3122, 120);
    check(p.action == LIUQIN_DFPS_REFUSE_MISMATCH, "link mismatch refused");

    // 6. Disabled target -> no-op.
    p = liuqin_dfps_plan_switch(60000, 1048, 6244, 6244, 6244, 0);
    check(p.action == LIUQIN_DFPS_NOOP_DISABLED, "disabled target no-op");

    // 7. Zero / unknown geometry -> safe refuse.
    p = liuqin_dfps_plan_switch(60000, 0, 6244, 6244, 6244, 120);
    check(p.action == LIUQIN_DFPS_REFUSE_UNKNOWN, "zero htotal refused");

    printf("PASS liuqin dfps: %u checks\n", checks);
    return 0;
}
"""

def main():
    with tempfile.TemporaryDirectory() as td:
        src = Path(td) / 'test.c'
        exe = Path(td) / ('test.exe' if os.name == 'nt' else 'test')
        src.write_text(MAIN)
        cc = 'clang' if os.name != 'nt' else 'gcc'
        subprocess.run([cc, '-O2', '-Wall', '-Wextra', '-I', str(ROOT / 'package'), str(src), '-o', str(exe)], check=True)
        subprocess.run([str(exe)], check=True)

if __name__ == '__main__':
    main()
