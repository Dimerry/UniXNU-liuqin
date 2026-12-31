#!/usr/bin/env python3
"""Host checks of drivers/LiuqinAdreno/GpuLevelPolicy.h: the level the GPU settles at for the loads the tablet has shown."""
import os
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
MAIN = r"""
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "GpuLevelPolicy.h"
// SM8475's levels (PongAdrenoPowerLevels), lowest first
static const uint32_t kMHz[14] = {0, 220, 285, 324, 364, 439, 515, 580, 645, 710, 765, 815, 862, 900};
enum {kTop = 13, kFloor = 5};
static unsigned checks;
static void check(bool ok, const char *what) {++checks; if (!ok) {fprintf(stderr, "FAIL: %s\n", what); exit(1);}}
struct run {unsigned level, highest, changes; uint64_t mean, top_after_us; double busy;};
// One job of `job_us` (as long as it takes at 900 MHz) every `period_us`, from level `start`, for `seconds`; a job that is late starts when
// the one before it is done. The figures are of the second half; top_after_us: when the top level was first asked for.
static struct run play(unsigned start, uint64_t job_us, uint64_t period_us, unsigned seconds, uint64_t window_us) {
    struct lq_gpu_load s;
    memset(&s, 0, sizeof(s));
    struct run r = {start, 0, 0, 0, 0, 0};
    double left = 0, busy = 0, all = 0, sum = 0;
    uint64_t next = 0, now = 0;
    const uint64_t end = (uint64_t)seconds * 1000000;
    while (now < end) {
        uint64_t used = 0;
        for (uint64_t i = 0; i < window_us; i += 10, now += 10) {
            if (job_us && now >= next) {left += job_us * 900.0; next += period_us;}
            if (left > 0) {left -= 10.0 * kMHz[r.level]; used += 10;}
        }
        const unsigned want = lq_gpu_level_next(&s, kMHz, kTop, kFloor, r.level, used * 1000, window_us * 1000);
        check(want >= kFloor && want <= kTop, "within the levels");
        check(want + 1 >= r.level, "down by one level at a time");
        if (now > end / 2) {
            busy += used; all += window_us; sum += kMHz[r.level] * (double)window_us;
            if (want != r.level) ++r.changes;
            if (r.level > r.highest) r.highest = r.level;
        }
        if (want == kTop && !r.top_after_us) r.top_after_us = now;
        r.level = want;
    }
    r.mean = (uint64_t)(sum / all);
    r.busy = busy * 100 / all;
    return r;
}
int main(void) {
    struct lq_touch_start g = {0};
    check(!lq_touch_boost(&g,0,1,96,160,true), "idle");
    check(lq_touch_boost(&g,1,2,96,160,true), "first report");
    check(lq_touch_boost(&g,2,97,96,160,true), "last boosted tick");
    check(!lq_touch_boost(&g,3,98,96,160,true), "drag cannot extend boost");
    check(!lq_touch_boost(&g,4,257,96,160,true), "quiet period not reached");
    check(lq_touch_boost(&g,5,417,96,160,true), "new gesture");
    check(!lq_touch_boost(&g,6,418,96,160,false), "disabled or screen off");
    check(!lq_touch_boost(&g,6,419,96,160,true), "no stale boost");
    for (uint64_t window = 16000; window <= 18000; window += 500) {
        // The desktop of 2026-12-26: 43 frames a second of 8.1 ms at 900 MHz (35 % busy there).
        struct run r = play(kTop, 8100, 23200, 20, window);
        check(r.highest < kTop && r.mean >= 515 && r.mean <= 765, "the desktop's frames leave the top level");
        check(r.busy < 65, "and the GPU still rests between them");
        check(play(kFloor, 8100, 23200, 20, window).highest <= 10, "also when it starts from the floor");
        // A video in the settings page on 2026-12-26: 57 frames a second of 10 ms (57 % busy at 900 MHz).
        r = play(kTop, 10000, 17500, 20, window);
        check(r.mean >= 765 && r.mean <= 862 && r.busy < 70, "a video leaves the top level too");
        // Lighter: 30 frames a second of 3 ms.
        r = play(kTop, 3000, 33300, 20, window);
        check(r.level == kFloor && r.mean == kMHz[kFloor], "a light desktop comes down to the floor");
        // Nothing to do.
        r = play(kTop, 0, 1000, 4, window);
        check(r.level == kFloor && !r.changes, "an idle GPU comes down to the floor and stays there");
        // More than it can do: the top, soon, and it stays there.
        r = play(kFloor, 30000, 25000, 10, window);
        check(r.level == kTop && r.mean == 900 && !r.changes, "a full load keeps the top level");
        check(r.top_after_us <= 5 * window, "and has it within five windows");
        // 60 frames a second of 12 ms at 900 MHz: only the top is fast enough.
        r = play(kFloor, 12000, 16667, 10, window);
        check(r.mean >= 860, "a game that needs the clock gets it");
    }
    check(lq_gpu_level_for(kMHz, kTop, LQ_GPU_INPUT_MHZ) == 9, "input asks for 710 MHz");
    // Without work the GPU goes below its floor, with the new rules alone; input counts only beside work.
    check(!lq_gpu_rests(0, false, 10000000000ull) && !lq_gpu_rests(1, true, 10000000000ull) && !lq_gpu_rests(1, false, 499999999ull) &&
          lq_gpu_rests(1, false, 500000000ull) && (int)LQ_GPU_REST_LEVEL < (int)kFloor, "rest");
    check(lq_gpu_input_counts(0, false, 10000000000ull) && lq_gpu_input_counts(1, true, 0) && lq_gpu_input_counts(2, false, 79999999ull) &&
          !lq_gpu_input_counts(1, false, 80000000ull), "input");
    printf("PASS: %u GPU level checks\n", checks);
    return 0;
}
"""

with tempfile.TemporaryDirectory(prefix='liuqin-gpu-levels-') as directory:
    source, binary = Path(directory, 'main.c'), Path(directory, 'main')
    source.write_text(MAIN)
    subprocess.run([os.environ.get('CC', 'cc'), '-std=c11', '-Wall', '-Wextra', '-Werror', '-O1', '-fsanitize=address,undefined',
                    '-I', str(ROOT / 'drivers/LiuqinAdreno'), str(source), '-o', str(binary)], check=True)
    subprocess.run([str(binary)], check=True, env={**os.environ, 'ASAN_OPTIONS': 'detect_leaks=0'})
