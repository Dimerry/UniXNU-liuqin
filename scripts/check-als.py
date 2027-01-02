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
#include <string.h>
#include "QcomQshAls.h"

static unsigned checks, failed;
#define CHECK(x) do { ++checks; if (!(x)) { ++failed; fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #x); } } while (0)

static int32_t fixed_from_mnits(uint32_t mnits) {
    return (int32_t)(((uint64_t)mnits << 16) / 1000u);
}

int main(void) {
    /* Brightness curve anchors (lux anchors at 70% of the old values) and
       interpolation. */
    CHECK(sheng_als_curve_mnits(0u) == SHENG_ALS_MIN_MILLINITS);
    CHECK(SHENG_ALS_MIN_MILLINITS == 12000u);
    CHECK(sheng_als_curve_mnits(7000u) == 30000u);
    CHECK(sheng_als_curve_mnits(35000u) == 80000u);
    CHECK(sheng_als_curve_mnits(105000u) == 140000u);
    CHECK(sheng_als_curve_mnits(350000u) == 240000u);
    CHECK(sheng_als_curve_mnits(1400000u) == 360000u);
    CHECK(sheng_als_curve_mnits(7000000u) == 500000u);
    CHECK(sheng_als_curve_mnits(10000000u) == 500000u);
    CHECK(sheng_als_curve_mnits(100000000u) == 500000u);
    CHECK(sheng_als_curve_mnits(3500u) == 21000u);
    CHECK(sheng_als_curve_mnits(10000u) == 35357u);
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
    CHECK(target == 35357u && nits == fixed_from_mnits(35357u));
    sheng_als_ctrl_commit(&c, target);
    CHECK(sheng_als_ctrl_step(&c, 10000u, 250u, &nits, &target) == 0);

    /* If the backlight rejects a request (no commit), the next tick offers it again. */
    sheng_als_ctrl_init(&c);
    CHECK(sheng_als_ctrl_step(&c, 10000u, 0u, &nits, &target) == 1 && target == 35357u);
    CHECK(sheng_als_ctrl_step(&c, 10000u, 250u, &nits, &target) == 1 && target == 35357u);

    /* Brightening uses alpha 1/4 per tick and converges without overshooting. */
    sheng_als_ctrl_init(&c);
    CHECK(sheng_als_ctrl_step(&c, 10000u, 0u, &nits, &target) == 1);
    sheng_als_ctrl_commit(&c, target);
    CHECK(sheng_als_ctrl_step(&c, 150000u, 250u, &nits, &target) == 1);
    CHECK(target == 66110u && nits == fixed_from_mnits(66110u));
    sheng_als_ctrl_commit(&c, target);
    uint32_t previous = target;
    for (unsigned i = 0; i < 100u; ++i) {
        const int emitted = sheng_als_ctrl_step(&c, 150000u, 500u + 250u * i, &nits, &target);
        if (emitted) {
            CHECK(target >= previous && target <= 158367u);
            previous = target;
            sheng_als_ctrl_commit(&c, target);
        }
        CHECK(c.smoothed_mnits <= 158367u);
    }
    CHECK(c.smoothed_mnits == 158367u && previous <= 158367u && 158367u - previous < (previous * 8u) / 100u);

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
    CHECK(sheng_als_ctrl_step(&c, 7000u, 0u, &nits, &target) == 1);
    sheng_als_ctrl_commit(&c, target);
    for (unsigned i = 0; i < 100u; ++i) CHECK(sheng_als_ctrl_step(&c, 8120u, 250u + 250u * i, &nits, &target) == 0);
    CHECK(c.smoothed_mnits == 32000u && c.last_target_mnits == 30000u);
    for (unsigned i = 0; i < 100u && c.smoothed_mnits < 33000u; ++i) {
        const int emitted = sheng_als_ctrl_step(&c, 8680u, 30000u + 250u * i, &nits, &target);
        if (emitted) {
            CHECK(target == 33000u);
            sheng_als_ctrl_commit(&c, target);
        }
    }
    CHECK(c.smoothed_mnits == 33000u && c.last_target_mnits == 33000u);

    /* The backwards-compatible helper commits immediately. */
    sheng_als_ctrl_init(&c);
    CHECK(sheng_als_ctrl_sample(&c, 10000u, 0u, &nits) == 1 && c.last_target_mnits == 35357u);

    /* Re-enabling after a long dark period must snap to the current light, not the
       stale smoothed value: resetting initialized/last_target (as SlpiProbe does)
       makes the first step emit the exact curve value. */
    sheng_als_ctrl_init(&c);
    CHECK(sheng_als_ctrl_step(&c, 0u, 0u, &nits, &target) == 1 && target == SHENG_ALS_MIN_MILLINITS);
    sheng_als_ctrl_commit(&c, target);
    c.initialized = 0;
    c.last_target_mnits = 0u;
    CHECK(sheng_als_ctrl_step(&c, 150000u, 1000000u, &nits, &target) == 1 && target == 158367u);
    CHECK(nits == fixed_from_mnits(158367u) && c.smoothed_mnits == 158367u);

    /* Manual calibration: a point overrides the default curve at its lux and
       interpolates linearly between its neighbours. */
    ShengAlsCalibration cal;
    sheng_als_cal_init(&cal);
    CHECK(sheng_als_curve_mnits_with_cal(&cal, 10000u) == 35357u);
    CHECK(sheng_als_cal_add(&cal, 10000u, 60000u) == 0 && cal.count == 1u);
    CHECK(sheng_als_curve_mnits_with_cal(&cal, 10000u) == 60000u);
    CHECK(sheng_als_curve_mnits_with_cal(&cal, 7000u) == 30000u);
    CHECK(sheng_als_curve_mnits_with_cal(&cal, 35000u) == 80000u);
    CHECK(sheng_als_curve_mnits_with_cal(&cal, 8500u) == 45000u);
    CHECK(sheng_als_cal_add(&cal, 10500u, 70000u) == 0 && cal.count == 1u);
    CHECK(cal.points[0].mlux == 10500u && cal.points[0].mnits == 70000u);
    for (uint32_t i = 1u; i <= 8u; ++i) {
        CHECK(sheng_als_cal_add(&cal, 200000u * i, 120000u + i * 1000u) == 0);
    }
    CHECK(cal.count == SHENG_ALS_CAL_POINTS);
    for (unsigned i = 1u; i < cal.count; ++i) CHECK(cal.points[i - 1u].mlux < cal.points[i].mlux);

    /* Persistence text round trip and validation. */
    sheng_als_cal_init(&cal);
    CHECK(sheng_als_cal_add(&cal, 10000u, 60000u) == 0);
    CHECK(sheng_als_cal_add(&cal, 200000u, 150000u) == 0);
    char text[SHENG_ALS_CAL_TEXT_CAP];
    const int len = sheng_als_cal_to_text(&cal, text, sizeof text);
    CHECK(len == (int)strlen("10000:60000;200000:150000"));
    CHECK(!strcmp(text, "10000:60000;200000:150000"));
    ShengAlsCalibration parsed;
    CHECK(sheng_als_cal_from_text(&parsed, text) == 0);
    CHECK(parsed.count == 2u && parsed.points[0].mlux == 10000u && parsed.points[0].mnits == 60000u &&
          parsed.points[1].mlux == 200000u && parsed.points[1].mnits == 150000u);
    char text2[SHENG_ALS_CAL_TEXT_CAP];
    CHECK(sheng_als_cal_to_text(&parsed, text2, sizeof text2) == len && !strcmp(text, text2));
    CHECK(sheng_als_cal_from_text(&parsed, "") == 0 && parsed.count == 0u);
    CHECK(sheng_als_cal_from_text(&parsed, "10000:60000;bad") != 0);
    CHECK(sheng_als_cal_from_text(&parsed, "10000:100") != 0);
    CHECK(sheng_als_cal_to_text(&cal, text, 4u) == -1);

    /* Controller uses the loaded calibration point. */
    sheng_als_ctrl_init(&c);
    CHECK(sheng_als_ctrl_step_cal(&c, &cal, 10000u, 0u, &nits, &target) == 1 && target == 60000u);
    CHECK(nits == fixed_from_mnits(60000u));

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
