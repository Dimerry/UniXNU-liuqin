// SPDX-License-Identifier: BSD-2-Clause-Patent
// Display controller state on the sheng board (boot argument dpu=1): a read-only look at what the boot loader left running, so the
// display driver can take its refresh timing from the hardware and later flip between two scanout buffers.
// The devicetree facts: MDSS at 0xae00000 (qcom,sm8550-mdss), the DPU's MDP block at 0xae01000 (0x8f000 bytes, qcom,sm8550-dpu), dual DSI
// (dsi@ae94000 master, dsi@ae96000) to the NT36532E panel. DPU 9.2 catalog offsets inside the MDP block: interfaces 1 and 2 (the DSI
// controllers) at 0x35000 and 0x36000, CTL 0..3 at 0x15000 + 0x1000 * n, VIG pipes 0..3 at 0x4000 + 0x2000 * n, DMA pipes 0..5 at
// 0x24000 + 0x2000 * n. The block is only read while the boot loader's scanout keeps its clocks on (the screen shows the console).
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include <kern/thread.h>
#include <pexpert/pexpert.h>
#include "LiuqinDfps.h"

// [0] stage (1 mapped, 2 first sample, 3 second sample; negative: the step that failed), [1] MDP hardware version,
// per interface i (0, 1) at [2 + 8 * i]: timing engine enable, config, frame/line counter enable, frame count at the first sample,
// frame count one second later, line count, vsync period (lines), status; [18] microseconds between the two samples; [19] the frame period
// in microseconds, timed on the line counter of interface 1 (0: the counter does not move). The panel's refresh rate is that period's
// inverse, or the frames counted in [18]; the display driver's own refresh tick (boot argument vsync) is a timer and says nothing about it.
extern "C" {volatile uint32_t native_dpu_stats[20];}
// Per pipe (VIG 0..3, DMA 0..5): source size, source address 0, stride 0, source format; [40] the boot framebuffer's physical address
// (low 32 bits), [41] its high bits; per CTL 0..3 at [42 + 3 * n]: layer mixer 0 setting, flush, interface active.
extern "C" {volatile uint32_t native_dpu_pipes[54];}
// dpu=2: VIG 0 and 1 at [10 * k]: source x/y, output size, output x/y, source address 1, unpack pattern, operation mode, UBWC control,
// fetch configuration, address status; CTL 0 at [20]: top, start, fetch pipes active, interface flush, pipes active, layers active, interface
// master; interfaces 1 and 2 at [27 + 2 * i]: tear check enable, autorefresh configuration. It also logs whole blocks (dumpBlocks).
// dpu=3 also writes each VIG pipe's current address back and flushes the two pipes on CTL 0 (the picture cannot change), to time the
// latch: [31] flush before, [32] right after the write, [33] microseconds until the pipe bits clear (all ones: still set after 100 ms),
// [34] flush at the end, [35] interface 1 frame count before, [36] after. Every level: [37] and [38] the horizontal sync control of interfaces
// 1 and 2 (pulse width, period << 16), which with the vsync period names the panel mode the boot loader set.
extern "C" {volatile uint32_t native_dpu_more[40];}
// Opt-in liuqin DFPS telemetry (boot argument dfps=120):
// [0] action, [1] pre Hz*1000, [2] post Hz*1000, [3] pre vtotal, [4] dsi0 total, [5] dsi1 total,
// [6] ctl0 intf_active, [7] post vtotal, [8] flush wait us (0xffffffff = timeout).
extern "C" {volatile uint32_t liuqin_dfps_stats[12];}
extern "C" void liuqin_int_vblank_start(void) __attribute__((weak_import));

namespace {
constexpr uint64_t kMdp = 0xae01000, kMdpBytes = 0x8f000;
constexpr uint64_t kDsi[2] = {0xae94000, 0xae96000};
constexpr uint32_t kDsiBytes = 0x400;
constexpr uint32_t kDsiCtrl = 0x004, kDsiActiveV = 0x028, kDsiTotal = 0x02c, kDsiTimingFlush = 0x1e4, kDsiTimingDb = 0x1e8;
constexpr uint32_t kIntf[2] = {0x35000, 0x36000};
// DPU 8.1 / 9.x INTF_TIMING_ENGINE_EN is at +0x000 (verified against dpu_hw_intf.c and ShengDisplayStandby.h).
constexpr uint32_t kTimingEnable = 0x000, kConfig = 0x004, kConfig2 = 0x060, kCountEnable = 0x0a8, kFrameCount = 0x0ac, kLineCount = 0x0b0,
                   kVsyncPeriod = 0x00c, kStatus = 0x26c, kHsyncControl = 0x008;
constexpr uint32_t kIntfConfig2DynamicRefresh = (1u << 24) | (1u << 28);
constexpr uint32_t kPipes[10] = {0x4000, 0x6000, 0x8000, 0xa000, 0x24000, 0x26000, 0x28000, 0x2a000, 0x2c000, 0x2e000};
constexpr uint32_t kSrcSize = 0x00, kSrc0 = 0x14, kStride0 = 0x24, kFormat = 0x30;
constexpr uint32_t kCtl = 0x15000, kCtlStride = 0x1000, kCtlLayer0 = 0x00, kCtlFlush = 0x18, kCtlIntfActive = 0xf4, kCtlIntfFlush = 0x110;
constexpr uint32_t kCtlFlushIntf = 1u << 31;
constexpr uint32_t kPipeMore[9] = {0x08, 0x0c, 0x10, 0x18, 0x34, 0x38, 0x44, 0x48, 0x70};
constexpr uint32_t kCtlMore[7] = {0x14, 0x1c, 0xfc, 0x110, 0x12c, 0x130, 0x134};
constexpr uint32_t kTearCheck = 0x284, kAutorefresh = 0x2b4;
unsigned gLevel, gDfpsTarget;

// The frame period in microseconds on an interface's line counter: the shortest time between two wraps seen within 100 ms. A wrap is a count
// that fell below half the one before it; one missed while the thread was off the CPU only makes an interval longer, so the shortest
// is the period. 0 when the counter does not move.
uint32_t framePeriodUs(volatile uint32_t *mdp, uint32_t intf) {
    const uint64_t began = mach_absolute_time();
    uint64_t lastWrap = 0;
    uint32_t best = 0, previous = mdp[(intf + kLineCount) / 4];
    for (;;) {
        const uint32_t line = mdp[(intf + kLineCount) / 4];
        const uint64_t now = mach_absolute_time();
        uint64_t ns = 0;
        absolutetime_to_nanoseconds(now - began, &ns);
        if (ns > 100000000ull) break;
        if (line < previous / 2) {
            if (lastWrap) {
                uint64_t gap = 0;
                absolutetime_to_nanoseconds(now - lastWrap, &gap);
                const uint32_t us = uint32_t(gap / 1000);
                if (us && (!best || us < best)) best = us;
            }
            lastWrap = now;
        }
        previous = line;
        IODelay(10);
    }
    return best;
}

// dpu=2: every register of the blocks this display goes through that is not zero, four to a line, so that a later driver starts from
// what the boot loader set. Blocks and lengths are those Linux reads for its own dump (dpu_8_1_sm8450.h, dpu_kms_mdp_snapshot()). From
// DPU 8 on that dump leaves out 0x380 to 0x3a7 of the top block, MDP_WD_TIMER_0_CTL up to CLK_CTRL3: those registers are gone. The first
// version of this read them, and the tablet restarted (start 26).
constexpr struct {const char *name; uint32_t base, bytes;} kBlocks[] = {
    {"top", 0x0, 0x380}, {"top2", 0x3a8, 0xec}, {"ctl0", 0x15000, 0x204}, {"ctl1", 0x16000, 0x204}, {"vig0", 0x4000, 0x32c}, {"vig1", 0x6000, 0x32c},
    {"vig2", 0x8000, 0x32c}, {"vig3", 0xa000, 0x32c}, {"dma0", 0x24000, 0x32c}, {"dma1", 0x26000, 0x32c}, {"dma2", 0x28000, 0x32c},
    {"dma3", 0x2a000, 0x32c}, {"lm0", 0x44000, 0x400}, {"lm1", 0x45000, 0x400}, {"dspp0", 0x54000, 0x1800}, {"dspp1", 0x56000, 0x1800},
    {"merge0", 0x4e000, 0x8}, {"pp0", 0x69000, 0xe4}, {"pp1", 0x6a000, 0xe4}, {"dsc0", 0x80100, 0x9c}, {"dsc1", 0x80200, 0x9c},
    {"intf1", 0x35000, 0x300}, {"intf2", 0x36000, 0x300},
};
void dumpBlocks(volatile uint32_t *mdp) {
    for (const auto &block : kBlocks) {
        unsigned lines = 0;
        // Named before it is read, with time for the line to leave over USB: a read the bus refuses restarts the tablet without a message.
        IOLog("sheng-dpu: reading %s at %#x\n", block.name, block.base);
        IOSleep(300);
        for (uint32_t at = 0; at < block.bytes; at += 16) {
            uint32_t v[4] = {};
            for (unsigned i = 0; i < 4 && at + 4 * i < block.bytes; ++i) v[i] = mdp[(block.base + at + 4 * i) / 4];
            if (!(v[0] | v[1] | v[2] | v[3])) continue;
            IOLog("sheng-dpu: %s+%03x %08x %08x %08x %08x\n", block.name, at, v[0], v[1], v[2], v[3]);
            // The log over USB is slower than these reads.
            if (++lines % 16 == 0) IOSleep(20);
        }
        IOSleep(20);
    }
    IOLog("sheng-dpu: blocks done\n");
}

void dpuThread(void *, wait_result_t) {
    thread_set_thread_name(current_thread(), "dpu");
    // Sample after display startup so we see the active DPU 8.1 timing and pipes.
    IOSleep(25000);
    IODeviceMemory *memory = IODeviceMemory::withRange(kMdp, kMdpBytes);
    IOMemoryMap *map = memory ? memory->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
    if (memory) memory->release();
    if (!map) {native_dpu_stats[0] = uint32_t(-1); return;}
    volatile uint32_t *mdp = reinterpret_cast<volatile uint32_t *>(map->getVirtualAddress());
    auto rd = [&](uint32_t offset) {return mdp[offset / 4];};
    native_dpu_stats[0] = 1;
    native_dpu_stats[1] = rd(0);
    for (unsigned i = 0; i < 2; ++i) {
        const uint32_t b = kIntf[i];
        volatile uint32_t *s = &native_dpu_stats[2 + 8 * i];
        s[0] = rd(b + kTimingEnable); s[1] = rd(b + kConfig); s[2] = rd(b + kCountEnable); s[3] = rd(b + kFrameCount);
        s[5] = rd(b + kLineCount); s[6] = rd(b + kVsyncPeriod); s[7] = rd(b + kStatus);
    }
    native_dpu_stats[0] = 2;
    const uint64_t began = mach_absolute_time();
    IOSleep(1000);
    uint64_t elapsed = 0;
    for (unsigned i = 0; i < 2; ++i) native_dpu_stats[2 + 8 * i + 4] = rd(kIntf[i] + kFrameCount);
    absolutetime_to_nanoseconds(mach_absolute_time() - began, &elapsed);
    native_dpu_stats[18] = uint32_t(elapsed / 1000);
    native_dpu_stats[19] = framePeriodUs(mdp, kIntf[0]);
    for (unsigned i = 0; i < 2; ++i) native_dpu_more[37 + i] = rd(kIntf[i] + kHsyncControl);
    {
        // One line for the system log, which keeps it without the display log group: the rate by both measurements, in thousandths of a hertz.
        const uint32_t frames = native_dpu_stats[6] - native_dpu_stats[5], us = native_dpu_stats[18], period = native_dpu_stats[19];
        const uint32_t counted = us ? uint32_t(uint64_t(frames) * 1000000000ull / us) : 0, timed = period ? 1000000000u / period : 0;
        IOLog("sheng-dpu: interface 1 counted %u frames in %u us (%u.%03u Hz), frame period %u us (%u.%03u Hz), hsync %#x vsync period %u, "
              "timing %u counters %u\n", frames, us, counted / 1000, counted % 1000, period, timed / 1000, timed % 1000, native_dpu_more[37],
              native_dpu_stats[8], native_dpu_stats[2], native_dpu_stats[4]);
    }
    IOLog("sheng-dpu: reading the pipes and controls\n");
    if (gLevel >= 2) IOSleep(300);
    // SM8450/SM8475 DPU 8.1 has 4 VIG (0..3) and 4 DMA (0..3) pipes; skip DMA 4..5 (SM8550 only).
    for (unsigned p = 0; p < 8; ++p) {
        native_dpu_pipes[4 * p] = rd(kPipes[p] + kSrcSize); native_dpu_pipes[4 * p + 1] = rd(kPipes[p] + kSrc0);
        native_dpu_pipes[4 * p + 2] = rd(kPipes[p] + kStride0); native_dpu_pipes[4 * p + 3] = rd(kPipes[p] + kFormat);
    }
    PE_Video video = {};
    if (!PE_current_console(&video)) {native_dpu_pipes[40] = uint32_t(video.v_baseAddr); native_dpu_pipes[41] = uint32_t(uint64_t(video.v_baseAddr) >> 32);}
    for (unsigned c = 0; c < 4; ++c) {
        const uint32_t b = kCtl + c * kCtlStride;
        native_dpu_pipes[42 + 3 * c] = rd(b + kCtlLayer0); native_dpu_pipes[43 + 3 * c] = rd(b + kCtlFlush);
        native_dpu_pipes[44 + 3 * c] = rd(b + kCtlIntfActive);
    }
    if (gLevel >= 2) {
        for (unsigned k = 0; k < 2; ++k)
            for (unsigned f = 0; f < 9; ++f) native_dpu_more[10 * k + f] = rd(kPipes[k] + kPipeMore[f]);
        for (unsigned f = 0; f < 7; ++f) native_dpu_more[20 + f] = rd(kCtl + kCtlMore[f]);
        for (unsigned i = 0; i < 2; ++i) {
            native_dpu_more[27 + 2 * i] = rd(kIntf[i] + kTearCheck); native_dpu_more[28 + 2 * i] = rd(kIntf[i] + kAutorefresh);
        }
        dumpBlocks(mdp);
    }
    if (gLevel >= 3) {
        native_dpu_more[35] = rd(kIntf[0] + kFrameCount);
        native_dpu_more[31] = rd(kCtl + kCtlFlush);
        for (unsigned k = 0; k < 2; ++k) mdp[(kPipes[k] + kSrc0) / 4] = rd(kPipes[k] + kSrc0);
        __asm__ volatile("dsb sy" ::: "memory");
        mdp[(kCtl + kCtlFlush) / 4] = 0x3;
        __asm__ volatile("dsb sy" ::: "memory");
        const uint64_t start = mach_absolute_time();
        native_dpu_more[32] = rd(kCtl + kCtlFlush);
        uint32_t waited = 0xffffffffU;
        for (unsigned spin = 0; spin < 2000; ++spin) {
            if (!(rd(kCtl + kCtlFlush) & 0x3)) {
                uint64_t ns = 0;
                absolutetime_to_nanoseconds(mach_absolute_time() - start, &ns);
                waited = uint32_t(ns / 1000);
                break;
            }
            IODelay(50);
        }
        native_dpu_more[33] = waited;
        native_dpu_more[34] = rd(kCtl + kCtlFlush);
        native_dpu_more[36] = rd(kIntf[0] + kFrameCount);
    }
    if (gDfpsTarget == 120u) {
        IOLog("liuqin-dfps: mapping DSI0/DSI1 for guarded %u Hz VFP check\n", gDfpsTarget);
        IODeviceMemory *m0 = IODeviceMemory::withRange(kDsi[0], kDsiBytes);
        IODeviceMemory *m1 = IODeviceMemory::withRange(kDsi[1], kDsiBytes);
        IOMemoryMap *map0 = m0 ? m0->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
        IOMemoryMap *map1 = m1 ? m1->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
        if (m0) m0->release();
        if (m1) m1->release();
        if (map0 && map1) {
            volatile uint32_t *dsi[2] = {
                reinterpret_cast<volatile uint32_t *>(map0->getVirtualAddress()),
                reinterpret_cast<volatile uint32_t *>(map1->getVirtualAddress()),
            };
            const uint32_t dsiCtrl0 = dsi[0][kDsiCtrl / 4], dsiCtrl1 = dsi[1][kDsiCtrl / 4];
            const uint32_t dsiActV0 = dsi[0][kDsiActiveV / 4], dsiActV1 = dsi[1][kDsiActiveV / 4];
            const uint32_t dsiTot0 = dsi[0][kDsiTotal / 4], dsiTot1 = dsi[1][kDsiTotal / 4];
            const uint32_t htotal = native_dpu_more[37] >> 16;
            const uint32_t period = native_dpu_stats[8];
            const uint32_t vtotal = (htotal && (period % htotal == 0u)) ? (period / htotal) : 0u;
            const uint32_t frames = native_dpu_stats[6] - native_dpu_stats[5], us = native_dpu_stats[18];
            const uint32_t counted = us ? uint32_t(uint64_t(frames) * 1000000000ull / us) : 0u;
            const uint32_t dsi0V = (dsiTot0 >> 16) + 1u, dsi1V = (dsiTot1 >> 16) + 1u;
            const uint32_t intfAct = rd(kCtl + kCtlIntfActive);
            const struct liuqin_dfps_plan plan = liuqin_dfps_plan_switch(counted, htotal, vtotal, dsi0V, dsi1V, gDfpsTarget);
            liuqin_dfps_stats[0] = uint32_t(plan.action);
            liuqin_dfps_stats[1] = counted;
            liuqin_dfps_stats[3] = vtotal;
            liuqin_dfps_stats[4] = dsiTot0;
            liuqin_dfps_stats[5] = dsiTot1;
            liuqin_dfps_stats[6] = intfAct;
            IOLog("liuqin-dfps: pre %u.%03u Hz htotal=%u vtotal=%u dsi0(ctrl=%#x actV=%#x tot=%#x v=%u) dsi1(ctrl=%#x actV=%#x tot=%#x v=%u) ctl0_intf=%#x -> %s\n",
                  counted / 1000, counted % 1000, htotal, vtotal, dsiCtrl0, dsiActV0, dsiTot0, dsi0V,
                  dsiCtrl1, dsiActV1, dsiTot1, dsi1V, intfAct, liuqin_dfps_action_name(plan.action));
            if (plan.action == LIUQIN_DFPS_SWITCH_VFP && (intfAct & 0x6u) == 0x6u && (dsiCtrl0 & 3u) == 3u && (dsiCtrl1 & 3u) == 3u) {
                const uint32_t newTot0 = liuqin_dfps_dsi_total(dsiTot0, plan.to_vtotal);
                const uint32_t newTot1 = liuqin_dfps_dsi_total(dsiTot1, plan.to_vtotal);
                // Stage double-buffered DSI host TOTAL update (master first, VFP-only -> ACTIVE_V unchanged).
                for (unsigned l = 0; l < 2; ++l) {
                    const uint32_t newTot = (l == 0) ? newTot0 : newTot1;
                    dsi[l][kDsiTimingDb / 4] = 1u;
                    __asm__ volatile("dsb sy" ::: "memory");
                    dsi[l][kDsiTotal / 4] = newTot;
                    __asm__ volatile("dsb sy" ::: "memory");
                    dsi[l][kDsiTimingFlush / 4] = 1u;
                    __asm__ volatile("dsb sy" ::: "memory");
                }
                // Update INTF1/INTF2 VSYNC_PERIOD_F0 (for VFP-only change on shared clock, (vtotal - vfp) is identical).
                for (unsigned i = 0; i < 2; ++i) {
                    const uint32_t b = kIntf[i];
                    mdp[(b + kVsyncPeriod) / 4] = plan.new_vsync_period;
                    mdp[(b + kConfig2) / 4] = rd(b + kConfig2) | kIntfConfig2DynamicRefresh;
                }
                __asm__ volatile("dsb sy" ::: "memory");
                mdp[(kCtl + kCtlIntfFlush) / 4] = (intfAct & 0x6u);
                __asm__ volatile("dsb sy" ::: "memory");
                mdp[(kCtl + kCtlFlush) / 4] = kCtlFlushIntf;
                __asm__ volatile("dsb sy" ::: "memory");
                const uint64_t flushStart = mach_absolute_time();
                uint32_t waited = 0xffffffffu;
                for (unsigned spin = 0; spin < 2000; ++spin) {
                    if (!(rd(kCtl + kCtlFlush) & kCtlFlushIntf)) {
                        uint64_t ns = 0;
                        absolutetime_to_nanoseconds(mach_absolute_time() - flushStart, &ns);
                        waited = uint32_t(ns / 1000u);
                        break;
                    }
                    IODelay(50);
                }
                IOSleep(4);
                for (unsigned l = 0; l < 2; ++l) {
                    dsi[l][kDsiTimingFlush / 4] = 0u;
                    dsi[l][kDsiTimingDb / 4] = 0u;
                }
                __asm__ volatile("dsb sy" ::: "memory");
                liuqin_dfps_stats[8] = waited;
                // Verify post-switch hardware refresh rate.
                const uint32_t f0 = rd(kIntf[0] + kFrameCount);
                const uint64_t t0 = mach_absolute_time();
                IOSleep(1000);
                const uint32_t f1 = rd(kIntf[0] + kFrameCount);
                uint64_t elapsedNs = 0;
                absolutetime_to_nanoseconds(mach_absolute_time() - t0, &elapsedNs);
                const uint32_t postUs = uint32_t(elapsedNs / 1000u);
                const uint32_t postHz = postUs ? uint32_t(uint64_t(f1 - f0) * 1000000000ull / postUs) : 0u;
                const uint32_t postPeriod = rd(kIntf[0] + kVsyncPeriod);
                const uint32_t postVt = htotal ? (postPeriod / htotal) : 0u;
                liuqin_dfps_stats[2] = postHz;
                liuqin_dfps_stats[7] = postVt;
                IOLog("liuqin-dfps: post %u.%03u Hz vtotal=%u flush_wait=%u us\n", postHz / 1000, postHz % 1000, postVt, waited);
            }
        } else {
            IOLog("liuqin-dfps: failed to map DSI0/DSI1\n");
        }
        if (map0) map0->release();
        if (map1) map1->release();
    }
    native_dpu_stats[0] = 3;
    map->release();
}
}  // namespace

extern "C" void sheng_dpu_probe(void) {
    if (&liuqin_int_vblank_start) liuqin_int_vblank_start();
    unsigned enabled = 0, dfps = 0;
    PE_parse_boot_argn("dpu", &enabled, sizeof enabled);
    PE_parse_boot_argn("dfps", &dfps, sizeof dfps);
    if ((!enabled && !dfps) || enabled > 3 || native_dpu_stats[0]) return;
    gLevel = enabled ? enabled : 1u;
    gDfpsTarget = dfps;
    thread_t thread = nullptr;
    if (kernel_thread_start(dpuThread, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);
    else native_dpu_stats[0] = uint32_t(-7);
}
