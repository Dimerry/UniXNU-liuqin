/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Which frequency each group of the SM8475's cores gets next (cores 0-3 A510, 4-6 A710, 7 X2), and its shared L3: pure rules, used by
 * CpuFreqProbe.cpp and tried by scripts/check-cpu-levels.py.
 *
 * The rules before (kern.sched_profile=0) are UniXNU-sheng's, set for the SM8550. They hold cores 4 to 7 at half their highest clock while
 * anything runs, and at the highest for a second after each touch or key, however little there is to do. Power goes with the clock and the square
 * of the voltage, and the chip says itself which voltage each level takes (the EPSS table at 0x200, Linux's reg_volt_lut). So the levels
 * here are named by what they cost on the tablet at hand:
 *   ease    the highest level whose voltage squared is at most 1.15 times the lowest one's: work done here costs little more than work
 *           done slower. The floor while frames are drawn or somebody touches the screen.
 *   brisk   the highest at most 2 times it: what the start of an input gets, and the first window that finds a core full. The floor of the
 *           large cores while an external display gets frames, too: one thread of WindowServer then draws for both, one after the other, and
 *           what it does not finish in time is late on both (0.5.23: 8.5 of 10 s of it, at half the X2's highest clock).
 * A load that goes on gets the highest level in the second full window, 32 ms after it began. Without a believable table of voltages the
 * two are 55 and 80 % of the highest clock. */
#ifndef LIUQIN_CPU_LEVEL_POLICY_H
#define LIUQIN_CPU_LEVEL_POLICY_H

#include <stdint.h>

enum {
    LQ_CPU_GROUPS = 3,
    LQ_CPU_LEVELS = 40,
    LQ_CPU_FULL_PM = 900,       /* a core this busy may want more than it can say */
    LQ_CPU_KEEP = 4,            /* windows whose highest need the level covers */
    LQ_CPU_EASE_PCT = 115, LQ_CPU_BRISK_PCT = 200,
    LQ_CPU_QUIET_PM = 100,      /* below this a group takes no part in the frame: no floor for it */
    LQ_CPU_INPUT_MS = 150,      /* brisk from the first touch of a gesture */
    LQ_CPU_GESTURE_MS = 400,    /* so long without input ends a gesture */
    LQ_CPU_CALM_PM = 60,        /* no core with more work, in per mille of its highest clock, nothing drawn, nobody touching: look less often */
    LQ_CPU_CALM_MS = 500,
    LQ_L3_KEEP = 8,
};

struct lq_cpu_table {
    unsigned count, ease, brisk;
    uint32_t khz[LQ_CPU_LEVELS];    /* ascending */
    uint32_t mv[LQ_CPU_LEVELS];     /* 0: not known */
};

/* The highest level at or below pct of the highest clock. */
static inline unsigned lq_cpu_share(const struct lq_cpu_table *t, unsigned pct)
{
    unsigned l = t->count ? t->count - 1 : 0;
    while (l && (uint64_t)t->khz[l] * 100 > (uint64_t)t->khz[t->count - 1] * pct) --l;
    return l;
}

/* Finds ease and brisk; 1 when the voltages were believed. */
static inline int lq_cpu_table_finish(struct lq_cpu_table *t)
{
    int good = t->count > 1;
    for (unsigned i = 0; i < t->count && good; ++i)
        good = t->mv[i] >= 300 && t->mv[i] <= 1400 && (!i || t->mv[i] >= t->mv[i - 1]);
    /* One voltage for all says nothing about the levels. */
    if (good && t->mv[0] == t->mv[t->count - 1]) good = 0;
    t->ease = lq_cpu_share(t, 55);
    t->brisk = lq_cpu_share(t, 80);
    if (!good) return 0;
    const uint64_t least = (uint64_t)t->mv[0] * t->mv[0];
    t->ease = t->brisk = 0;
    for (unsigned i = 0; i < t->count; ++i) {
        const uint64_t cost = (uint64_t)t->mv[i] * t->mv[i] * 100;
        if (cost <= least * LQ_CPU_EASE_PCT) t->ease = i;
        if (cost <= least * LQ_CPU_BRISK_PCT) t->brisk = i;
    }
    /* A flat or a steep table must not make the floor the top, nor the start of an input slow. */
    const unsigned most_ease = lq_cpu_share(t, 65), least_brisk = lq_cpu_share(t, 65), most_brisk = lq_cpu_share(t, 85);
    if (t->ease > most_ease) t->ease = most_ease;
    if (t->brisk < least_brisk) t->brisk = least_brisk;
    if (t->brisk > most_brisk) t->brisk = most_brisk;
    return 1;
}

struct lq_cpu_group {uint32_t need[LQ_CPU_KEEP]; unsigned at, full, part;};   /* part: windows for which it still counts as at work */

struct lq_cpu_scene {
    int input;       /* the first LQ_CPU_INPUT_MS of a gesture */
    int active;      /* frames are drawn, or a gesture goes on */
    int screen_off;
    int second;      /* an external display gets new frames, too */
};

/* The level after a window in which the group's busiest core worked busy_pm per mille of the time at level cur. */
static inline unsigned lq_cpu_level_next(struct lq_cpu_group *g, const struct lq_cpu_table *t, unsigned group, unsigned cur, uint32_t busy_pm,
                                         const struct lq_cpu_scene *scene)
{
    if (!t->count) return 0;
    const unsigned top = t->count - 1;
    if (cur > top) cur = top;
    uint32_t need = (uint32_t)((uint64_t)t->khz[cur] * busy_pm / 800);   /* four fifths busy is the aim */
    if (busy_pm >= LQ_CPU_FULL_PM) {
        ++g->full;
        need = g->full > 1 || cur >= t->brisk ? t->khz[top] : t->khz[t->brisk];
    } else {
        g->full = 0;
    }
    g->need[g->at] = need;
    g->at = (g->at + 1) % LQ_CPU_KEEP;
    uint32_t most = 0;
    for (unsigned i = 0; i < LQ_CPU_KEEP; ++i)
        if (g->need[i] > most) most = g->need[i];
    if (busy_pm >= LQ_CPU_QUIET_PM) g->part = LQ_CPU_KEEP;
    else if (g->part) --g->part;
    unsigned want = 0;
    while (want < top && t->khz[want] < most) ++want;
    if (scene->screen_off) return want < t->ease ? want : t->ease;
    /* The small cores do the background's work: they need no head start, only a clock that does not hold a frame up. */
    if (scene->input && group && want < t->brisk) want = t->brisk;
    if (scene->active && (g->part || !group) && want < t->ease) want = t->ease;
    if (scene->second && group && g->part && want < t->brisk) want = t->brisk;
    return want;
}

/* The L3 follows the group that needs it most, in proportion to the group's clock; it stood at its highest at all times before. A group that rests
 * does not count. ratio: per mille of the group's highest clock. */
struct lq_l3 {unsigned down;};
static inline unsigned lq_l3_next(struct lq_l3 *s, const uint32_t *khz, unsigned count, unsigned cur, const uint32_t ratio_pm[LQ_CPU_GROUPS],
                                  const uint32_t busy_pm[LQ_CPU_GROUPS], const struct lq_cpu_scene *scene)
{
    if (!count) return 0;
    uint32_t pm = scene->screen_off ? 0 : scene->input || scene->second ? 800 : scene->active ? 550 : 300;
    for (unsigned g = 0; g < LQ_CPU_GROUPS; ++g)
        if (busy_pm[g] >= LQ_CPU_QUIET_PM && ratio_pm[g] > pm) pm = ratio_pm[g];
    unsigned want = 0;
    while (want + 1 < count && (uint64_t)khz[want] * 1000 < (uint64_t)khz[count - 1] * pm) ++want;
    if (want >= cur) {s->down = 0; return want;}
    if (++s->down < LQ_L3_KEEP) return cur;
    s->down = 0;
    return want;
}

/* How long until the next look: 16 ms, or 48 when nothing has happened for half a second. The GPU's first job ends such a wait. */
struct lq_calm {uint32_t ms;};
static inline unsigned lq_cpu_wait_ms(struct lq_calm *c, uint32_t work_pm, uint32_t window_ms, const struct lq_cpu_scene *scene)
{
    if (scene->screen_off) {c->ms = 0; return 64;}
    if (scene->active || scene->input || work_pm >= LQ_CPU_CALM_PM) {c->ms = 0; return 16;}
    if (c->ms < LQ_CPU_CALM_MS) c->ms += window_ms;
    return c->ms >= LQ_CPU_CALM_MS ? 48 : 16;
}

#endif /* LIUQIN_CPU_LEVEL_POLICY_H */
