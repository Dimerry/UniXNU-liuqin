/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* How much of its highest frequency a hot part may still use, and any part in Low Power Mode: pure rules, shared by ThermalProbe.cpp and scripts/check-heat-limit.py.
 * Nothing on this tablet lowers a clock for heat by itself: on 2026-12-26 a music player's animation kept the processor at 94 to 96
 * degrees for minutes, cores 4 to 6 at their highest 2745 MHz and the GPU around 800 MHz. The temperature is looked at four times a
 * second. The processor was held at 85 degrees first. A screen recording then kept cores 4 to 7 at 45 % of their clock, and WindowServer,
 * which draws every window on one of them, had no time left (0.5.13, reports/installer-runs.md). It is 92 now, near the 90 where Linux
 * starts on this chip; the chip lowers its clocks by itself too, seen at 93. The GPU stays at 85 as in Linux. jcs66/UniXNU-liuqin-ipados27 has a limit too (package/ThermalCap.h), in steps of a fifth of the levels. */
#ifndef LIUQIN_HEAT_LIMIT_H
#define LIUQIN_HEAT_LIMIT_H

#include <stdint.h>

enum {
    HEAT_PERIOD_MS = 250,
    HEAT_CPU_MC = 92000,
    HEAT_GPU_MC = 85000,     /* in start 19 it was 80: the processor beside it kept the GPU at its lowest limit */
    HEAT_FAR_MC = 5000,      /* so much above it the limit falls three steps at a time */
    HEAT_REST_MC = 3000,     /* so much below it the limit may rise again */
    HEAT_ALARM_MC = 105000,  /* the lowest frequency at once; Linux switches the chip off at 110 */
    HEAT_FULL = 1000,        /* per mille of the highest frequency */
    HEAT_LEAST = 400,        /* below that a clock saves little and everything waits */
    HEAT_STEP = 50,
    HEAT_REST_LOOKS = 4,     /* looks in a row below, before one step up */
    HEAT_YIELD_MC = 82000,   /* the GPU's sensor: cores 0 to 6 give way before the GPU has to (heat_limit_yield) */
    HEAT_GPU_HARD_MC = 93000, /* the GPU's own limit goes below HEAT_GPU_KEEP only from here on */
    HEAT_GPU_KEEP = 650,     /* 580 MHz */
};

struct heat_limit { uint32_t pm, cool; };

/* MC is INT32_MIN when the sensors gave nothing: that is not cool. */
static inline void heat_limit_next(struct heat_limit *s, int32_t hold_mc, int32_t mc)
{
    if (mc != INT32_MIN && mc < hold_mc - HEAT_REST_MC) {
        if (s->pm == HEAT_FULL || ++s->cool < HEAT_REST_LOOKS) return;
        s->pm += HEAT_STEP;
        if (s->pm < HEAT_LEAST) s->pm = HEAT_LEAST;
        if (s->pm > HEAT_FULL) s->pm = HEAT_FULL;
    } else if (mc >= HEAT_ALARM_MC) {
        s->pm = 0;
    } else if (mc >= hold_mc && s->pm > HEAT_LEAST) {
        const uint32_t step = mc >= hold_mc + HEAT_FAR_MC ? 3 * HEAT_STEP : HEAT_STEP;
        s->pm -= step;
        if (s->pm < HEAT_LEAST) s->pm = HEAT_LEAST;
    }
    s->cool = 0;
}

/* The highest of the levels LOW to TOP of an ascending list that keeps to the limit, LOW when none does. */
static inline unsigned heat_limit_top(const uint32_t *freq, unsigned low, unsigned top, uint32_t pm)
{
    const uint64_t most = (uint64_t)freq[top] * pm;
    while (top > low && (uint64_t)freq[top] * HEAT_FULL > most) --top;
    return top;
}

/* The temperature that part I (0 to 3 as native_heat_limit_pm) is limited by. Cores 4 to 6 and core 7 are neighbours and warm each other;
 * each by its own sensors, start 19 held the three at 998 MHz while the one ran at 3187. They share the hotter one's. */
static inline int32_t heat_limit_by(unsigned i, const int32_t mc[4])
{
    return i != 1 && i != 2 ? mc[i] : mc[1] > mc[2] ? mc[1] : mc[2];
}

/* What a part may use of the limit PM. Core 7 keeps six tenths of its clock: what everything on the screen waits for runs there, and one core
 * at that clock costs little beside the three others and the GPU. The alarm still takes it all. */
static inline uint32_t heat_limit_allowed(unsigned part, uint32_t pm)
{
    return part == 2 && pm >= HEAT_LEAST && pm < 600 ? 600 : pm;
}

/* The limits of macOS's Low Power Mode: 0 to 3 as native_heat_limit_pm. The small cores do the work for less, so they keep all they have; the
 * others stop where their voltage starts to climb. yzddmr6/onepluspad-2pro-macos cuts its two clusters to 68 and 52 % and the GPU to 31 %. */
static inline uint32_t heat_limit_saver(unsigned part)
{
    return part == 0 ? HEAT_FULL : part == 1 ? 650 : part == 2 ? 600 : 450;
}

/* Who gives way first, with kern.sched_profile 1 and 2. After a start the programs in the background fill all eight cores for two minutes. On
 * 0.5.18 they heated the GPU's sensor to 90 degrees; the GPU, held at 85, went down to 364 MHz, though it was not what made the heat: 19 s
 * after the cores had less to do it was at 73 degrees and had all its clock again. So one more limit follows the GPU's sensor from 82
 * degrees on, and holds only the cores that do the background's work, down to where their voltage is low. The processor's own sensors do not
 * count: they jump past 90 at every burst.
 * What that limit PM leaves to a part. Core 7 and the GPU draw the screen: they do not give way here. */
static inline uint32_t heat_limit_yield(unsigned part, uint32_t pm)
{
    const uint32_t least = part == 0 ? 800 : part == 1 ? 600 : (uint32_t)HEAT_FULL;
    return pm > least ? pm : least;
}

/* What the GPU may use by its limit PM at 85 degrees and another, HARD, at 93. */
static inline uint32_t heat_limit_gpu(uint32_t pm, uint32_t hard)
{
    const uint32_t keep = hard < HEAT_GPU_KEEP ? hard : (uint32_t)HEAT_GPU_KEEP;
    return pm > keep ? pm : keep;
}

#endif /* LIUQIN_HEAT_LIMIT_H */
