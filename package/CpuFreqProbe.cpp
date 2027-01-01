// SPDX-License-Identifier: BSD-2-Clause-Patent
// Default-off CPU frequency control for the SM8550 EPSS frequency domains and the EPSS L3. `cpufreq=<n>`:
//   1  read-only: report each domain's enable bit, current/requested level and its highest LUT entry
//   2  additionally request that highest non-turbo level in domain 0 (the boot CPU's cluster)
//   3  the same in every domain once it reads enabled, and the highest L3 level
//   4  mode 3's L3 vote, and a governor for the domains (below)
// Optional `cpufreq-cap=<MHz>`: mode 3 requests the highest non-turbo level at or below it (domains and L3).
// Register layout is the qcom-cpufreq-hw "epss" data of the pinned mainline tree (reg_enable 0x0, reg_domain_state 0x20,
// reg_dcvs_ctrl 0xb0, reg_freq_lut 0x100 with 4-byte rows, reg_perf_state 0x320, per-core perf_state rows +4*i for the
// policy's other CPUs when dcvs_ctrl bit 0 is set); the three domain windows come from the cpufreq@17d91000 node of
// sm8550.dtsi, their CPU counts from the cpus' qcom,freq-domain (3, 4, 1). The L3 is osm-l3.c "qcom,epss-l3" (the sm8550
// node interconnect@17d90000): REG_ENABLE 0x0, LUT 0x100 with 4-byte rows, vote EPSS_REG_L3_VOTE 0x90; only those three
// offsets are touched there. LUT row: bits 31:30 source, 18:16 core count (1 = turbo), 7:0 L value; an L value is a
// multiple of the 19.2 MHz bi_tcxo_div2 clock, source 0 is GPLL0/2.
// A cluster whose cores are all off reads enable 0 and state 0 (int-143 read at 7 s, before the secondary cores ran), so the
// probe maps the windows once and sheng_cpufreq_poll(), called every log round, votes each domain the first time it reads
// enabled and refreshes the row. Nothing here is validated on the device until a boot has shown it.
// Mode 4's governor runs every 16 ms: a CPU's busy share is 1 - its idle time over the window (sheng_cpu_idle_mach, a kernel helper
// over recount), a domain's the share of its busiest CPU. The domain gets the lowest LUT level at or above 1.25 x busy x its current
// frequency (schedutil's margin), the highest allowed level once a CPU is 90 % busy (a hispeed jump); it goes up at once and down only
// after 4 windows in a row that asked for less. Levels stay between `cpufreq-min=<MHz>` (default 0) and mode 3's highest
// non-turbo level (or the cap). The XNU CPU numbers follow the DTS cpu order: cpus 0-2 are the A510 cores (domain 0, the E cluster),
// cpus 3-6 the A715/A710 cores (domain 1), cpu 7 the X3 (domain 2).
// Touch boost: when the touch report count moves, the P domains (1, 2) hold their highest allowed level until
// `cpufreq-boost-ms=<ms>` (default 1000, 0 = off) after the last report, so an app launch or a scroll starts at full speed
// instead of ramping by 1.25x per window. Outside a boost the P domains stop at the lowest level at or above half their highest
// one, and go lower only after 12 windows in a row under 10 % busy.
// Frame floor: GPU submits (NativeAdreno's submit count) in 2 of the last 4 windows keep every domain at or above
// `cpufreq-frame-pct=<n>` (default 60) % of its highest level for `cpufreq-frame-ms=<ms>` (default 300, 0 = off), the E
// domain included: the render server also runs on the A510 cores (i566 profile: 23 % of backboardd's samples on cpus 0-2) and they
// sat at 307 MHz. i565 held the P domains at the top during frames and counted a domain's busy share as the sum of its CPUs: d1 then
// never left 2803 MHz (99 % busy), so both are gone; a touch still holds the P domains at the top.
// Throttle count: in a window where a domain's busiest CPU was at least half busy, its domain state (the frequency the hardware
// runs, which also drops while the whole cluster idles) under 80 % of the vote counts as a throttled window, with the lowest seen.
// Ramp count: over the last 10 s, per domain, the windows whose busiest CPU was at least 90 % busy (such a cluster is rarely all
// idle at the read), how many of them still ran under a vote below the highest level (the window before the jump), and the running
// frequency in them as a percentage of the vote. The first two say what the governor's reaction costs, the third what the firmware
// limit costs. macOS runs 56 to 61, 10 s rows at 95 % busy or more: the mean vote was 98.8 to 100 % of the highest level in all 146,
// while the hardware ran d1 under 80 % of its vote in 15 to 36 % of those windows (as low as 1171 MHz of 2803), d2 in 2 to 13 %
// and d0 in none. The limit grows with the time all clusters stay loaded (run56 d1: 3 % of the windows at 50 s, 60 % at 200 s).
// kern.sched_profile (boot argument sched-profile) chooses the rules while the system runs, so that both can be compared in one start:
//   0  the governor above, as it was up to 0.4.10; the frame floor never worked there: it counts the submissions of the m2v driver's
//      accelerator, and TurnipMetal's go through drivers/LiuqinGpu
//   1  the rules of CpuLevelPolicy.h, the L3 that follows the cores, and the GPU's work heard of at once (liuqin_gpu_work)
//   2  as 1, and core 7 kept for the threads that hand the GPU its work (sheng-edge-prime-cpu.patch), which nothing told the scheduler of
#include <IOKit/IOService.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <pexpert/pexpert.h>
#include <kern/thread.h>
#include <mach/mach_time.h>
#include "CpuLevelPolicy.h"
#include "HeatLimit.h"

extern "C" volatile int32_t native_backlight_stats[8] __attribute__((weak_import));

extern "C" {
char native_cpufreq_row[120];
volatile uint32_t native_cpufreq_stage;
// Mode 4, per domain over the last 10 s: level changes, mean MHz, mean busy % of the busiest CPU
volatile uint32_t native_cpufreq_gov[9];
// Mode 4, per domain the sum of MHz x ns since the governor started, the ns it covers, and the highest level in MHz (LiuqinStatus.cpp)
volatile uint64_t native_cpufreq_sum[3], native_cpufreq_sum_ns;
volatile uint32_t native_cpufreq_max[3];
// Mode 4: touch boosts started since boot
volatile uint32_t native_cpufreq_boosts;
// Mode 4: frame floors started, 16 ms windows spent in one
volatile uint32_t native_cpufreq_frame[2];
// Mode 4, per domain: busy windows (busiest CPU >= 50 %), throttled ones among them, lowest domain state (MHz) in a throttled one
volatile uint32_t native_cpufreq_throttle[9];
// Mode 4, per domain over the last 10 s: windows whose busiest CPU was at least 90 % busy, those of them voted below the highest level,
// the running frequency in them as a percentage of the vote
volatile uint32_t native_cpufreq_ramp[9];
// Mode 4, one record per 16 ms window while the diagnostic export holds a ring (BootDiagExport.c kernel.cpufreq.bin): the window's end
// (mach units), per domain the voted and the running frequency (MHz, the domain state register) and the busiest CPU's busy share (per
// mille), and flags (1 touch boost, 2 frame floor). native_cpufreq_count counts every record; the ring keeps the last CpuFreqRing.
struct native_cpufreq_rec {uint64_t abs; uint16_t vote_mhz[3], state_mhz[3], busy_pm[3]; uint16_t flags; uint32_t reserved;};
struct native_cpufreq_rec *native_cpufreq_ring;
volatile uint32_t native_cpufreq_count;
extern volatile uint32_t native_adreno_method_stats[20][4] __attribute__((weak_import));
extern volatile uint32_t native_hid_input_events[8] __attribute__((weak_import));
extern volatile uint32_t native_keyboard_input_count __attribute__((weak_import));   // LiuqinKeyboard.cpp
extern volatile uint32_t native_heat_limit_pm[4] __attribute__((weak_import));   // ThermalProbe.cpp
uint64_t sheng_cpu_idle_mach(int cpu);
void sheng_wifi_awdl_panel_power(int on) __attribute__((weak_import));   // WifiAwdl.cpp
extern volatile uint32_t sheng_power_mode __attribute__((weak_import));   // ThermalProbe.cpp: 1 is Low Power Mode
void sheng_ext_display_stats(uint32_t out[12]) __attribute__((weak_import));   // ShengExternalDisplay.cpp
void sheng_sched_note_gpu_client_thread(void) __attribute__((weak_import));   // sheng-edge-prime-cpu.patch
void liuqin_gpu_work(void);
extern uint32_t liuqin_gpu_asleep __attribute__((weak_import));   // PongAdrenoPlatform.cpp: its governor rests
void liuqin_gpu_client_submitted(void);
int liuqin_sched_profile(int set, int value);
size_t sheng_cpufreq_snapshot_text(char *out, size_t cap);
// The rules in use, and the jobs the GPU got so far (drivers/LiuqinGpu)
volatile int32_t liuqin_sched_rules;
volatile uint32_t liuqin_gpu_jobs;
void liuqin_memory_speed(uint32_t busyPm, int touched, int screenOff, uint64_t ns);   // MemorySpeed.cpp
}
static_assert(sizeof(native_cpufreq_rec) == 32, "cpufreq record");
enum {kCpuFreqRing = 32768};   // BootDiagExport.c CpuFreqRing

namespace {
// SM8475 (liuqin): 3 EPSS domains (4x A510 cpus 0-3, 3x A710 cpus 4-6, 1x X2 cpu 7).
constexpr uint64_t kDomainBase[3] = {0x17d91000, 0x17d92000, 0x17d93000};
constexpr unsigned kDomainCpus[3] = {4, 3, 1};
constexpr uint64_t kL3Base = 0x17d90000;
constexpr uint64_t kWindowSize = 0x1000;
constexpr uint32_t kRegEnable = 0x0, kRegDomainState = 0x20, kRegDcvsCtrl = 0xb0, kRegFreqLut = 0x100, kRegPerfState = 0x320;
constexpr uint32_t kRegL3Vote = 0x90;
constexpr uint32_t kRegVoltLut = 0x200;   // qcom-cpufreq-hw's reg_volt_lut of the EPSS: millivolts in bits 11:0
constexpr unsigned kLutEntries = 40;
constexpr uint32_t kXoKHz = 19200;        // bi_tcxo_div2
constexpr uint32_t kGpllHalfKHz = 300000; // GPLL0 600 MHz / CLK_HW_DIV 2

struct Window {
    IOMemoryMap *map;
    uintptr_t va;
    int voted;          // level written, -1 none
    uint32_t votedKHz;
    uint32_t preKHz;    // domain state the first time it read enabled, before the vote
};
Window gDomain[3], gL3;
unsigned gMode;
uint32_t gCapKHz;
IOLock *gLock;

uint32_t rd32(uintptr_t base, uint32_t reg) {
    uint32_t v;
    const uintptr_t addr = base + reg;
    __asm__ volatile("ldr %w0, [%1]" : "=r"(v) : "r"(addr) : "memory");
    return v;
}
void wr32(uintptr_t base, uint32_t reg, uint32_t value) {
    const uintptr_t addr = base + reg;
    __asm__ volatile("str %w0, [%1]\n\tdsb sy" :: "r"(value), "r"(addr) : "memory");
}
uint32_t lutKHz(uint32_t row) {return (row >> 30) ? kXoKHz * (row & 0xff) : kGpllHalfKHz;}

// Highest non-turbo LUT level (at or below the cap when one is set); the table ends at two equal frequencies.
int pickLevel(uintptr_t va, bool turboMatters, uint32_t *khzOut, unsigned *rowsOut) {
    int best = -1; uint32_t bestKHz = 0, prev = 0; unsigned rows = 0;
    for (unsigned i = 0; i < kLutEntries; ++i) {
        uint32_t row = rd32(va, kRegFreqLut + i * 4);
        uint32_t khz = lutKHz(row);
        if (i > 0 && khz == prev) break;
        rows = i + 1;
        prev = khz;
        if (turboMatters && ((row >> 16) & 7) == 1) continue;
        if (gCapKHz && khz > gCapKHz) continue;
        if (khz >= bestKHz) {best = (int)i; bestKHz = khz;}
    }
    if (khzOut) *khzOut = bestKHz;
    if (rowsOut) *rowsOut = rows;
    return best;
}

bool mapWindow(Window &w, uint64_t base) {
    IODeviceMemory *memory = IODeviceMemory::withRange(base, kWindowSize);
    w.map = memory ? memory->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
    if (memory) memory->release();
    w.va = w.map ? static_cast<uintptr_t>(w.map->getVirtualAddress()) : 0;
    w.voted = -1;
    return w.va != 0;
}

void voteDomain(unsigned d) {
    Window &w = gDomain[d];
    uint32_t khz = 0;
    int level = pickLevel(w.va, true, &khz, nullptr);
    if (level < 0) return;
    w.preKHz = (rd32(w.va, kRegDomainState) & 0xff) * kXoKHz;
    wr32(w.va, kRegPerfState, (uint32_t)level);
    if (rd32(w.va, kRegDcvsCtrl) & 1)
        for (unsigned c = 1; c < kDomainCpus[d]; ++c) wr32(w.va, kRegPerfState + c * 4, (uint32_t)level);
    w.voted = level;
    w.votedKHz = khz;
}

void voteL3() {
    uint32_t khz = 0;
    int level = pickLevel(gL3.va, false, &khz, nullptr);
    if (level < 0) return;
    wr32(gL3.va, kRegL3Vote, (uint32_t)level);
    gL3.voted = level;
    gL3.votedKHz = khz;
}

void refreshRow() {
    char *out = native_cpufreq_row;
    const size_t cap = sizeof(native_cpufreq_row);
    unsigned n = (unsigned)snprintf(out, cap, "CPUFREQ");
    for (unsigned d = 0; d < 3 && n < cap; ++d) {
        Window &w = gDomain[d];
        if (!w.va) {n += (unsigned)snprintf(out + n, cap - n, " d%u:nomap", d); continue;}
        uint32_t enable = rd32(w.va, kRegEnable) & 1, state = (rd32(w.va, kRegDomainState) & 0xff) * kXoKHz / 1000;
        if (w.voted >= 0)
            n += (unsigned)snprintf(out + n, cap - n, " d%u:e%u c%u v%d@%u pre%u", d, enable, state, w.voted, w.votedKHz / 1000,
                                    w.preKHz / 1000);
        else
            n += (unsigned)snprintf(out + n, cap - n, " d%u:e%u c%u p%u", d, enable, state, rd32(w.va, kRegPerfState));
    }
    if (n < cap) {
        if (!gL3.va) snprintf(out + n, cap - n, " L3:nomap");
        else if (gL3.voted >= 0) snprintf(out + n, cap - n, " L3:e%u v%d@%u", rd32(gL3.va, kRegEnable) & 1, gL3.voted, gL3.votedKHz / 1000);
        else snprintf(out + n, cap - n, " L3:e%u", rd32(gL3.va, kRegEnable) & 1);
    }
}

// Mode 4: the governor (SM8475: 4x A510 cpus 0-3, 3x A710 cpus 4-6, 1x X2 cpu 7).
constexpr int kCpuDomain[] = {0, 0, 0, 0, 1, 1, 1, 2};
constexpr unsigned kCpus = sizeof kCpuDomain / sizeof kCpuDomain[0];
struct Levels {
    unsigned count;
    uint8_t index[kLutEntries];   // LUT rows in ascending frequency, non-turbo, within the floor and the cap
    uint32_t khz[kLutEntries];
};
Levels gLevels[3];
lq_cpu_table gTable[3];         // the same levels with their voltages, by which CpuLevelPolicy.h judges them
uint32_t gVoltsGood;            // bit d: domain d's voltages were believed
Levels gL3Levels;
unsigned gL3At;
uint32_t gL3Mean, gLooks;       // over the last 10 s: the L3's mean MHz, and how often the governor looked
uint32_t gLastBusy[3], gWaitMs = 16;
uint32_t gAsleep;               // the governor waits longer than a window: the GPU's next job wakes it
uint32_t gFloorKHz;
unsigned gBoostMs, gFrameMs, gFramePct;

void buildLevels(unsigned d) {
    Levels &l = gLevels[d];
    l.count = 0;
    uint32_t prev = 0;
    for (unsigned i = 0; i < kLutEntries; ++i) {
        const uint32_t row = rd32(gDomain[d].va, kRegFreqLut + i * 4), khz = lutKHz(row);
        if (i > 0 && khz == prev) break;
        prev = khz;
        if (((row >> 16) & 7) == 1 || (gCapKHz && khz > gCapKHz)) continue;
        unsigned at = l.count;
        while (at > 0 && l.khz[at - 1] > khz) {l.khz[at] = l.khz[at - 1]; l.index[at] = l.index[at - 1]; --at;}
        l.khz[at] = khz; l.index[at] = (uint8_t)i; ++l.count;
    }
    // Drop the levels under the floor, keeping at least the highest.
    unsigned first = 0;
    while (first + 1 < l.count && l.khz[first] < gFloorKHz) ++first;
    for (unsigned i = first; i < l.count; ++i) {l.khz[i - first] = l.khz[i]; l.index[i - first] = l.index[i];}
    l.count -= first;
    lq_cpu_table &t = gTable[d];
    t.count = l.count;
    for (unsigned i = 0; i < l.count; ++i) {
        t.khz[i] = l.khz[i];
        t.mv[i] = rd32(gDomain[d].va, kRegVoltLut + l.index[i] * 4) & 0xfff;
    }
    if (lq_cpu_table_finish(&t)) gVoltsGood |= 1u << d;
}

// The L3's levels in ascending order; false while it is not to be touched.
bool buildL3() {
    if (!gL3.va || !(rd32(gL3.va, kRegEnable) & 1)) return false;
    Levels &l = gL3Levels;
    l.count = 0;
    for (unsigned i = 0; i < kLutEntries; ++i) {
        const uint32_t khz = lutKHz(rd32(gL3.va, kRegFreqLut + i * 4));
        if (l.count && khz <= l.khz[l.count - 1]) break;
        if (gCapKHz && khz > gCapKHz) break;
        l.khz[l.count] = khz; l.index[l.count++] = (uint8_t)i;
    }
    if (l.count < 2) return false;
    gL3At = l.count - 1;
    return true;
}

void setL3(unsigned at) {
    if (at == gL3At) return;
    wr32(gL3.va, kRegL3Vote, gL3Levels.index[at]);
    gL3At = at;
    gL3.voted = gL3Levels.index[at];
    gL3.votedKHz = gL3Levels.khz[at];
}

// One look at the cores later: the GPU's first job ends a wait that is longer than a window.
void waitWindow(unsigned ms, uint32_t jobsSeen) {
    __atomic_store_n(&gAsleep, 1u, __ATOMIC_SEQ_CST);
    assert_wait_timeout((event_t)&gAsleep, THREAD_UNINT, ms, NSEC_PER_MSEC);
    if (__atomic_load_n(&liuqin_gpu_jobs, __ATOMIC_SEQ_CST) != jobsSeen) thread_wakeup((event_t)&gAsleep);   // it came before the wait
    thread_block(THREAD_CONTINUE_NULL);
    __atomic_store_n(&gAsleep, 0u, __ATOMIC_SEQ_CST);
}

void setLevel(unsigned d, unsigned at) {
    Window &w = gDomain[d];
    const uint32_t level = gLevels[d].index[at];
    wr32(w.va, kRegPerfState, level);
    if (rd32(w.va, kRegDcvsCtrl) & 1)
        for (unsigned c = 1; c < kDomainCpus[d]; ++c) wr32(w.va, kRegPerfState + c * 4, level);
    w.voted = (int)level;
    w.votedKHz = gLevels[d].khz[at];
}

// Touches on the screen and input from the keyboard cover.
uint32_t userInputs() {
    return (&native_hid_input_events ? native_hid_input_events[6] : 0) + (&native_keyboard_input_count ? native_keyboard_input_count : 0);
}

// The frames the external display was given.
uint32_t externalFrames() {
    uint32_t stats[12] = {};
    if (&sheng_ext_display_stats) sheng_ext_display_stats(stats);
    return stats[8];
}

void governorThread(void *, wait_result_t) {
    uint64_t lastIdle[kCpus] = {}, lastT = mach_absolute_time();
    for (unsigned c = 0; c < kCpus; ++c) lastIdle[c] = sheng_cpu_idle_mach((int)c);
    unsigned cur[3] = {}, down[3] = {}, quiet[3] = {};
    bool ready[3] = {};
    uint64_t boostAbs = 0, boostEnd = 0;
    nanoseconds_to_absolutetime((uint64_t)gBoostMs * 1000000, &boostAbs);
    uint32_t touches = userInputs();
    uint64_t frameAbs = 0, frameEnd = 0;
    nanoseconds_to_absolutetime((uint64_t)gFrameMs * 1000000, &frameAbs);
    uint32_t submits = &native_adreno_method_stats ? native_adreno_method_stats[5][0] : 0, recent = 0;
    uint64_t winNs = 0, khzNs[3] = {}, busyNs[3] = {};
    uint64_t l3Ns = 0;
    uint32_t looks = 0;
    uint32_t changes[3] = {};
    uint32_t full[3] = {}, late[3] = {};
    uint64_t fullVote[3] = {}, fullState[3] = {};   // sums of MHz over the windows counted in full
    bool wasOff = false;
    // The rules of CpuLevelPolicy.h
    lq_cpu_group group[3] = {};
    lq_l3 l3 = {};
    lq_calm calm = {};
    uint32_t jobs = liuqin_gpu_jobs, touchesNew = touches;
    uint32_t external = externalFrames(), externalRecent = 0;    // a bit for each of the last windows, set when it got one
    uint64_t inputEnd = 0, gestureEnd = 0, inputAbs = 0, gestureAbs = 0;
    nanoseconds_to_absolutetime((uint64_t)LQ_CPU_INPUT_MS * 1000000, &inputAbs);
    nanoseconds_to_absolutetime((uint64_t)LQ_CPU_GESTURE_MS * 1000000, &gestureAbs);
    bool l3Ready = gL3Levels.count != 0;
    int rulesBefore = -1;
    for (;;) {
        const bool screenOff = (&native_backlight_stats && native_backlight_stats[0] >= 4 && native_backlight_stats[2] == 0);
        if (screenOff != wasOff) {
            wasOff = screenOff;
            if (sheng_wifi_awdl_panel_power) sheng_wifi_awdl_panel_power(!screenOff);
        }
        const int rules = __atomic_load_n(&liuqin_sched_rules, __ATOMIC_RELAXED);
        if (rules != rulesBefore) {
            for (unsigned d = 0; d < 3; ++d) {group[d] = {}; down[d] = 0; quiet[d] = 0;}
            l3 = {}; calm = {}; gWaitMs = 16;
            jobs = liuqin_gpu_jobs; touches = touchesNew = userInputs();
            submits = rules ? jobs : &native_adreno_method_stats ? native_adreno_method_stats[5][0] : 0;
            recent = 0; frameEnd = boostEnd = inputEnd = gestureEnd = 0;
            if (!rules && l3Ready) {IOLockLock(gLock); setL3(gL3Levels.count - 1); IOLockUnlock(gLock);}   // the highest at all times, as before
            rulesBefore = rules;
        }
        const bool rested = rules && !screenOff && gWaitMs > 16;
        const uint32_t jobsBefore = jobs;
        if (rested) waitWindow(gWaitMs, jobs);
        else IOSleep(screenOff ? 64 : 16);
        jobs = liuqin_gpu_jobs;
        const uint64_t t = mach_absolute_time(), dt = t - lastT;
        lastT = t;
        if (!dt) continue;
        if (!screenOff && boostAbs && userInputs() != touches) {
            touches = userInputs();
            if (t >= boostEnd) native_cpufreq_boosts = native_cpufreq_boosts + 1;
            boostEnd = t + boostAbs;
        }
        if (!screenOff && rules && userInputs() != touchesNew) {
            touchesNew = userInputs();
            if (t >= gestureEnd) inputEnd = t + inputAbs;
            gestureEnd = t + gestureAbs;
        }
        if (!screenOff && frameAbs && (rules || &native_adreno_method_stats)) {
            const uint32_t now = rules ? jobs : native_adreno_method_stats[5][0];
            recent = ((recent << 1) | (now != submits)) & 15;
            submits = now;
            if (__builtin_popcount(recent) >= 2 || (rested && jobs != jobsBefore)) {   // the first job after a rest starts a frame
                if (t >= frameEnd) native_cpufreq_frame[0] = native_cpufreq_frame[0] + 1;
                frameEnd = t + frameAbs;
            }
        }
        const bool framing = !screenOff && (t < frameEnd);
        if (framing) native_cpufreq_frame[1] = native_cpufreq_frame[1] + 1;
        const bool boost = !screenOff && (t < boostEnd);
        uint64_t busy[3] = {};   // per mille of the busiest CPU
        uint32_t busyAll = 0;    // of all of them together
        for (unsigned c = 0; c < kCpus; ++c) {
            const uint64_t idle = sheng_cpu_idle_mach((int)c), di = idle - lastIdle[c];
            lastIdle[c] = idle;
            const uint64_t b = di >= dt ? 0 : (dt - di) * 1000 / dt;
            const int d = kCpuDomain[c];
            busyAll += (uint32_t)b;
            if (b > busy[d]) busy[d] = b;
        }
        uint64_t ns = 0;
        absolutetime_to_nanoseconds(dt, &ns);
        winNs += ns;
        ++looks;
        liuqin_memory_speed(busyAll, boost, screenOff, ns);
        native_cpufreq_rec rec = {};
        rec.abs = t;
        rec.flags = (boost ? 1 : 0) | (framing ? 2 : 0);
        const uint32_t externalNow = externalFrames();
        externalRecent = ((externalRecent << 1) | (externalNow != external)) & 0xff;
        external = externalNow;
        const lq_cpu_scene scene = {t < inputEnd, framing || (!screenOff && t < gestureEnd), screenOff,
                                    !screenOff && !(&sheng_power_mode && sheng_power_mode == 1) && __builtin_popcount(externalRecent) >= 4};
        uint32_t ratio[3] = {}, busy32[3] = {(uint32_t)busy[0], (uint32_t)busy[1], (uint32_t)busy[2]};
        uint32_t busiest = 0;   // work of the busiest core, per mille of what its group can do at its highest clock
        IOLockLock(gLock);
        for (unsigned d = 0; d < 3; ++d) {
            gLastBusy[d] = busy32[d];
            Window &w = gDomain[d];
            if (!w.va || !(rd32(w.va, kRegEnable) & 1)) continue;
            Levels &l = gLevels[d];
            if (!ready[d]) {
                buildLevels(d);
                if (!l.count) continue;
                w.preKHz = (rd32(w.va, kRegDomainState) & 0xff) * kXoKHz;
                cur[d] = l.count - 1;
                setLevel(d, cur[d]);
                native_cpufreq_max[d] = l.khz[l.count - 1] / 1000;
                ready[d] = true;
            }
            const uint32_t ranKHz = l.khz[cur[d]];
            unsigned want = l.count - 1;
            if (busy[d] < 900) {
                const uint64_t need = l.khz[cur[d]] * busy[d] * 125 / 100000;
                want = 0;
                while (want + 1 < l.count && l.khz[want] < need) ++want;
            }
            if (busy[d] >= 500 && cur[d] < l.count) {
                const uint32_t stateKHz = (rd32(w.va, kRegDomainState) & 0xff) * kXoKHz;
                volatile uint32_t *th = &native_cpufreq_throttle[d * 3];
                th[0] = th[0] + 1;
                if (stateKHz && stateKHz * 5 < l.khz[cur[d]] * 4) {
                    th[1] = th[1] + 1;
                    if (!th[2] || stateKHz / 1000 < th[2]) th[2] = stateKHz / 1000;
                }
                if (busy[d] >= 900 && stateKHz) {
                    ++full[d];
                    if (cur[d] + 1 < l.count) ++late[d];
                    fullVote[d] += l.khz[cur[d]] / 1000;
                    fullState[d] += stateKHz / 1000;
                }
            }
            if (rules) want = lq_cpu_level_next(&group[d], &gTable[d], d, cur[d], busy32[d], &scene);
            else if (framing)
                while (want + 1 < l.count && (uint64_t)l.khz[want] * 100 < (uint64_t)l.khz[l.count - 1] * gFramePct) ++want;
            if (!rules && d > 0) {
                quiet[d] = busy[d] < 100 ? quiet[d] + 1 : 0;
                if (screenOff) {
                    const unsigned cap = l.count > 3 ? l.count / 3 : 0;
                    if (want > cap) want = cap;
                } else if (boost) want = l.count - 1;
                else if (quiet[d] < 12)
                    while (want + 1 < l.count && l.khz[want] * 2 < l.khz[l.count - 1]) ++want;
            }
            if (&native_heat_limit_pm) {
                const unsigned top = heat_limit_top(l.khz, 0, l.count - 1, native_heat_limit_pm[d]);
                if (want > top) want = top;
                if (cur[d] > top) down[d] = 4;   // at once
            }
            if (want > cur[d]) {
                cur[d] = want; down[d] = 0; setLevel(d, want); ++changes[d];
            } else if (want < cur[d]) {
                // CpuLevelPolicy.h has looked at four windows already.
                if (rules || ++down[d] >= 4) {cur[d] = want; down[d] = 0; setLevel(d, want); ++changes[d];}
            } else {
                down[d] = 0;
            }
            const uint32_t work = (uint32_t)(busy[d] * ranKHz / l.khz[l.count - 1]);
            if (work > busiest) busiest = work;
            ratio[d] = (uint32_t)((uint64_t)l.khz[cur[d]] * 1000 / l.khz[l.count - 1]);
            khzNs[d] += (uint64_t)l.khz[cur[d]] / 1000 * ns;
            native_cpufreq_sum[d] = native_cpufreq_sum[d] + (uint64_t)l.khz[cur[d]] / 1000 * ns;
            busyNs[d] += busy[d] * ns / 10;
            rec.vote_mhz[d] = (uint16_t)(l.khz[cur[d]] / 1000);
            rec.state_mhz[d] = (uint16_t)((rd32(w.va, kRegDomainState) & 0xff) * kXoKHz / 1000);
            rec.busy_pm[d] = (uint16_t)busy[d];
        }
        if (rules) {
            if (!l3Ready) l3Ready = gL3.voted >= 0 && buildL3();   // after sheng_cpufreq_poll's vote for the highest, where it starts
            if (l3Ready) setL3(lq_l3_next(&l3, gL3Levels.khz, gL3Levels.count, gL3At, ratio, busy32, &scene));
        }
        if (l3Ready) l3Ns += (uint64_t)gL3Levels.khz[gL3At] / 1000 * ns;
        gWaitMs = rules ? lq_cpu_wait_ms(&calm, busiest, (uint32_t)(ns / 1000000), &scene) : 16;
        IOLockUnlock(gLock);
        __atomic_store_n(&native_cpufreq_sum_ns, native_cpufreq_sum_ns + ns, __ATOMIC_RELEASE);
        if (native_cpufreq_rec *ring = native_cpufreq_ring) {
            const uint32_t n = __atomic_fetch_add(&native_cpufreq_count, 1u, __ATOMIC_RELAXED);
            ring[n & (kCpuFreqRing - 1)] = rec;
        }
        if (winNs >= 10000000000ull) {
            gL3Mean = (uint32_t)(l3Ns / winNs); gLooks = looks;
            l3Ns = 0; looks = 0;
            for (unsigned d = 0; d < 3; ++d) {
                native_cpufreq_gov[d * 3] = changes[d];
                native_cpufreq_gov[d * 3 + 1] = (uint32_t)(khzNs[d] / winNs);
                native_cpufreq_gov[d * 3 + 2] = (uint32_t)(busyNs[d] / winNs);
                changes[d] = 0; khzNs[d] = busyNs[d] = 0;
                native_cpufreq_ramp[d * 3] = full[d];
                native_cpufreq_ramp[d * 3 + 1] = late[d];
                native_cpufreq_ramp[d * 3 + 2] = fullVote[d] ? (uint32_t)(fullState[d] * 100 / fullVote[d]) : 0;
                full[d] = late[d] = 0; fullVote[d] = fullState[d] = 0;
            }
            winNs = 0;
        }
    }
}
}

// The GPU got jobs (LiuqinGpuStart.cpp, any thread): the sign that a frame is drawn. Both governors wait on it when they rest.
extern "C" void liuqin_gpu_work(void) {
    __atomic_fetch_add(&liuqin_gpu_jobs, 1u, __ATOMIC_SEQ_CST);
    if (__atomic_load_n(&gAsleep, __ATOMIC_SEQ_CST)) thread_wakeup((event_t)&gAsleep);
    if (&liuqin_gpu_asleep && __atomic_load_n(&liuqin_gpu_asleep, __ATOMIC_SEQ_CST)) thread_wakeup((event_t)&liuqin_gpu_asleep);
}

// In a program's thread that has just handed the GPU a job; not WindowServer's.
extern "C" void liuqin_gpu_client_submitted(void) {
    if (__atomic_load_n(&liuqin_sched_rules, __ATOMIC_RELAXED) == 2 && &sheng_sched_note_gpu_client_thread) sheng_sched_note_gpu_client_thread();
}

// kern.sched_profile (BootDiagExport.c): the rules in use, or with set new ones; -1 no such value.
extern "C" int liuqin_sched_profile(int set, int value) {
    if (set) {
        if (value < 0 || value > 2 || gMode < 4) return -1;
        __atomic_store_n(&liuqin_sched_rules, value, __ATOMIC_RELAXED);
    }
    return liuqin_sched_rules;
}

// kern.unixnu_cpufreq: what the governor knows, and its levels with their voltages. Returns the length with the closing zero.
extern "C" size_t sheng_cpufreq_snapshot_text(char *out, size_t cap) {
    if (!cap) return 0;
    out[0] = 0;
    if (!gLock) return 1;
    size_t n = 0;
#define put(...) do {if (n < cap) {const int m = snprintf(out + n, cap - n, __VA_ARGS__); if (m > 0) n += (size_t)m;}} while (0)
    IOLockLock(gLock);
    put("profile=%d wait-ms=%u looks-10s=%u gpu-jobs=%u inputs=%u volts=0x%x\n", (int)liuqin_sched_rules, gWaitMs, gLooks, liuqin_gpu_jobs,
        userInputs(), gVoltsGood);
    for (unsigned d = 0; d < 3; ++d) {
        const Window &w = gDomain[d];
        const uint32_t state = w.va ? (rd32(w.va, kRegDomainState) & 0xff) * kXoKHz / 1000 : 0;
        put("d%u: vote=%u state=%u busy=%u mean-10s=%u busy-10s=%u%% changes-10s=%u ease=%u brisk=%u limit=%u\n", d, w.votedKHz / 1000, state,
            gLastBusy[d], native_cpufreq_gov[d * 3 + 1], native_cpufreq_gov[d * 3 + 2], native_cpufreq_gov[d * 3],
            gTable[d].count ? gTable[d].khz[gTable[d].ease] / 1000 : 0, gTable[d].count ? gTable[d].khz[gTable[d].brisk] / 1000 : 0,
            &native_heat_limit_pm ? native_heat_limit_pm[d] : 1000);
        put("d%u levels MHz/mV:", d);
        for (unsigned i = 0; i < gTable[d].count; ++i) put(" %u/%u", gTable[d].khz[i] / 1000, gTable[d].mv[i]);
        put("\n");
    }
    put("l3: vote=%u mean-10s=%u levels:", gL3.votedKHz / 1000, gL3Mean);
    for (unsigned i = 0; i < gL3Levels.count; ++i) put(" %u", gL3Levels.khz[i] / 1000);
    put("\n");
    IOLockUnlock(gLock);
#undef put
    if (n >= cap) n = cap - 1;
    return n + 1;
}

extern "C" void sheng_cpufreq_poll(void) {
    if (!gMode || !gLock) return;
    IOLockLock(gLock);
    for (unsigned d = 0; d < 3; ++d) {
        Window &w = gDomain[d];
        bool wanted = gMode == 3 || (gMode == 2 && d == 0);
        if (w.va && wanted && w.voted < 0 && (rd32(w.va, kRegEnable) & 1)) voteDomain(d);
    }
    if (gL3.va && gMode >= 3 && gL3.voted < 0 && (rd32(gL3.va, kRegEnable) & 1)) voteL3();
    refreshRow();
    native_cpufreq_stage = 2;
    IOLockUnlock(gLock);
}

extern "C" void sheng_cpufreq_probe(void) {
    unsigned mode = 0, capMHz = 0, minMHz = 0, boostMs = 1000, frameMs = 300, framePct = 60;
    PE_parse_boot_argn("cpufreq", &mode, sizeof(mode));
    PE_parse_boot_argn("cpufreq-cap", &capMHz, sizeof(capMHz));
    PE_parse_boot_argn("cpufreq-min", &minMHz, sizeof(minMHz));
    PE_parse_boot_argn("cpufreq-boost-ms", &boostMs, sizeof(boostMs));
    PE_parse_boot_argn("cpufreq-frame-ms", &frameMs, sizeof(frameMs));
    gBoostMs = boostMs;
    PE_parse_boot_argn("cpufreq-frame-pct", &framePct, sizeof(framePct));
    gFrameMs = frameMs;
    gFramePct = framePct > 100 ? 100 : framePct;
    gFloorKHz = minMHz * 1000;
    if (!mode || gLock) return;
    gLock = IOLockAlloc();
    if (!gLock) return;
    native_cpufreq_stage = 1;
    gCapKHz = capMHz * 1000;
    unsigned l3Enable = 1;
    PE_parse_boot_argn("cpufreq-l3", &l3Enable, sizeof(l3Enable));
    for (unsigned d = 0; d < 3; ++d) mapWindow(gDomain[d], kDomainBase[d]);
    if (mode >= 3 && l3Enable == 1) mapWindow(gL3, kL3Base);
    int profile = 1;
    PE_parse_boot_argn("sched-profile", &profile, sizeof(profile));
    liuqin_sched_rules = mode >= 4 && profile >= 0 && profile <= 2 ? profile : 0;
    gMode = mode;
    sheng_cpufreq_poll();
    if (mode >= 4) {
        thread_t thread = nullptr;
        if (kernel_thread_start(governorThread, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);
    }
}
