// SPDX-License-Identifier: BSD-2-Clause-Patent
// How fast the built-in panel really refreshes, the rates macOS may choose from (patches/gopframebuffer/0005), and the change to 144 Hz.
//
// The panel starts with the timing the boot loader gave it. The offer only reads, but for turning on the interface's frame and line
// counters when the boot loader left them off, as the vendor's driver always does. 144 Hz is offered when every register that would
// change has the value the vendor's formulas give for 120 Hz (LiuqinPanelRate.h); boot argument panel-144=0 leaves it out.
//
// Software cannot see a dark panel. So the display goes back to 120 Hz, for good until macOS chooses again, when the measured rate is not
// 144 Hz, when the display controller runs dry, when the touch controller stops, and when the display is turned off within half a minute
// after the change: somebody who sees nothing presses the power key.
//
// At 144 Hz the touch controller tells nothing of the pen (seen on the tablet with 0.6.0; yzddmr6/onepluspad-2pro-macos and
// UniXNU-xiaomipad8pro found the same on theirs). So while the pen is off the tablet's side the panel runs at 120 Hz, whatever macOS
// chose, and at 144 Hz again when it is back; boot argument pen-120=0 leaves that out.
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <kern/clock.h>
#include <stdarg.h>
#include <stdint.h>
#include <kern/thread.h>
#include <pexpert/pexpert.h>
#include "AppsSmmuLock.h"
#include "LiuqinPanelRate.h"
#include "QcomRpmh.h"
#include "ShengDpCore.h"

extern "C" {
unsigned liuqin_panel_rates(unsigned *rates, unsigned most);
size_t liuqin_panel_report(char *out, size_t capacity);
unsigned liuqin_panel_set(unsigned hz);
unsigned native_legacy_refresh_hz(void);
void native_legacy_panel_follow(unsigned hz) __attribute__((weak_import));
bool sheng_battery_pen_in_hand(void) __attribute__((weak_import));      // ShengBattery.cpp
volatile uint32_t native_panel_slowed;                                  // how often the panel went back to 120 Hz (TouchProbe.cpp)
extern volatile uint32_t native_legacy_panel_off;
extern volatile uint32_t native_touch_wake_diag[6] __attribute__((weak_import));    // [2]: how often the touch firmware's watchdog ran out
boolean_t pmap_valid_page(ppnum_t page);
extern volatile uint32_t native_ufs_dpu_smmu[24] __attribute__((weak_import)), native_ufs_dpu_state __attribute__((weak_import));
}

namespace {
constexpr uint64_t kDispCc = 0x0af00000, kIntf1 = 0x0ae36000, kIntf2 = 0x0ae37000, kDsi0 = 0x0ae94000, kDsi1 = 0x0ae96000,
                   kTop = 0x0ae01000, kCtl0 = 0x0ae16000, kRsc = 0x17a20000, kCmdDb = 0x80860000,
                   kPage = 0xf5fff000;   // the end of the external display's first buffer, which no picture reaches (ShengExternalDisplay.cpp)
constexpr uint32_t kGdsc = 0x9000, kAhb = 0x80a4, kMdpClock = 0x800c, kMdpRcg = 0x80ec;     // dispcc-sm8450.c
constexpr uint32_t kHsync = 0x08, kVsyncPeriod = 0x0c, kCountOn = 0xa8, kFrame = 0xac, kLine = 0xb0;       // sde_hw_intf.c
constexpr uint32_t kDisplayH = 0x3c;
constexpr uint32_t kStatus = 0x14, kClear = 0x18, kDry = 1u << 26 | 1u << 28;               // both interfaces' underrun, dpu_hw_interrupts.c
constexpr uint32_t kFlush = 0x18, kIntfActive = 0xf4, kIntfFlush = 0x110, kBoth = 1u << 1 | 1u << 2;    // dpu_hw_ctl.c, interfaces 1 and 2
constexpr uint32_t kDsiActiveH = 0x24, kDsiTotal = 0x2c, kDsiFlush = 0x1e4, kDsiDouble = 0x1e8,
                   kDsiControl = 0x04, kDsiStatus = 0x08, kDsiDma = 0x3c, kDsiDmaAt = 0x48, kDsiDmaBytes = 0x4c, kDsiDmaFifo = 0x50,
                   kDsiTrigger = 0x84, kDsiGo = 0x90, kDsiWhen = 0x100, kDsiInt = 0x110;     // dsi_ctrl_reg.h, dsi_ctrl_hw_2_2.c
constexpr uint32_t kCmdDbSize = 0x20000, kRscTcs = 0xd00, kLevelNominal = 256;
constexpr unsigned kOwnedTcs = 2;       // shared with the video processor, USB, the keyboard and the audio, under the apps SMMU lock
constexpr unsigned kTrialMs = 30000;
constexpr unsigned kWatchUs = 45000;    // two whole frames at 60 Hz, wherever it begins

struct Window {
    IOMemoryMap *map = nullptr;
    explicit Window(uint64_t base) {
        IODeviceMemory *memory = IODeviceMemory::withRange(base, base == kDispCc || base == kRsc ? 0x10000 : base == kCmdDb ? kCmdDbSize : 0x1000);
        map = memory ? memory->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
        if (memory) memory->release();
    }
    ~Window() {if (map) map->release();}
    volatile uint32_t &at(uint32_t offset) const {return reinterpret_cast<volatile uint32_t *>(map->getVirtualAddress())[offset / 4];}
};

// Whether the display's registers answer: its power domain is on and its bus clock runs. A read without them restarts the tablet.
bool answers(const Window &cc) {
    return cc.map && (cc.at(kGdsc) & 0x80000000u) && !(cc.at(kAhb) & 0x80000000u) && !(cc.at(kMdpClock) & 0x80000000u);
}

struct Text {
    char *out;
    size_t capacity, at;
    __attribute__((format(printf, 2, 3))) void add(const char *format, ...) {
        if (at + 1 >= capacity) return;
        va_list args;
        va_start(args, format);
        const int n = vsnprintf(out + at, capacity - at, format, args);
        va_end(args);
        if (n > 0) at = at + size_t(n) < capacity ? at + size_t(n) : capacity - 1;
    }
    void registers(const char *name, const Window &w, uint32_t from, uint32_t to) {
        add("%s+%03x", name, from);
        for (uint32_t o = from; o < to; o += 4) add(" %x", w.at(o));
        add("\n");
    }
};

uint64_t nowNs() {
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return ns;
}

void count(const Window &intf) {
    if ((intf.at(kCountOn) & 3u) == 3u) return;
    intf.at(kCountOn) = 3u;
    __asm__ volatile("dsb sy" ::: "memory");
}

uint32_t frameNs(const Window &intf) {
    count(intf);
    lq_panel_watch watch = {};
    for (const uint64_t began = nowNs();;) {
        const uint64_t before = nowNs();
        const uint32_t line = intf.at(kLine), frame = intf.at(kFrame);
        const uint64_t now = nowNs();
        lq_panel_look(&watch, line, frame, before, now);
        // A busy processor may leave this thread few looks: then it goes on until there is a measurement, for a second at the most.
        if (now - began > (watch.best_ns ? kWatchUs : 1000000u) * 1000ull) return watch.best_ns;
        IODelay(5);
    }
}

// The registers of a change of rate. Only made when the display answers.
struct Panel {
    const Window intf[2] = {Window(kIntf1), Window(kIntf2)}, dsi[2] = {Window(kDsi0), Window(kDsi1)}, top{kTop}, ctl{kCtl0};
    bool ok() const {return intf[0].map && intf[1].map && dsi[0].map && dsi[1].map && top.map && ctl.map;}
};
struct Timing {uint32_t intf[2][LQ_PANEL_INTF_REGS], dsi[2];};

Timing gHome, gFast;            // the boot loader's 120 Hz, and 144 Hz made from it
uint32_t gHomeMdp, gFastMdp;    // the display clock's configuration for each
bool gCan;                      // both are known
volatile bool gRuns;            // the panel has the fast timing
bool gRefused;                  // 144 Hz failed; macOS may ask for it again after it had another rate
bool gLowered;                  // macOS has 144 Hz and the panel 120, for the pen
bool gForPen = true;
bool gProven;                   // 144 Hz has lasted for half a minute under somebody's eyes
volatile unsigned gAsked;       // what macOS chose last
bool gVoted;
uint32_t gTouch;                // the touch watchdog's count at the change
volatile uint32_t gBusy, gWatched;
uint64_t gSince;
char gWhy[96] = "not looked at yet";

uint64_t since(uint64_t ns) {return (nowNs() - ns) / 1000000;}

// Where the links fetch the panel's setting from (tell below).
bool pageIsFree() {return !pmap_valid_page(ppnum_t(kPage >> PAGE_SHIFT));}

// Both timings from what the registers hold, or the reason why not. Reading only.
bool plan(const Window &cc, const Panel &p) {
    for (unsigned k = 0; k < 2; ++k) {
        for (unsigned i = 0; i < LQ_PANEL_INTF_REGS; ++i) gHome.intf[k][i] = p.intf[k].at(lq_panel_intf_offset[i]);
        if (const unsigned bad = lq_panel_intf_144(gHome.intf[k], gFast.intf[k])) {
            snprintf(gWhy, sizeof gWhy, "no: interface %u register %#x is %#x", k + 1, lq_panel_intf_offset[bad - 1], gHome.intf[k][bad - 1]);
            return false;
        }
        const uint32_t shown = p.intf[k].at(kDisplayH) >> 16, sent = p.dsi[k].at(kDsiActiveH) >> 16;
        gHome.dsi[k] = p.dsi[k].at(kDsiTotal);
        gFast.dsi[k] = lq_panel_dsi_144(gHome.dsi[k]);
        if (!gFast.dsi[k] || shown >= LQ_PANEL_LINE_144 || sent >= LQ_PANEL_LINE_144) {
            snprintf(gWhy, sizeof gWhy, "no: link %u total %#x, line ends %u and %u", k, gHome.dsi[k], shown, sent);
            return false;
        }
    }
    if ((p.ctl.at(kIntfActive) & kBoth) != kBoth) {
        snprintf(gWhy, sizeof gWhy, "no: control 0 drives interfaces %#x", p.ctl.at(kIntfActive));
        return false;
    }
    gHomeMdp = cc.at(kMdpRcg + 4);
    gFastMdp = lq_panel_mdp_144(lq_panel_pll_khz(cc.at(0x10), cc.at(0x14)), gHomeMdp);
    if (!gFastMdp) {
        snprintf(gWhy, sizeof gWhy, "no: display clock %#x of PLL %#x %#x", gHomeMdp, cc.at(0x10), cc.at(0x14));
        return false;
    }
    if (!pageIsFree()) {
        snprintf(gWhy, sizeof gWhy, "no: the page for the panel's setting is the kernel's");
        return false;
    }
    snprintf(gWhy, sizeof gWhy, "ready");
    return true;
}

// The multimedia supplies at their nominal level, which the display clock above 375 MHz needs. Raised once and never lowered, as the
// video processor's driver does with the same two (drivers/LiuqinVideo).
bool vote() {
    if (gVoted) return true;
    uint8_t *db = static_cast<uint8_t *>(IOMallocData(kCmdDbSize));
    const Window from(kCmdDb), rsc(kRsc);
    bool ok = db && from.map && rsc.map;
    if (ok) {
        for (uint32_t i = 0; i < kCmdDbSize; i += 4) {const uint32_t w = from.at(i); memcpy(db + i, &w, 4);}
        QcomRpmhResource mxc, mmcx;
        uint32_t mxcLevel = 0, mmcxLevel = 0;
        ok = !qcom_cmd_db_find(db, kCmdDbSize, "mxc.lvl", &mxc) && !qcom_rpmh_level_index(&mxc, kLevelNominal, &mxcLevel) &&
             !qcom_cmd_db_find(db, kCmdDbSize, "mmcx.lvl", &mmcx) && !qcom_rpmh_level_index(&mmcx, kLevelNominal, &mmcxLevel);
        AppsSmmuLock guard;
        ok = ok && guard.ready();
        const QcomRscLayout layout = qcom_rsc_layout(rsc.at(0));
        for (unsigned k = 0; ok && k < 2; ++k) {
            const uint32_t address = k ? mmcx.address : mxc.address, level = k ? mmcxLevel : mxcLevel;
            QcomRpmhWrite writes[16];
            const unsigned n = qcom_rpmh_active_request(&layout, kOwnedTcs, &address, &level, 1, writes, 16);
            for (unsigned i = 0; i < n; ++i) rsc.at(kRscTcs + writes[i].offset) = writes[i].value;
            IOSleep(2);
            const unsigned m = qcom_rpmh_finish(&layout, kOwnedTcs, writes, 16);
            for (unsigned i = 0; i < m; ++i) rsc.at(kRscTcs + writes[i].offset) = writes[i].value;
            ok = n && m;
        }
    }
    if (db) IOFreeData(db, kCmdDbSize);
    return gVoted = ok;
}

// The display clock's divider (clk-rcg2.c update_config). The change has no gap in the clock.
bool divide(const Window &cc, uint32_t cfg) {
    if (cc.at(kMdpRcg + 4) == cfg) return true;
    cc.at(kMdpRcg + 4) = cfg;
    __asm__ volatile("dsb sy" ::: "memory");
    cc.at(kMdpRcg) = cc.at(kMdpRcg) | 1u;
    for (unsigned i = 0; i < 500; ++i) {
        if (!(cc.at(kMdpRcg) & 1u)) return true;
        IODelay(1);
    }
    return false;
}

const char *gTold = "";         // why the last setting was not sent

uint32_t touchStops() {return &native_touch_wake_diag ? native_touch_wake_diag[2] : 0;}

// The panel's setting for a rate, over both links at once, in low power below the picture, as the vendor's driver sends it. The controllers
// fetch it from memory by themselves: from a page below 4 GiB that is not the kernel's, where the display may read. board.toml keeps it back
// on the tablets with 12 and 16 GB. With 8 GB the kernel has no memory down there at all; the page is ordinary memory of the "HLOS High"
// range that the 8 GB table leaves out. It gets back what it held.
bool tell(const Panel &p, bool fast) {
    gTold = "the display's memory is translated";
    if (!&native_ufs_dpu_smmu || !sheng_dp_smmu_untranslated(native_ufs_dpu_smmu) || (&native_ufs_dpu_state && native_ufs_dpu_state >> 31)) return false;
    gTold = "the page for it is the kernel's";
    if (!pageIsFree()) return false;
    const Window page(kPage);
    gTold = "the links are busy or off";
    if (!page.map) return false;
    for (const auto &d : p.dsi) if ((d.at(kDsiControl) & 7u) != 7u || (d.at(kDsiStatus) & 2u)) return false;   // video and commands on, idle
    uint32_t words[LQ_PANEL_SETTING_WORDS];
    lq_panel_setting(fast, words);
    gTold = "the page for it keeps nothing";
    uint32_t held[LQ_PANEL_SETTING_WORDS];
    bool kept = true;
    for (unsigned i = 0; i < LQ_PANEL_SETTING_WORDS; ++i) {held[i] = page.at(4 * i); page.at(4 * i) = words[i];}
    __asm__ volatile("dsb sy" ::: "memory");
    for (unsigned i = 0; i < LQ_PANEL_SETTING_WORDS; ++i) kept &= page.at(4 * i) == words[i];
    if (!kept) return false;
    gTold = "the links did not finish it";
    uint32_t dma[2], when[2], trigger[2];
    for (unsigned k = 0; k < 2; ++k) {
        const Window &d = p.dsi[k];
        dma[k] = d.at(kDsiDma);
        when[k] = d.at(kDsiWhen);
        trigger[k] = d.at(kDsiTrigger);
        d.at(kDsiTrigger) = (trigger[k] & ~7u) | 4u;                // begins when software says so
        const uint32_t v = d.at(0x28);                              // the picture's last line, where the front porch begins
        d.at(kDsiWhen) = 1u << 28 | ((v >> 16) + 1u);
        d.at(kDsiDma) = (dma[k] & ~(1u << 24 | 1u << 29 | 1u << 30)) | 1u << 31 | 1u << 28 | 1u << 26 | (k ? 0u : 1u << 30);
        d.at(kDsiDmaFifo) = d.at(kDsiDmaFifo) | 1u << 20 | 1u << 16;
        d.at(kDsiDmaAt) = uint32_t(kPage);
        d.at(kDsiDmaBytes) = sizeof words;
        d.at(kDsiInt) = (d.at(kDsiInt) & 0x02020202u) | 1u;         // forget the last one's end; the masks stay
    }
    __asm__ volatile("dsb sy" ::: "memory");
    IODelay(1);
    p.dsi[1].at(kDsiGo) = 1;
    p.dsi[0].at(kDsiGo) = 1;                                        // the master goes last, and both begin
    __asm__ volatile("dsb sy" ::: "memory");
    bool done = false;
    for (unsigned i = 0; !done && i < 50; ++i) {
        IOSleep(1);
        done = (p.dsi[0].at(kDsiInt) & 1u) && !((p.dsi[0].at(kDsiStatus) | p.dsi[1].at(kDsiStatus)) & 2u);
    }
    IOLog("liuqin panel: setting for %u Hz %s, interrupts %#x %#x, status %#x %#x\n", fast ? 144u : 120u, done ? "sent" : "not sent",
          p.dsi[0].at(kDsiInt), p.dsi[1].at(kDsiInt), p.dsi[0].at(kDsiStatus), p.dsi[1].at(kDsiStatus));
    if (done) for (unsigned i = 0; i < LQ_PANEL_SETTING_WORDS; ++i) page.at(4 * i) = held[i];
    if (done) for (unsigned k = 0; k < 2; ++k) {
        p.dsi[k].at(kDsiInt) = (p.dsi[k].at(kDsiInt) & 0x02020202u) | 1u;
        p.dsi[k].at(kDsiDma) = dma[k];
        p.dsi[k].at(kDsiWhen) = when[k];
        p.dsi[k].at(kDsiTrigger) = trigger[k];
    }
    return done;
}

// Both links and both interfaces get the timing, and take it over together at the next frame. Written in the first half of a picture, where
// more than a millisecond is left before that, and without interrupts in between.
bool write(const Panel &p, const Timing &t) {
    IOSimpleLock *quiet = IOSimpleLockAlloc();
    if (!quiet) return false;
    count(p.intf[0]);
    bool done = false;
    for (unsigned tries = 0; !done && tries < 5000; ++tries) {
        const IOInterruptState state = IOSimpleLockLockDisableInterrupt(quiet);
        const uint32_t line = p.intf[0].at(kLine);
        if (line > 300 && line < 1500) {
            for (const auto &d : p.dsi) d.at(kDsiDouble) = 1;
            for (unsigned k = 0; k < 2; ++k) {
                p.dsi[k].at(kDsiTotal) = t.dsi[k];
                for (unsigned i = 0; i < LQ_PANEL_INTF_REGS; ++i) p.intf[k].at(lq_panel_intf_offset[i]) = t.intf[k][i];
            }
            __asm__ volatile("dsb sy" ::: "memory");
            for (const auto &d : p.dsi) d.at(kDsiFlush) = 1;
            p.ctl.at(kIntfFlush) = kBoth;
            p.ctl.at(kFlush) = 1u << 31;
            __asm__ volatile("dsb sy" ::: "memory");
            done = true;
        }
        IOSimpleLockUnlockEnableInterrupt(quiet, state);
        if (!done) IODelay(20);
    }
    IOSimpleLockFree(quiet);
    IOSleep(40);    // more than two frames at any rate
    return done;
}

// Whether an interface ran dry since the last time, and forgets it.
bool ranDry(const Panel &p) {
    const uint32_t dry = p.top.at(kStatus) & kDry;
    if (dry) p.top.at(kClear) = dry;
    return dry;
}

void home(const Window &cc, const Panel &p, const char *why) {
    const bool back = write(p, gHome) && lq_panel_rate(lq_panel_millihertz(frameNs(p.intf[0]))) == 120u;
    if (back) divide(cc, gHomeMdp);
    (void)tell(p, false);
    gRuns = false;
    gRefused = true;
    __atomic_add_fetch(&native_panel_slowed, 1u, __ATOMIC_RELEASE);
    snprintf(gWhy, sizeof gWhy, "%s, %s", why, back ? "back at 120" : "120 did not come back");
    IOLog("liuqin panel: %s\n", gWhy);
}

struct Turn {   // one change at a time
    Turn() {while (__atomic_exchange_n(&gBusy, 1u, __ATOMIC_ACQUIRE)) IOSleep(5);}
    ~Turn() {__atomic_store_n(&gBusy, 0u, __ATOMIC_RELEASE);}
};

bool penInHand() {return gForPen && &sheng_battery_pen_in_hand && sheng_battery_pen_in_hand();}

// To 144 Hz; false when it did not come about, and the panel is at 120 then.
bool quicken(const Window &cc, const Panel &p) {
    if (!vote()) {snprintf(gWhy, sizeof gWhy, "no: the supplies' vote failed"); return false;}
    if (!divide(cc, gFastMdp)) {
        divide(cc, gHomeMdp);
        snprintf(gWhy, sizeof gWhy, "no: the display clock did not change");
        return false;
    }
    gTouch = touchStops();
    if (!tell(p, true)) {
        divide(cc, gHomeMdp);
        gRefused = true;
        snprintf(gWhy, sizeof gWhy, "no: the panel's setting was not sent, %s", gTold);
        return false;
    }
    if (!write(p, gFast)) {
        divide(cc, gHomeMdp);
        (void)tell(p, false);
        snprintf(gWhy, sizeof gWhy, "no: the line counter stands still");
        return false;
    }
    (void)ranDry(p);
    const uint32_t mhz = lq_panel_millihertz(frameNs(p.intf[0]));
    if (lq_panel_rate(mhz) != 144u || ranDry(p)) {
        home(cc, p, lq_panel_rate(mhz) != 144u ? "144 was not reached" : "144 ran dry at once");
        return false;
    }
    gRuns = true;
    snprintf(gWhy, sizeof gWhy, "running");
    IOLog("liuqin panel: 144 chosen, %u.%03u Hz measured\n", mhz / 1000, mhz % 1000);
    return true;
}

void lower() {
    gLowered = true;
    gRefused = false;
    snprintf(gWhy, sizeof gWhy, "120 while the pen is off the tablet");
}

// One look. Returns the rate macOS is to make its pictures at when the panel's has changed, 0 when it has not.
unsigned look(unsigned &dry) {
    const Window cc(kDispCc);
    if (!answers(cc)) return 0;
    const Panel p;
    if (!p.ok()) return 0;
    const bool off = native_legacy_panel_off;
    if (!gRuns) {
        if (off || penInHand()) return 0;
        gLowered = false;               // the pen is back
        if (!gProven) gSince = nowNs();
        dry = 0;
        return quicken(cc, p) ? 144 : 0;
    }
    if (since(gSince) >= kTrialMs) gProven = true;
    dry = ranDry(p) ? dry + 1 : 0;
    if (dry >= 3) home(cc, p, "144 ran dry");
    else if (touchStops() - gTouch >= 2) home(cc, p, "touch stopped at 144");
    else if (since(gSince) < kTrialMs && off) home(cc, p, "turned off within 30 s of 144");
    else if (!off && penInHand()) {home(cc, p, "the pen was taken"); lower();}
    else return 0;
    return 120;
}

// Runs while macOS has 144 Hz: ten looks a second for the first half minute, then one.
void watch(void *, wait_result_t) {
    unsigned dry = 0;
    for (;;) {
        IOSleep(gRuns && since(gSince) < kTrialMs ? 100 : 1000);
        unsigned hz = 0;
        bool over = false;
        {
            Turn turn;
            if (gRuns || gLowered) hz = look(dry);
            over = !gRuns && !gLowered;
            if (over) __atomic_store_n(&gWatched, 0u, __ATOMIC_RELEASE);
        }
        // Not within the turn: the display driver waits for one while macOS sets a rate. What macOS chose in between counts.
        if (hz && &native_legacy_panel_follow) {
            native_legacy_panel_follow(hz);
            if (const unsigned asked = gAsked; asked != 144) native_legacy_panel_follow(asked);
        }
        if (over) break;
    }
}

bool watched() {
    thread_t thread;
    if (__atomic_exchange_n(&gWatched, 1u, __ATOMIC_ACQ_REL)) return true;
    if (kernel_thread_start(watch, nullptr, &thread) != KERN_SUCCESS) {
        __atomic_store_n(&gWatched, 0u, __ATOMIC_RELEASE);
        return false;
    }
    thread_deallocate(thread);
    return true;
}
}

// The rate macOS chose. The panel runs at 144 Hz for that one and at the boot loader's rate for all others. Returns the rate macOS shall
// make pictures at: what it chose, or 120 when 144 Hz did not come about.
extern "C" unsigned liuqin_panel_set(unsigned hz) {
    if (!gCan) return hz;
    Turn turn;
    gAsked = hz;
    if (hz != 144) gRefused = gLowered = false;
    if ((hz == 144) == gRuns) return hz;
    if (gRefused || gLowered) return 120;    // macOS sets its mode again by itself, as after a sleep
    const Window cc(kDispCc);
    if (!answers(cc)) return hz == 144 ? 120 : hz;
    const Panel p;
    if (!p.ok()) return hz == 144 ? 120 : hz;
    if (hz != 144) {
        home(cc, p, "another rate chosen");
        gRefused = false;
        return hz;
    }
    gSince = nowNs();
    if (penInHand()) {
        if (watched()) lower();
        return 120;
    }
    if (!quicken(cc, p)) return 120;
    gSince = nowNs();
    if (!watched()) {
        home(cc, p, "nobody to watch 144");
        return 120;
    }
    return 144;
}

// Asked once, by the display driver before it publishes its modes. Without an answer from the hardware macOS gets 60 Hz alone.
extern "C" unsigned liuqin_panel_rates(unsigned *rates, unsigned most) {
    unsigned offered[LQ_PANEL_MOST_RATES] = {60};
    unsigned count = 1;
    const Window cc(kDispCc);
    if (answers(cc)) {
        const Window intf(kIntf1);
        if (intf.map) {
            const uint32_t line = intf.at(kHsync) >> 16, frame = intf.at(kVsyncPeriod), mhz = lq_panel_millihertz(frameNs(intf));
            unsigned wanted = 1;
            PE_parse_boot_argn("panel-144", &wanted, sizeof wanted);
            unsigned forPen = 1;
            PE_parse_boot_argn("pen-120", &forPen, sizeof forPen);
            gForPen = forPen != 0;
            if (!wanted) snprintf(gWhy, sizeof gWhy, "no: panel-144=0");
            else if (lq_panel_rate(mhz) != 120u) snprintf(gWhy, sizeof gWhy, "no: the panel does not run at 120");
            else {
                const Panel p;
                gCan = p.ok() && plan(cc, p);
            }
            count = lq_panel_offer(mhz, line, frame, gCan, offered);
            IOLog("liuqin panel: %u.%03u Hz measured, line %u clocks, frame %u, up to %u Hz offered\n",
                  mhz / 1000, mhz % 1000, line, frame, offered[count - 1]);
            IOLog("liuqin panel: 144 Hz %s\n", gWhy);
        }
    } else IOLog("liuqin panel: the display's registers do not answer, 60 Hz offered\n");
    if (count > most) count = most;
    for (unsigned i = 0; i < count; ++i) rates[i] = offered[i];
    return count;
}

// Why the panel is slower than the 144 Hz macOS has chosen: 0 it is not, 1 for the pen, 2 because 144 Hz did not come about or did not
// last (kern.unixnu_panel says what happened). MiPadTools shows it (LiuqinStatus.cpp).
extern "C" unsigned liuqin_panel_held(void) {
    if (!gCan || gAsked != 144 || gRuns) return 0;
    return gLowered ? 1 : 2;
}

// kern.unixnu_panel: the panel's rate measured now, the rate macOS has chosen, and the registers that a change of the panel's own timing
// starts from. Reading only.
extern "C" size_t liuqin_panel_report(char *out, size_t capacity) {
    const Window cc(kDispCc);
    Text text = {out, capacity, 0};
    if (!answers(cc)) {
        text.add("panel: the display's registers do not answer\n");
        return text.at;
    }
    text.add("144 Hz: %s\n", gWhy);
    const Window one(kIntf1), two(kIntf2), dsi0(kDsi0), dsi1(kDsi1);
    if (one.map) {
        const uint32_t mhz = lq_panel_millihertz(frameNs(one));
        text.add("panel: %u.%03u Hz, macOS %u Hz\n", mhz / 1000, mhz % 1000, native_legacy_refresh_hz());
    }
    const struct {const char *name; const Window &w;} intfs[] = {{"intf1", one}, {"intf2", two}}, dsis[] = {{"dsi0", dsi0}, {"dsi1", dsi1}};
    for (const auto &i : intfs) {
        if (!i.w.map) continue;
        text.registers(i.name, i.w, 0x000, 0x06c);
        text.registers(i.name, i.w, 0x0a8, 0x0b4);
        text.registers(i.name, i.w, 0x170, 0x174);
        text.registers(i.name, i.w, 0x268, 0x280);
    }
    for (const auto &d : dsis) {
        if (!d.w.map) continue;
        text.registers(d.name, d.w, 0x000, 0x054);
        text.registers(d.name, d.w, 0x084, 0x088);
        text.registers(d.name, d.w, 0x100, 0x108);
        text.registers(d.name, d.w, 0x0b8, 0x0c8);
        text.registers(d.name, d.w, 0x10c, 0x124);
        text.registers(d.name, d.w, 0x1e4, 0x1f0);
        text.registers(d.name, d.w, 0x2a0, 0x2a8);
    }
    const Window top(kTop), ctl(kCtl0);
    if (top.map) text.registers("top", top, 0x010, 0x018);
    if (ctl.map) {
        text.registers("ctl0", ctl, 0x014, 0x01c);
        text.registers("ctl0", ctl, 0x0f4, 0x0f8);
        text.registers("ctl0", ctl, 0x110, 0x114);
    }
    text.registers("pll0", cc, 0x000, 0x02c);
    text.registers("mdp", cc, kMdpRcg, kMdpRcg + 8);
    return text.at;
}
