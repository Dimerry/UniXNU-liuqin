#!/usr/bin/env python3
"""Host checks of the SLPI ambient-light auto-brightness controller in package/QcomQshAls.h."""
import os
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
program = r'''
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include "QcomQshAls.h"

static unsigned checks, failed;
#define CHECK(x) do { ++checks; if (!(x)) { ++failed; fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #x); } } while (0)

static int32_t fixed_from_mnits(uint32_t mnits) {
    return (int32_t)(((uint64_t)mnits << 16) / 1000u);
}

int main(void) {
    /* Piecewise curve anchors and interpolation. */
    CHECK(sheng_als_curve_mnits(0u) == SHENG_ALS_MIN_MILLINITS);
    CHECK(sheng_als_curve_mnits(10000u) == 30000u);
    CHECK(sheng_als_curve_mnits(50000u) == 80000u);
    CHECK(sheng_als_curve_mnits(150000u) == 140000u);
    CHECK(sheng_als_curve_mnits(500000u) == 240000u);
    CHECK(sheng_als_curve_mnits(2000000u) == 360000u);
    CHECK(sheng_als_curve_mnits(10000000u) == 500000u);
    CHECK(sheng_als_curve_mnits(100000000u) == 500000u);
    CHECK(sheng_als_curve_mnits(5000u) == 15677u);
    uint32_t last = 0u;
    for (uint32_t mlux = 0u; mlux <= 100000000u; mlux = mlux ? mlux * 2u : 1u) {
        const uint32_t now = sheng_als_curve_mnits(mlux);
        CHECK(now >= last && now >= SHENG_ALS_MIN_MILLINITS && now <= SHENG_ALS_MAX_NITS * 1000u);
        last = now;
        if (mlux > 100000000u / 2u) break;
    }

    /* First sample snaps to the curve and asks for a brightness update; committing
       the same target makes a repeated tick silent. */
    ShengAlsController c;
    int32_t nits = 0;
    uint32_t target = 0u;
    sheng_als_ctrl_init(&c);
    CHECK(sheng_als_ctrl_step(&c, 10000u, 0u, &nits, &target) == 1);
    CHECK(target == 30000u && nits == fixed_from_mnits(30000u));
    sheng_als_ctrl_commit(&c, target);
    CHECK(sheng_als_ctrl_step(&c, 10000u, 250u, &nits, &target) == 0);

    /* If the backlight rejects a request (no commit), the next tick offers it again. */
    sheng_als_ctrl_init(&c);
    CHECK(sheng_als_ctrl_step(&c, 10000u, 0u, &nits, &target) == 1 && target == 30000u);
    CHECK(sheng_als_ctrl_step(&c, 10000u, 250u, &nits, &target) == 1 && target == 30000u);

    /* Brightening uses alpha 1/4 per tick and converges without overshooting. */
    sheng_als_ctrl_init(&c);
    CHECK(sheng_als_ctrl_step(&c, 10000u, 0u, &nits, &target) == 1);
    sheng_als_ctrl_commit(&c, target);
    CHECK(sheng_als_ctrl_step(&c, 150000u, 250u, &nits, &target) == 1);
    CHECK(target == 57500u && nits == fixed_from_mnits(57500u));
    sheng_als_ctrl_commit(&c, target);
    uint32_t previous = target;
    for (unsigned i = 0; i < 100u; ++i) {
        const int emitted = sheng_als_ctrl_step(&c, 150000u, 500u + 250u * i, &nits, &target);
        if (emitted) {
            CHECK(target >= previous && target <= 140000u);
            previous = target;
            sheng_als_ctrl_commit(&c, target);
        }
        CHECK(c.smoothed_mnits <= 140000u);
    }
    CHECK(c.smoothed_mnits == 140000u && previous <= 140000u && 140000u - previous < (previous * 8u) / 100u);

    /* Dimming uses alpha 1/8 per tick and also reaches the bottom without stalling. */
    sheng_als_ctrl_init(&c);
    CHECK(sheng_als_ctrl_step(&c, 10000000u, 0u, &nits, &target) == 1);
    sheng_als_ctrl_commit(&c, target);
    CHECK(target == 500000u);
    previous = target;
    for (unsigned i = 0; i < 150u; ++i) {
        const int emitted = sheng_als_ctrl_step(&c, 0u, 250u + 250u * i, &nits, &target);
        if (emitted) {
            CHECK(target <= previous && target >= SHENG_ALS_MIN_MILLINITS);
            previous = target;
            sheng_als_ctrl_commit(&c, target);
        }
        CHECK(c.smoothed_mnits >= SHENG_ALS_MIN_MILLINITS);
    }
    CHECK(c.smoothed_mnits == SHENG_ALS_MIN_MILLINITS && previous >= SHENG_ALS_MIN_MILLINITS &&
          previous - SHENG_ALS_MIN_MILLINITS < 3000u);

    /* The 8% / 10% commit thresholds and their 3-nit floor: 32 nits is within
       3000 mnits of the 30-nit target and stays quiet, 33 nits is not. */
    sheng_als_ctrl_init(&c);
    CHECK(sheng_als_ctrl_step(&c, 10000u, 0u, &nits, &target) == 1);
    sheng_als_ctrl_commit(&c, target);
    for (unsigned i = 0; i < 100u; ++i) CHECK(sheng_als_ctrl_step(&c, 11600u, 250u + 250u * i, &nits, &target) == 0);
    CHECK(c.smoothed_mnits == 32000u && c.last_target_mnits == 30000u);
    for (unsigned i = 0; i < 100u && c.smoothed_mnits < 33000u; ++i) {
        const int emitted = sheng_als_ctrl_step(&c, 12400u, 30000u + 250u * i, &nits, &target);
        if (emitted) {
            CHECK(target == 33000u);
            sheng_als_ctrl_commit(&c, target);
        }
    }
    CHECK(c.smoothed_mnits == 33000u && c.last_target_mnits == 33000u);

    /* The backwards-compatible helper commits immediately. */
    sheng_als_ctrl_init(&c);
    CHECK(sheng_als_ctrl_sample(&c, 10000u, 0u, &nits) == 1 && c.last_target_mnits == 30000u);

    /* Re-enabling after a long dark period must snap to the current light, not the
       stale smoothed value: resetting initialized/last_target (as SlpiProbe does)
       makes the first step emit the exact curve value. */
    sheng_als_ctrl_init(&c);
    CHECK(sheng_als_ctrl_step(&c, 0u, 0u, &nits, &target) == 1 && target == SHENG_ALS_MIN_MILLINITS);
    sheng_als_ctrl_commit(&c, target);
    c.initialized = 0;
    c.last_target_mnits = 0u;
    CHECK(sheng_als_ctrl_step(&c, 150000u, 1000000u, &nits, &target) == 1 && target == 140000u);
    CHECK(nits == fixed_from_mnits(140000u) && c.smoothed_mnits == 140000u);

    if (!failed) printf("PASS auto-brightness controller: %u checks\n", checks);
    return failed != 0;
}
'''
with tempfile.TemporaryDirectory() as directory:
    path = Path(directory) / 'als.cpp'
    path.write_text(program)
    out = Path(directory) / 'als'
    subprocess.run([os.environ.get('CXX', 'c++'), '-std=c++17', '-O2', '-Wall', '-Wextra', '-Werror',
                    '-I', str(ROOT / 'package'), str(path), '-o', str(out)], check=True)
    subprocess.run([str(out)], check=True)
