#!/usr/bin/env python3
"""Host checks of package/ThermalProbe.h SM8475 TSENS sensor group mapping (sm8450.dtsi)."""
import os
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
MAIN = r"""
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include "ThermalProbe.h"

static unsigned checks;
static void check(bool ok, const char *what) {
    ++checks;
    if (!ok) {
        fprintf(stderr, "FAIL: %s\n", what);
        exit(1);
    }
}

int main(void) {
    /* Verify tsens0 (0x0c263000): aoss0, cpuss[1..4], cpu4..6[5..10], cpu7[11..13], gpu[14..15]. */
    check(thermal_group_of[0][0] == THERMAL_GROUP_OTHER, "tsens0[0]=aoss0");
    for (unsigned s = 1; s <= 4; ++s) check(thermal_group_of[0][s] == THERMAL_GROUP_CPUSS, "tsens0[1..4]=cpuss");
    for (unsigned s = 5; s <= 10; ++s) check(thermal_group_of[0][s] == THERMAL_GROUP_CPU_D1, "tsens0[5..10]=cpu4-6");
    for (unsigned s = 11; s <= 13; ++s) check(thermal_group_of[0][s] == THERMAL_GROUP_CPU_D2, "tsens0[11..13]=cpu7");
    for (unsigned s = 14; s <= 15; ++s) check(thermal_group_of[0][s] == THERMAL_GROUP_GPU, "tsens0[14..15]=gpu");

    /* Verify tsens1 (0x0c265000): aoss1, cpu0..3[1..4], cdsp/video/mem[5..9], modem[10..13], camera[14..15]. */
    check(thermal_group_of[1][0] == THERMAL_GROUP_OTHER, "tsens1[0]=aoss1");
    for (unsigned s = 1; s <= 4; ++s) check(thermal_group_of[1][s] == THERMAL_GROUP_CPU_D0, "tsens1[1..4]=cpu0-3");
    for (unsigned s = 5; s <= 9; ++s) check(thermal_group_of[1][s] == THERMAL_GROUP_OTHER, "tsens1[5..9]=other");
    for (unsigned s = 10; s <= 13; ++s) check(thermal_group_of[1][s] == THERMAL_GROUP_MODEM, "tsens1[10..13]=modem");
    for (unsigned s = 14; s <= 15; ++s) check(thermal_group_of[1][s] == THERMAL_GROUP_OTHER, "tsens1[14..15]=camera");

    /* End-to-end thermal_groups() isolation check: hot GPU (tsens0[14]) must NOT bleed into cpu7 (CPU_D2). */
    int32_t mc[THERMAL_CONTROLLERS][THERMAL_SENSORS];
    for (unsigned c = 0; c < THERMAL_CONTROLLERS; ++c)
        for (unsigned s = 0; s < THERMAL_SENSORS; ++s)
            mc[c][s] = 40000;
    mc[0][14] = 95000; /* gpu-top */
    mc[0][11] = 72000; /* cpu7-top */
    mc[0][5]  = 68000; /* cpu4-top */
    mc[1][1]  = 55000; /* cpu0 */
    int32_t out[THERMAL_GROUPS];
    thermal_groups(mc, out);
    check(out[THERMAL_GROUP_GPU] == 95000, "GPU reads tsens0[14]");
    check(out[THERMAL_GROUP_CPU_D2] == 72000, "cpu7 isolated from GPU");
    check(out[THERMAL_GROUP_CPU_D1] == 68000, "cpu4-6 isolated from cpu7");
    check(out[THERMAL_GROUP_CPU_D0] == 55000, "cpu0-3 reads tsens1[1]");

    printf("PASS thermal map: %u checks\n", checks);
    return 0;
}
"""

def main():
    with tempfile.TemporaryDirectory(prefix='liuqin-thermal-map-') as work:
        src = Path(work, 'main.c')
        src.write_text(MAIN)
        out = Path(work, 'main')
        subprocess.run([os.environ.get('CC', 'cc'), '-std=c11', '-Wall', '-Wextra', '-Werror',
                        '-I', str(ROOT / 'package'), str(src), '-o', str(out)], check=True)
        subprocess.run([str(out)], check=True)

if __name__ == '__main__':
    main()
