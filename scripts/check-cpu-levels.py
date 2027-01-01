#!/usr/bin/env python3
"""Host checks of the CPU governor: package/CpuLevelPolicy.h by itself, then package/CpuFreqProbe.cpp whole, on a model of the EPSS registers,
the cores' idle times, input and the GPU's jobs, with the rules of 0.4.10 (kern.sched_profile=0) beside the new ones. The voltages of the model are made
up in a plausible shape: its figures compare rules, they are not the tablet's."""
import os
import re
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
POLICY = r"""
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "CpuLevelPolicy.h"
static unsigned checks;
#define check(ok, what) do {++checks; if (!(ok)) {fprintf(stderr, "FAIL: %s (line %d)\n", what, __LINE__); exit(1);}} while (0)
static struct lq_cpu_table table(unsigned n, uint32_t first, uint32_t last, uint32_t mv0, uint32_t mv1) {
    struct lq_cpu_table t;
    memset(&t, 0, sizeof t);
    t.count = n;
    for (unsigned i = 0; i < n; ++i) {
        t.khz[i] = first + (last - first) / (n - 1) * i;
        const uint32_t past = i * 2 > n ? i * 2 - n : 0;                 /* flat at first, then it climbs */
        t.mv[i] = mv0 + (mv1 - mv0) * past / n;
    }
    return t;
}
int main(void) {
    const struct lq_cpu_scene still = {0, 0, 0, 0}, frames = {0, 1, 0, 0}, input = {1, 1, 0, 0}, off = {0, 0, 1, 0}, both = {0, 1, 0, 1};
    struct lq_cpu_table t = table(20, 633600, 2745600, 560, 1000);
    check(lq_cpu_table_finish(&t) == 1, "voltages believed");
    check(t.ease < t.brisk && t.brisk < t.count - 1, "in order, below the top");
    check(t.mv[t.ease] * t.mv[t.ease] * 100 <= 560 * 560 * 115, "ease costs little");
    printf("model table: ease %u MHz, brisk %u of %u\n", t.khz[t.ease] / 1000, t.khz[t.brisk] / 1000, t.khz[19] / 1000);

    /* Tables that say nothing: shares of the clock instead. */
    struct lq_cpu_table bad = t; memset(bad.mv, 0, sizeof bad.mv);
    check(!lq_cpu_table_finish(&bad) && bad.khz[bad.ease] <= 2745600 * 55ull / 100 && bad.khz[bad.brisk] <= 2745600 * 8ull / 10, "no voltages");
    bad = t; bad.mv[7] = 100; check(!lq_cpu_table_finish(&bad), "too low");
    bad = t; bad.mv[19] = 4095; check(!lq_cpu_table_finish(&bad), "too high");
    bad = t; bad.mv[15] = 560; check(!lq_cpu_table_finish(&bad), "falling");
    bad = t; for (unsigned i = 0; i < 20; ++i) bad.mv[i] = 700;
    check(!lq_cpu_table_finish(&bad) && bad.ease < 19, "one voltage for all");
    struct lq_cpu_table one = {.count = 1, .khz = {300000}};
    check(!lq_cpu_table_finish(&one) && !one.ease && !one.brisk, "one level");
    struct lq_cpu_group none; memset(&none, 0, sizeof none);
    struct lq_cpu_table empty; memset(&empty, 0, sizeof empty);
    lq_cpu_table_finish(&empty);
    check(!lq_cpu_level_next(&none, &empty, 1, 5, 1000, &input), "no level");
    /* Whatever the voltages, the floor is not the top. */
    for (unsigned i = 0; i < 20; ++i) bad.mv[i] = 700 + (i == 19);
    check(lq_cpu_table_finish(&bad) == 1 && bad.khz[bad.ease] * 100ull <= 2745600 * 65ull && bad.khz[bad.brisk] * 100ull <= 2745600 * 85ull, "flat table");

    struct lq_cpu_group g; memset(&g, 0, sizeof g);
    unsigned l = lq_cpu_level_next(&g, &t, 1, 0, 1000, &still);
    check(l == t.brisk, "a full window: brisk at once");
    l = lq_cpu_level_next(&g, &t, 1, l, 1000, &still);
    check(l == 19, "the second: the top");
    for (unsigned i = 0; i < 50; ++i) check((l = lq_cpu_level_next(&g, &t, 1, l, 1000, &still)) == 19, "and it stays");
    for (unsigned i = 0; i < LQ_CPU_KEEP - 1; ++i) check((l = lq_cpu_level_next(&g, &t, 1, l, 0, &still)) == 19, "for three quiet windows");
    check(!lq_cpu_level_next(&g, &t, 1, l, 0, &still), "then all the way down");
    memset(&g, 0, sizeof g);
    check(lq_cpu_level_next(&g, &t, 1, 0, 20, &frames) == 0, "a group beside the frame has no floor");
    check(lq_cpu_level_next(&g, &t, 2, 0, 150, &frames) == t.ease, "one that draws it has");
    memset(&g, 0, sizeof g);
    check(lq_cpu_level_next(&g, &t, 0, 0, 20, &frames) == t.ease, "the small cores always");
    memset(&g, 0, sizeof g);
    check(lq_cpu_level_next(&g, &t, 1, 0, 0, &input) == t.brisk && lq_cpu_level_next(&g, &t, 0, 0, 0, &input) == t.ease, "input");
    memset(&g, 0, sizeof g);
    check(lq_cpu_level_next(&g, &t, 1, 0, 20, &both) == 0, "an external display: a group beside the frame has no floor");
    check(lq_cpu_level_next(&g, &t, 1, 0, 150, &both) == t.brisk, "one that draws is brisk");
    for (unsigned i = 0; i < LQ_CPU_KEEP; ++i) l = lq_cpu_level_next(&g, &t, 1, t.brisk, 0, &both);
    check(!l && lq_cpu_level_next(&g, &t, 0, 0, 150, &both) == t.ease, "until it rests; the small cores stay at ease");
    memset(&g, 0, sizeof g);
    for (unsigned i = 0; i < 9; ++i) check(lq_cpu_level_next(&g, &t, 1, 19, 1000, &off) == t.ease, "screen off: no more than ease");
    /* A steady load settles where the core is about four fifths busy, and does not swing. */
    for (uint32_t load = 200000; load < 2300000; load += 77000) {
        memset(&g, 0, sizeof g); l = 19;
        unsigned changes = 0, before = l;
        for (unsigned i = 0; i < 200; ++i) {
            const uint64_t pm = load * 1000ull / t.khz[l];
            l = lq_cpu_level_next(&g, &t, 1, l, pm > 1000 ? 1000 : (uint32_t)pm, &still);
            if (i > 100 && l != before) ++changes;
            before = l;
        }
        check(!changes && t.khz[l] >= load && (!l || t.khz[l - 1] < load * 5ull / 4), "settles on the lowest that does");
    }
    const uint32_t l3[8] = {307200, 556800, 806400, 1056000, 1305600, 1516800, 1689600, 1804800};
    struct lq_l3 s = {0};
    uint32_t r[3] = {200, 200, 1000}, b[3] = {500, 0, 20};
    unsigned at = 7, looks = 0;
    while (at == 7) {at = lq_l3_next(&s, l3, 8, at, r, b, &still); ++looks;}
    check(looks == LQ_L3_KEEP && l3[at] == 556800, "L3 follows down after eight looks; a resting group does not count");
    b[2] = 900; check(lq_l3_next(&s, l3, 8, at, r, b, &still) == 7, "and up at once");
    b[0] = b[2] = 0; at = 0; check(l3[lq_l3_next(&s, l3, 8, at, r, b, &frames)] >= 990000, "frames");
    check(!lq_l3_next(&s, l3, 8, 0, r, b, &off) && !lq_l3_next(&s, l3, 0, 0, r, b, &still), "off, and none");
    struct lq_calm c = {0};
    unsigned ms = 0, w;
    while ((w = lq_cpu_wait_ms(&c, 10, 16, &still)) == 16) ms += 16;
    check(w == 48 && ms >= 450 && ms <= 520, "calm after half a second");
    check(lq_cpu_wait_ms(&c, 10, 48, &frames) == 16 && lq_cpu_wait_ms(&c, 10, 16, &still) == 16 && lq_cpu_wait_ms(&c, 0, 16, &off) == 64, "and not longer");
    printf("PASS CPU level rules: %u checks\n", checks);
    return 0;
}
"""

STUBS = r"""
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
typedef void *thread_t; typedef int wait_result_t; typedef void *event_t; typedef int kern_return_t;
typedef void (*thread_continue_t)(void *, wait_result_t);
enum {KERN_SUCCESS, THREAD_UNINT, kIOMapAnywhere = 1, kIOMapInhibitCache = 2};
#define THREAD_CONTINUE_NULL nullptr
#define NSEC_PER_MSEC 1000000ull
struct IOLock {int held;};
struct IOMemoryMap {uint64_t at; uint64_t getVirtualAddress() {return at;}};
struct IODeviceMemory {
    uint64_t at;
    static IODeviceMemory *withRange(uint64_t a, uint64_t) {return new IODeviceMemory{a};}
    IOMemoryMap *map(int) {return new IOMemoryMap{at};}
    void release() {delete this;}
};
extern thread_continue_t gThread;
extern unsigned gHeld;
inline IOLock *IOLockAlloc() {return new IOLock{};}
inline void IOLockLock(IOLock *l) {if (l->held++) abort(); ++gHeld;}
inline void IOLockUnlock(IOLock *l) {if (!l->held--) abort(); --gHeld;}
inline int kernel_thread_start(thread_continue_t f, void *, thread_t *) {gThread = f; return 0;}
inline void thread_deallocate(thread_t) {}
void pass(uint64_t ms, bool woken_by_job);
inline void IOSleep(unsigned ms) {pass(ms, false);}
extern uint64_t gNow; extern unsigned gWaitMs_; extern bool gWoken;
inline uint64_t mach_absolute_time() {return gNow;}
inline void nanoseconds_to_absolutetime(uint64_t n, uint64_t *a) {*a = n;}
inline void absolutetime_to_nanoseconds(uint64_t a, uint64_t *n) {*n = a;}
inline void assert_wait_timeout(event_t, int, unsigned ms, uint64_t) {gWaitMs_ = ms; gWoken = false;}
inline void thread_wakeup(event_t) {gWoken = true;}
inline void thread_block(void *) {if (!gWoken) pass(gWaitMs_, true);}
bool PE_parse_boot_argn(const char *, void *, int);
uint32_t rd32(uintptr_t base, uint32_t reg);
void wr32(uintptr_t base, uint32_t reg, uint32_t value);
"""

MODEL = r"""
thread_continue_t gThread; unsigned gHeld, gWaitMs_; uint64_t gNow = 1000000000; bool gWoken;
struct Done {};
static int gProfile; static bool gL3On = true, gVolts = true;
bool PE_parse_boot_argn(const char *name, void *out, int) {
    if (!strcmp(name, "cpufreq")) *(int *)out = 4;
    else if (!strcmp(name, "sched-profile")) *(int *)out = gProfile;
    else if (!strcmp(name, "cpufreq-l3")) *(int *)out = gL3On;
    else return false;
    return true;
}
// The model's registers: levels by a multiple of 19.2 MHz, as the EPSS has them.
static const unsigned kFirst[4] = {16, 33, 41, 16}, kLast[4] = {105, 143, 166, 94}, kRows[4] = {18, 20, 21, 12};
static uint32_t gVote[4]; static unsigned gWrites, gLooked;
static unsigned unitOf(uintptr_t base) {return base == 0x17d90000 ? 3 : (unsigned)((base - 0x17d91000) / 0x1000);}
static unsigned lval(unsigned u, unsigned row) {if (row >= kRows[u]) row = kRows[u] - 1; return kFirst[u] + (kLast[u] - kFirst[u]) * row / (kRows[u] - 1);}
static double volt(unsigned u, unsigned row) {const double f = lval(u, row) / (double)kLast[u]; return 0.56 + (f > 0.45 ? (f - 0.45) * 0.80 : 0);}
uint32_t rd32(uintptr_t base, uint32_t reg) {
    const unsigned u = unitOf(base);
    if (reg == 0) return 1;
    if (reg == 0x20) return lval(u, gVote[u]);
    if (reg == 0xb0) return 1;
    if (reg == 0x320) return gVote[u];
    if (reg >= 0x100 && reg < 0x1a0) return 1u << 30 | 4u << 16 | lval(u, (reg - 0x100) / 4);
    if (reg >= 0x200 && reg < 0x2a0) return gVolts ? 7u << 16 | (uint32_t)(volt(u, (reg - 0x200) / 4) * 1000) : 0;
    abort();
}
void wr32(uintptr_t base, uint32_t reg, uint32_t value) {
    const unsigned u = unitOf(base);
    if (u == 3 ? reg != 0x90 : reg < 0x320 || reg > 0x32c) abort();
    if (value >= kRows[u] || !gHeld) abort();
    if (u == 3 || reg == 0x320) {if (gVote[u] != value) ++gWrites; gVote[u] = value;}
}
volatile int32_t native_backlight_stats[8] = {4, 0, 800};
volatile uint32_t native_adreno_method_stats[20][4], native_hid_input_events[8], native_keyboard_input_count, native_heat_limit_pm[4] = {1000, 1000, 1000, 1000};
uint32_t liuqin_gpu_asleep;
static unsigned gNotes;
void sheng_sched_note_gpu_client_thread(void) {++gNotes;}
void sheng_wifi_awdl_panel_power(int) {}
volatile uint32_t sheng_power_mode;
static bool gExternal; static uint32_t gFlips;
void sheng_ext_display_stats(uint32_t out[12]) {memset(out, 0, 48); out[8] = gFlips;}
void liuqin_memory_speed(uint32_t, int, int, uint64_t) {}
static double gIdle[8], gBacklog[8]; static uint64_t gEnd;
// What the tablet is doing: work in MHz x ms.
struct Scene {
    double steady[8];          // the share of its highest clock each core needs
    double frameWork[8];       // MHz x ms a core has to do for a frame
    double frameMs;            // between frames, 0 none
    double keyMs;              // between keys, 0 none
} gScene;
static double gNextFrame, gNextKey, gEnergy, gLate, gLateMost; static unsigned gFrames;
uint64_t sheng_cpu_idle_mach(int c) {return (uint64_t)gIdle[c];}
void pass(uint64_t ms, bool byJob) {
    if (gHeld) abort();
    ++gLooked;
    for (uint64_t step = 0; step < ms * 4; ++step) {      // quarters of a millisecond
        gNow += 250000;
        const double now = gNow / 1e6;
        if (gNow >= gEnd) throw Done{};
        bool job = false;
        if (gScene.keyMs && now >= gNextKey) {gNextKey = now + gScene.keyMs; native_keyboard_input_count = native_keyboard_input_count + 1;}
        if (gScene.frameMs && now >= gNextFrame) {
            gNextFrame = now + gScene.frameMs; ++gFrames; job = true; gFlips += gExternal;
            for (int c = 0; c < 8; ++c) gBacklog[c] += gScene.frameWork[c];
        }
        double late = 0;
        for (int c = 0; c < 8; ++c) {
            const unsigned u = c < 4 ? 0 : c < 7 ? 1 : 2;
            const double mhz = lval(u, gVote[u]) * 19.2, room = mhz * 0.25;
            gBacklog[c] += gScene.steady[c] * kLast[u] * 19.2 * 0.25;
            const double did = gBacklog[c] < room ? gBacklog[c] : room;
            gBacklog[c] -= did;
            gIdle[c] += 250000 * (1 - did / room);
            const double v = volt(u, gVote[u]), size = u == 0 ? 0.3 : u == 1 ? 1 : 2;
            gEnergy += size * v * v * (did + 0.08 * room);  // what is clocked and waits costs a little too
            if (gBacklog[c] / mhz > late) late = gBacklog[c] / mhz;
        }
        const double v3 = volt(3, gVote[3]);
        gEnergy += 0.12 * v3 * v3 * lval(3, gVote[3]) * 19.2 * 0.25;
        gLate += late; if (late > gLateMost) gLateMost = late;
        if (job) {liuqin_gpu_work(); if (byJob && gWoken) return;}
    }
}
struct Result {double energy, late, most; unsigned looks, writes; double mhz[4];};
static Result play(const Scene &scene, int profile, double seconds) {
    gScene = scene; gEnergy = gLate = gLateMost = 0; gLooked = gWrites = gFrames = 0; gNextFrame = gNextKey = gNow / 1e6;
    memset(gBacklog, 0, sizeof gBacklog);
    if (liuqin_sched_profile(1, profile) != profile) abort();
    gEnd = gNow + (uint64_t)(seconds * 1e9);
    try {gThread(nullptr, 0);} catch (Done &) {}
    gHeld = 0; gLock->held = 0;
    Result r = {gEnergy / seconds, gLate / (seconds * 4000), gLateMost, (unsigned)(gLooked / seconds), (unsigned)(gWrites / seconds), {}};
    for (unsigned u = 0; u < 4; ++u) r.mhz[u] = lval(u, gVote[u]) * 19.2;
    return r;
}
static unsigned checks;
#define check(ok, what) do {++checks; if (!(ok)) {fprintf(stderr, "FAIL: %s (line %d)\n", what, __LINE__); exit(1);}} while (0)
int main(int argc, char **argv) {
    gProfile = 1; gL3On = argc < 2 || strcmp(argv[1], "no-l3"); gVolts = argc < 2 || strcmp(argv[1], "no-volts");
    sheng_cpufreq_probe();
    check(gThread && liuqin_sched_profile(0, 0) == 1, "starts with the new rules");
    check(liuqin_sched_profile(1, 3) == -1 && liuqin_sched_profile(1, -1) == -1 && liuqin_sched_profile(0, 0) == 1, "no other rules");
    static const struct {const char *name; Scene s;} scenes[] = {
        {"nothing", {{.02, .01, .01, .01, .01, 0, 0, 0}, {}, 0, 0}},
        {"typing, 60 frames", {{.05, .02, .02, .02}, {1500, 0, 0, 0, 2500, 0, 0, 6000}, 16.667, 150}},
        {"a video, 30 frames", {{.10, .05, .05, .05}, {2000, 0, 0, 0, 14000, 14000, 0, 5000}, 33.333, 0}},
        {"every core full", {{1, 1, 1, 1, 1, 1, 1, 1}, {}, 0, 0}},
    };
    for (const auto &c : scenes) {
        const Result old = play(c.s, 0, 20), now = play(c.s, 1, 20);
        printf("%-20s energy %3.0f %% of before; work waits %.2f ms (before %.2f), at most %.1f (%.1f); looks/s %u (%u), changes/s %u (%u); L3 %.0f (%.0f)\n",
               c.name, now.energy * 100 / old.energy, now.late, old.late, now.most, old.most, now.looks, old.looks, now.writes, old.writes, now.mhz[3],
               old.mhz[3]);
        const unsigned at = (unsigned)(&c - scenes);
        if (at == 0) check(now.looks <= 25 && now.energy <= old.energy, "at rest it looks less often");
        if (at == 1 || at == 2) check(now.energy <= old.energy && now.most <= 16.7, "frames cost less and are in time");
        if (at == 3) for (unsigned u = 0; u < 3; ++u) check(now.mhz[u] == kLast[u] * 19.2, "a full load gets every clock");
    }
    // The GPU's first job after a rest ends the wait at once and gives the small cores and those at work their floor.
    play(scenes[0].s, 1, 3);
    Scene late = scenes[1].s; late.keyMs = 0;
    const Result first = play(late, 1, 0.03);
    check(first.mhz[0] >= lval(0, gTable[0].ease) * 19.2 - 1, "the first frame");
    // WindowServer's one thread draws for two displays: less waits with the floor of an external display, and it ends with its frames.
    const Scene two = {{.05, .02, .02, .02}, {1000, 0, 0, 0, 800, 0, 0, 9000}, 8, 0};
    const Result without = play(two, 1, 10);
    gExternal = true;
    const Result with = play(two, 1, 10), old = play(two, 0, 10);
    sheng_power_mode = 1;
    const Result saving = play(two, 1, 10);
    sheng_power_mode = 0;
    check(saving.energy <= without.energy * 1.01, "no such floor in Low Power Mode");
    gExternal = false;
    printf("two displays         energy %3.0f %% of without the floor; work waits %.2f ms (without %.2f, old rules %.2f), at most %.1f (%.1f)\n",
           with.energy * 100 / without.energy, with.late, without.late, old.late, with.most, without.most);
    check(with.late < without.late && with.mhz[2] >= lval(2, gTable[2].brisk) * 19.2 - 1, "two displays");
    check(play(scenes[0].s, 1, 1).mhz[2] < gTable[2].khz[gTable[2].ease] / 1000.0, "the floor ends");
    // The heat limit is above all.
    for (unsigned u = 0; u < 3; ++u) native_heat_limit_pm[u] = 400;
    const Result hot = play(scenes[3].s, 1, 1);
    for (unsigned u = 0; u < 3; ++u) check(hot.mhz[u] <= kLast[u] * 19.2 * 0.4, "heat");
    for (unsigned u = 0; u < 3; ++u) native_heat_limit_pm[u] = 1000;
    // Screen off, with the GPU still at work: no storm of looks.
    native_backlight_stats[2] = 0;
    const Result dark = play(scenes[1].s, 1, 2);
    check(dark.looks <= 17, "screen off");
    for (unsigned u = 0; u < 3; ++u) check(dark.mhz[u] <= gTable[u].khz[gTable[u].ease] / 1000.0 + 1, "no more than ease");
    native_backlight_stats[2] = 800;
    // Back to the rules of before: the L3 stands at its highest again, and the GPU's jobs count for nothing.
    play(scenes[0].s, 1, 2);
    const uint32_t frames = native_cpufreq_frame[0];
    const Result back = play(scenes[1].s, 0, 2);
    check(back.mhz[3] == kLast[3] * 19.2 || !gL3On, "the old L3");
    check(native_cpufreq_frame[0] == frames, "the old frame floor hears nothing");
    liuqin_gpu_client_submitted(); check(!gNotes, "core 7 is not kept");
    liuqin_sched_profile(1, 2); liuqin_gpu_client_submitted(); check(gNotes == 1, "until it is asked for");
    char text[2048], small[60];
    const size_t n = sheng_cpufreq_snapshot_text(text, sizeof text);
    check(n == strlen(text) + 1 && n < 1500 && strstr(text, "d2 levels MHz/mV: 787/"), "the text");
    check(sheng_cpufreq_snapshot_text(small, sizeof small) == sizeof small && strlen(small) == sizeof small - 1, "cut short");
    if (argc < 2) puts(text);
    printf("PASS CPU governor: %u checks\n", checks);
}
"""


def run(source, name, folder, flags, *variants):
    path = Path(folder, name)
    path.write_text(source)
    program = str(path.with_suffix(''))
    compiler = os.environ.get('CXX', 'c++') if path.suffix == '.cpp' else os.environ.get('CC', 'cc')
    subprocess.run([compiler, *flags, '-O1', '-g', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined', '-fno-sanitize-recover=all',
                    '-I', str(ROOT / 'package'), str(path), '-o', program], check=True)
    for variant in variants or ([],):
        subprocess.run([program, *variant], check=True, env={**os.environ, 'ASAN_OPTIONS': 'detect_leaks=0'})


with tempfile.TemporaryDirectory(prefix='liuqin-cpu-levels-') as folder:
    run(POLICY, 'policy.c', folder, ['-std=c11'])
    governor = (ROOT / 'package/CpuFreqProbe.cpp').read_text()
    governor = re.sub(r'#include <[^>]+>\n', '', governor)
    # The two that touch registers are the model's.
    governor, count = re.subn(r'^(uint32_t rd32|void wr32)\(.*?^}\n', '', governor, flags=re.S | re.M)
    assert count == 2
    cxxflags = ['-std=c++20', '-Wno-unused-variable', '-Wno-address', '-Wno-missing-field-initializers', '-Wno-attributes', '-Wno-unused-function']
    # -Wno-volatile is GCC's; clang does not know it and rejects it under -Werror.
    probe = subprocess.run([os.environ.get('CXX', 'c++'), '-Werror', '-Wno-volatile', '-x', 'c++', '-fsyntax-only', '-'],
                           input='', text=True, capture_output=True)
    if probe.returncode == 0:
        cxxflags.append('-Wno-volatile')
    run(STUBS + governor + MODEL, 'governor.cpp', folder, cxxflags, [], ['no-l3'], ['no-volts'])
