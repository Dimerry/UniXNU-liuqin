#!/usr/bin/env python3
"""Host checks of package/HeatLimit.h: what the limit does to a processor that heats up as the tablet's did on 2026-12-26."""
import os
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
MAIN = r"""
#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include "HeatLimit.h"
static unsigned checks;
static void check(bool ok, const char *what) {++checks; if (!ok) {fprintf(stderr, "FAIL: %s\n", what); exit(1);}}
// Cores 4 to 6 as a list of their size; the GPU's levels by number, the first unused (PongAdrenoPowerLevels).
static const uint32_t kCpu[] = {633600, 768000, 883200, 998400, 1113600, 1228800, 1344000, 1478400, 1593600, 1728000, 1843200, 1958400,
                                2073600, 2169600, 2284800, 2400000, 2515200, 2630400, 2745600};
enum {kTop = sizeof(kCpu) / sizeof(kCpu[0]) - 1};
static const uint32_t kGpu[14] = {0, 220, 285, 324, 364, 439, 515, 580, 645, 710, 765, 815, 862, 900};

// Two bodies: the core, which follows its power within about a second, on the tablet, which takes minutes. HOT is what the core comes to
// at the highest frequency; the power goes with the frequency and the square of the voltage, 0.6 at the lowest to 1 at the highest.
struct run {double end, highest, mean_pm; uint32_t least; unsigned changes;};
static struct run play(struct heat_limit *s, double start, double hot, double load, unsigned seconds) {
    const double room = 30;
    double body = room + (start - room) * 0.6, core = start, sum = 0;
    struct run r = {0, 0, 0, HEAT_FULL, 0};
    const unsigned looks = seconds * 1000 / HEAT_PERIOD_MS;
    for (unsigned i = 0; i < looks; ++i) {
        const uint32_t before = s->pm;
        heat_limit_next(s, HEAT_CPU_MC, (int32_t)(core * 1000));
        const double f = kCpu[heat_limit_top(kCpu, 0, kTop, s->pm)] / (double)kCpu[kTop], v = 0.5 + 0.5 * f;
        const double power = load * f * v * v, dt = HEAT_PERIOD_MS / 1000.0;
        core += (body + (hot - room) * 0.4 * power - core) * (1 - exp(-dt / 1.0));
        body += (room + (hot - room) * 0.6 * power - body) * (1 - exp(-dt / 90.0));
        if (core > r.highest) r.highest = core;
        if (i >= looks / 2) {
            sum += s->pm;
            r.changes += s->pm != before;
            if (s->pm < r.least) r.least = s->pm;
            if (core > r.end) r.end = core;   // the highest of the second half
        }
    }
    r.mean_pm = sum / (looks - looks / 2);
    return r;
}

// The two minutes after signing in on 0.5.18 (2027-01-01): eight full cores, the GPU a third busy. Watts at the highest clock are estimates,
// fitted to that log: 88 to 90 degrees at the GPU's sensor with cores 4 to 7 at 600 to 700 per mille, 73 with two cores' work.
struct boot {double gpu, gpu_mhz, work;};
static struct boot after_start(int rules) {
    struct heat_limit cpu = {HEAT_FULL, 0}, gpu = {HEAT_FULL, 0}, yield = {HEAT_FULL, 0}, hard = {HEAT_FULL, 0};
    double body = 60, sense = 72;
    struct boot r = {0, 0, 0};
    const unsigned looks = 150000 / HEAT_PERIOD_MS;
    for (unsigned i = 0; i < looks; ++i) {
        heat_limit_next(&cpu, HEAT_CPU_MC, (int32_t)((sense + 4) * 1000));
        heat_limit_next(&gpu, HEAT_GPU_MC, (int32_t)(sense * 1000));
        heat_limit_next(&yield, HEAT_YIELD_MC, (int32_t)(sense * 1000));
        heat_limit_next(&hard, HEAT_GPU_HARD_MC, (int32_t)(sense * 1000));
        double watts = 0, share[4];
        static const double most[4] = {1.6, 4.2, 3.0, 4.5}, rate[3] = {1.2, 6, 3.5};   // of a group, and its work
        for (unsigned p = 0; p < 4; ++p) {
            uint32_t pm = p == 0 ? HEAT_FULL : p == 3 ? gpu.pm : heat_limit_allowed(p, cpu.pm);
            if (rules && p == 3) pm = heat_limit_gpu(pm, hard.pm);
            if (rules && heat_limit_yield(p, yield.pm) < pm) pm = heat_limit_yield(p, yield.pm);
            share[p] = pm / 1000.0;
            const double v = 0.5 + 0.5 * share[p];
            watts += most[p] * share[p] * v * v * (p == 3 ? 0.35 / (share[p] > 0.35 ? share[p] : 0.35) : 1);
            if (p < 3) r.work += share[p] * rate[p];
        }
        const double dt = HEAT_PERIOD_MS / 1000.0;
        sense += (body + 3.4 * watts - sense) * (1 - exp(-dt / 2.0));
        body += (40 + 5.6 * watts - body) * (1 - exp(-dt / 60.0));
        if (i >= looks / 2) {r.gpu += sense / (looks - looks / 2); r.gpu_mhz += 900 * share[3] / (looks - looks / 2);}
    }
    return r;
}

int main(void) {
    struct heat_limit s = {HEAT_FULL, 0};
    struct run r = play(&s, 95, 95, 1, 600);
    printf("95 degrees without a limit: %.1f at most later, %.0f per mille in the mean, %u at least, %.1f changes a minute\n", r.end,
           r.mean_pm, r.least, r.changes / 5.0);
    check(r.end <= HEAT_CPU_MC / 1000 + 2 && r.mean_pm >= 700 && r.least >= HEAT_LEAST && r.changes <= 5 * 30, "held near the limit without falling to the least");
    r = play(&s, 60, 60, 0.3, 60);
    check(s.pm == HEAT_FULL, "everything again when it is cool");

    s = (struct heat_limit){HEAT_FULL, 0};
    r = play(&s, 45, 80, 1, 600);
    check(r.least == HEAT_FULL && r.highest < 85, "nothing below the limit");
    r = play(&s, 90, 130, 1, 600);
    printf("130 degrees without a limit: %.1f at most later, %u per mille at least\n", r.end, r.least);
    check(r.end < 95, "a load that would pass the alarm stays below it");

    check(heat_limit_allowed(2, 400) == 600 && heat_limit_allowed(2, 700) == 700 && heat_limit_allowed(2, 0) == 0 && heat_limit_allowed(1, 400) == 400 &&
          heat_limit_allowed(3, 400) == 400, "core 7 keeps six tenths until the alarm");

    // Look by look.
    s = (struct heat_limit){HEAT_FULL, 0};
    heat_limit_next(&s, 85000, 84999); check(s.pm == 1000, "below");
    heat_limit_next(&s, 85000, 85000); check(s.pm == 950, "at the limit one step");
    heat_limit_next(&s, 85000, 90000); check(s.pm == 800, "far above three");
    heat_limit_next(&s, 85000, INT32_MIN); check(s.pm == 800, "no reading changes nothing");
    for (unsigned i = 0; i < 100; ++i) heat_limit_next(&s, 85000, INT32_MIN);
    check(s.pm == 800, "and is not cool");
    for (unsigned i = 0; i < 100; ++i) heat_limit_next(&s, 85000, 82000);
    check(s.pm == 800, "between the two it stays");
    for (unsigned i = 0; i < 3; ++i) heat_limit_next(&s, 85000, 81999);
    heat_limit_next(&s, 85000, 82000);
    for (unsigned i = 0; i < 3; ++i) heat_limit_next(&s, 85000, 81999);
    check(s.pm == 800, "a warm look between starts the count again");
    heat_limit_next(&s, 85000, 81999); check(s.pm == 850, "one step up after four");
    for (unsigned i = 0; i < 100; ++i) heat_limit_next(&s, 85000, 95000);
    check(s.pm == HEAT_LEAST, "not below the least");
    heat_limit_next(&s, 85000, 105000); check(s.pm == 0, "the alarm");
    heat_limit_next(&s, 85000, 90000); check(s.pm == 0, "holds while it is hot");
    for (unsigned i = 0; i < 4; ++i) heat_limit_next(&s, 85000, 70000);
    check(s.pm == HEAT_LEAST, "and ends at the least");
    for (unsigned i = 0; i < 12 * 4; ++i) heat_limit_next(&s, 85000, 70000);
    check(s.pm == HEAT_FULL, "12 s from there to everything");

    check(heat_limit_top(kCpu, 0, kTop, 1000) == kTop && heat_limit_top(kCpu, 0, kTop, 0) == 0, "the ends of the list");
    check(kCpu[heat_limit_top(kCpu, 0, kTop, 800)] == 2169600, "the highest that keeps to it");
    check(heat_limit_top(kGpu, 1, 13, 1000) == 13 && heat_limit_top(kGpu, 1, 13, 0) == 1, "the GPU has no level 0");
    check(kGpu[heat_limit_top(kGpu, 1, 13, HEAT_LEAST)] == 324, "its least");
    check(heat_limit_top(kCpu, 0, 0, 0) == 0, "a list of one");

    // Whose temperature counts: the two groups of big cores share the hotter one's, the small cores and the GPU have their own.
    const int32_t mc[4] = {70000, 80000, 89000, 60000}, other[4] = {70000, 88000, INT32_MIN, 60000};
    check(heat_limit_by(0, mc) == 70000 && heat_limit_by(3, mc) == 60000, "their own");
    check(heat_limit_by(1, mc) == 89000 && heat_limit_by(2, mc) == 89000, "the neighbour's");
    check(heat_limit_by(1, other) == 88000 && heat_limit_by(2, other) == 88000, "the one that has a reading");

    // The background gives way before the picture (kern.sched_profile 1 and 2).
    check(heat_limit_yield(0, 400) == 800 && heat_limit_yield(1, 400) == 600 && heat_limit_yield(1, 850) == 850, "cores 0 to 6 give way, to a point");
    check(heat_limit_yield(2, 400) == HEAT_FULL && heat_limit_yield(3, 0) == HEAT_FULL, "core 7 and the GPU do not");
    check(heat_limit_gpu(400, 1000) == 650 && heat_limit_gpu(900, 1000) == 900 && heat_limit_gpu(400, 500) == 500 && heat_limit_gpu(0, 0) == 0,
          "the GPU keeps 580 MHz up to 93 degrees, and nothing at the alarm");
    const struct boot old = after_start(0), now = after_start(1);
    printf("a start's first 150 s, eight busy cores: GPU %.0f MHz at %.1f degrees before, %.0f at %.1f now; the cores' work %.0f %% of before\n",
           old.gpu_mhz, old.gpu, now.gpu_mhz, now.gpu, now.work / old.work * 100);
    // The processor limit stays at 85 degrees here (upstream 92): the old rules no longer starve the GPU so far, so check the new
    // ones keep it at least as high without more heat or less core work.
    check(now.gpu_mhz >= old.gpu_mhz && now.gpu_mhz >= 580 && now.gpu <= old.gpu + 1.5 && now.work >= old.work * 0.8, "a start");
    printf("PASS heat limit: %u checks\n", checks);
    return 0;
}
"""


def main():
    with tempfile.TemporaryDirectory() as work:
        source = Path(work, 'main.c')
        source.write_text(MAIN)
        for compiler, language in (('cc', ['-std=c11']), ('c++', ['-std=c++17', '-x', 'c++', '-Wno-missing-field-initializers'])):
            if compiler == 'c++':
                # The kernel's side is C++: the header has to compile there too.
                source = Path(work, 'main.cpp')
                source.write_text('#include "HeatLimit.h"\nint main() {heat_limit s = {HEAT_FULL, 0}; heat_limit_next(&s, 1, 0);}\n')
            subprocess.run([os.environ.get('CC' if compiler == 'cc' else 'CXX', compiler), *language, '-Wall', '-Wextra', '-Werror',
                            '-I', str(ROOT / 'package'), str(source), '-lm', '-o', str(Path(work, compiler))], check=True)
            subprocess.run([str(Path(work, compiler))], check=True)


if __name__ == '__main__':
    main()
