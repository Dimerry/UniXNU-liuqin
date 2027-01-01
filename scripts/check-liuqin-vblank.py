#!/usr/bin/env python3
"""Host checks of package/LiuqinExtVblank.h internal INTF1 VBlank math."""
import os
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
MAIN = r"""
#include <stdio.h>
#include "LiuqinExtVblank.h"

static unsigned failed, checks;
#define CHECK(x) do { ++checks; if (!(x)) { ++failed; printf("FAIL: line %d: %s\n", __LINE__, #x); } } while (0)

int main(void) {
    /* Real CSOT panel values measured on liuqin 0.4.11 boot_dfps.log */
    CHECK(lq_int_vtotal(0x1c00002u, 1398656u) == 3122u);
    CHECK(lq_int_vtotal(0x1c00002u, 2797312u) == 6244u);
    CHECK(lq_int_vtotal(0u, 1398656u) == 0u);
    CHECK(lq_int_vtotal(0x1c00002u, 0u) == 0u);
    CHECK(lq_int_vtotal(0x1c00002u, 448u * 599u) == 0u);
    CHECK(lq_int_vtotal(0x1c00002u, 448u * 16385u) == 0u);

    CHECK(lq_int_frame_ns_from_hz(120u) == 8333333u);
    CHECK(lq_int_frame_ns_from_hz(60u) == 16666666u);
    CHECK(lq_int_frame_ns_from_hz(0u) == 16666667u);
    CHECK(lq_int_frame_ns_from_hz(23u) == 16666667u);
    CHECK(lq_int_frame_ns_from_hz(241u) == 16666667u);
    CHECK(lq_int_frame_ns_from_hz(999u) == 16666667u);

    const uint32_t frame_ns = lq_int_frame_ns_from_hz(120u);
    CHECK(lq_ext_since_vsync_ns(0u, 3122u, frame_ns) == 0u);
    CHECK(lq_ext_since_vsync_ns(1561u, 3122u, frame_ns) == 4166666u);
    CHECK(lq_ext_since_vsync_ns(3122u, 3122u, frame_ns) < frame_ns);
    CHECK(lq_ext_since_vsync_ns(9999u, 3122u, frame_ns) < frame_ns);
    CHECK(lq_ext_since_vsync_ns(100u, 0u, frame_ns) == 0u);

    CHECK(lq_ext_wait_ns(0u, frame_ns) == frame_ns + LQ_EXT_VBLANK_LATE_NS);
    CHECK(lq_ext_wait_ns(frame_ns, frame_ns) == LQ_EXT_VBLANK_LATE_NS);
    CHECK(lq_ext_wait_ns(frame_ns + 500000u, frame_ns) == LQ_EXT_VBLANK_LATE_NS);

    if (!failed) printf("PASS: %u liuqin vblank checks\n", checks);
    return failed != 0;
}
"""

with tempfile.TemporaryDirectory(prefix='liuqin-vblank-') as directory:
    source, binary = Path(directory, 'main.c'), Path(directory, 'main')
    source.write_text(MAIN, encoding='utf-8')
    cc = os.environ.get('CC') or 'cc'
    flags = ['-std=c11', '-Wall', '-Wextra', '-Werror', '-I', str(ROOT / 'package')]
    asan = ['-fsanitize=address,undefined']
    try:
        subprocess.run([cc, *flags, *asan, str(source), '-o', str(binary)], check=True)
    except subprocess.CalledProcessError:
        if os.name == 'nt':
            subprocess.run([cc, *flags, str(source), '-o', str(binary)], check=True)
        else:
            raise
    subprocess.run([str(binary)], check=True)
