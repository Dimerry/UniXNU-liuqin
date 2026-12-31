/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Which frequency level the GPU gets next: pure rules, shared by gpu_dcvs_loop (PongAdrenoPlatform.cpp) and scripts/check-gpu-levels.py.
 * The loop looks every 16 ms, which is shorter than the gap between two frames. Judged by itself, a window that holds one whole
 * frame of the desktop (8 ms at 900 MHz) asks for the top level, although the GPU rests most of the time: on 2026-12-26 it stayed at
 * 900 MHz in 633 of 736 samples while 35 to 57 % busy. As the official port does (gpu-dcvs-span=3 in GpuPowerProbe.cpp), the need is
 * taken over the last three windows, and a step down looks at the highest need of the last sixteen. The aim is two thirds busy, not
 * the official half: three windows hold two frames or three, so with the half the same desktop still kept the top. A frame takes a
 * few milliseconds longer for it; the frame rate was the processor's to set (WindowServer used a whole core for 43 a second). */
#ifndef LIUQIN_GPU_LEVEL_POLICY_H
#define LIUQIN_GPU_LEVEL_POLICY_H

#include <stdbool.h>
#include <stdint.h>

enum {
    LQ_GPU_SPAN = 3,        /* windows the need is taken over, about 50 ms */
    LQ_GPU_KEEP = 16,       /* windows whose highest need a step down looks at, about 260 ms */
    LQ_GPU_DOWN = 4,        /* windows in a row that need less before one step down */
    LQ_GPU_INPUT_MHZ = 710, /* at least this while the user touches, types or moves the pointer */
    LQ_GPU_REST_LEVEL = 2,  /* 285 MHz with the memory's second rate: where a GPU without work waits (kern.sched_profile 1 and 2) */
    LQ_GPU_REST_MS = 500,   /* without work before it goes there */
    LQ_GPU_REST_LOOK_MS = 100,
    LQ_GPU_INPUT_IDLE_MS = 80, /* input keeps the clock up only while the GPU has had work within this */
};

/* One short boost per gesture. Continuing reports move the quiet deadline only. */
struct lq_touch_start {
    uint32_t reports;
    uint64_t quiet_until, boost_until;
};
static inline bool lq_touch_boost(struct lq_touch_start *s, uint32_t reports, uint64_t now,
                                  uint64_t duration, uint64_t quiet, bool enabled)
{
    if (!enabled) {
        s->quiet_until = s->boost_until = 0;
    } else if (s->reports != reports) {
        if (now >= s->quiet_until) s->boost_until = now + duration;
        s->quiet_until = now + quiet;
    }
    s->reports = reports;
    return enabled && now < s->boost_until;
}

struct lq_gpu_load {
    uint64_t busy[LQ_GPU_SPAN], ns[LQ_GPU_SPAN], work[LQ_GPU_SPAN]; /* work: busy time x the MHz it ran at */
    uint64_t need[LQ_GPU_KEEP];
    unsigned at, need_at, down;
    uint64_t run_ns; /* busy without a break */
};

/* mhz[1] is the lowest level, mhz[top] the highest. */
static inline unsigned lq_gpu_level_for(const uint32_t *mhz, unsigned top, uint64_t want)
{
    unsigned l = 1;
    while (l < top && mhz[l] < want) ++l;
    return l;
}

/* The level after a window of `ns` that was busy for `busy_ns` at level `cur`: two thirds busy is the aim. Up at once, to the top when
 * the span was over 85 % busy or the GPU worked for 50 ms without a break; down one level at a time, as soon as the next lower one
 * would have done for all of the last sixteen windows. */
static inline unsigned lq_gpu_level_next(struct lq_gpu_load *s, const uint32_t *mhz, unsigned top, unsigned floor, unsigned cur,
                                         uint64_t busy_ns, uint64_t ns)
{
    s->busy[s->at] = busy_ns;
    s->ns[s->at] = ns;
    s->work[s->at] = busy_ns * mhz[cur];
    s->at = (s->at + 1) % LQ_GPU_SPAN;
    uint64_t busy = 0, all = 0, work = 0;
    for (unsigned i = 0; i < LQ_GPU_SPAN; ++i) {
        busy += s->busy[i];
        all += s->ns[i];
        work += s->work[i];
    }
    if (!all) return cur;
    const uint64_t need = work * 3 / 2 / all;
    s->need[s->need_at] = need;
    s->need_at = (s->need_at + 1) % LQ_GPU_KEEP;
    uint64_t peak = 0;
    for (unsigned i = 0; i < LQ_GPU_KEEP; ++i)
        if (s->need[i] > peak) peak = s->need[i];
    s->run_ns = busy_ns * 100 >= ns * 95 ? s->run_ns + ns : 0;

    unsigned want = cur;
    if (busy * 100 > all * 85 || s->run_ns >= 50000000ull) want = top;
    else if (need > mhz[cur]) want = lq_gpu_level_for(mhz, top, need);
    else if (cur > floor && peak <= mhz[cur - 1]) {
        if (++s->down >= LQ_GPU_DOWN) want = cur - 1;
        else return cur;
    }
    s->down = 0;
    return want < floor ? floor : want;
}

/* Whether a GPU that had no work for quiet_ns goes below its floor. The floor, 439 MHz, is there so that a frame does not start slowly; that
 * is safe to leave only because the GPU's next job itself wakes the loop, which then asks for 580 MHz at once. */
static inline bool lq_gpu_rests(int rules, bool active, uint64_t quiet_ns)
{
    return rules && !active && quiet_ns >= LQ_GPU_REST_MS * 1000000ull;
}

/* Whether input asks for LQ_GPU_INPUT_MHZ. Before, every key did for 800 ms, whether anything was drawn or not. */
static inline bool lq_gpu_input_counts(int rules, bool active, uint64_t quiet_ns)
{
    return !rules || active || quiet_ns < LQ_GPU_INPUT_IDLE_MS * 1000000ull;
}

#endif /* LIUQIN_GPU_LEVEL_POLICY_H */
