// SPDX-License-Identifier: BSD-2-Clause-Patent
// How fast the built-in panel really refreshes, and the rates macOS may choose from (patches/gopframebuffer/0005). The panel keeps the
// timing the boot loader gave it. Nothing here changes that timing: the registers are read, and the only write turns on the interface's
// frame and line counters when the boot loader left them off, as the vendor's driver always does.
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <kern/clock.h>
#include <stdarg.h>
#include <stdint.h>
#include "LiuqinPanelRate.h"

extern "C" {
unsigned liuqin_panel_rates(unsigned *rates, unsigned most);
size_t liuqin_panel_report(char *out, size_t capacity);
unsigned native_legacy_refresh_hz(void);
}

namespace {
constexpr uint64_t kDispCc = 0x0af00000, kIntf1 = 0x0ae36000, kIntf2 = 0x0ae37000, kDsi0 = 0x0ae94000, kDsi1 = 0x0ae96000;
constexpr uint32_t kGdsc = 0x9000, kAhb = 0x80a4, kMdpClock = 0x800c, kMdpRcg = 0x80ec;     // dispcc-sm8450.c
constexpr uint32_t kHsync = 0x08, kVsyncPeriod = 0x0c, kCountOn = 0xa8, kFrame = 0xac, kLine = 0xb0;       // sde_hw_intf.c
constexpr unsigned kWatchUs = 45000;    // two whole frames at 60 Hz, wherever it begins

struct Window {
    IOMemoryMap *map = nullptr;
    explicit Window(uint64_t base) {
        IODeviceMemory *memory = IODeviceMemory::withRange(base, base == kDispCc ? 0x10000 : 0x1000);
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

uint32_t frameNs(const Window &intf) {
    if ((intf.at(kCountOn) & 3u) != 3u) {
        intf.at(kCountOn) = 3u;
        __asm__ volatile("dsb sy" ::: "memory");
    }
    lq_panel_watch watch = {};
    for (const uint64_t began = nowNs();;) {
        const uint64_t before = nowNs();
        const uint32_t line = intf.at(kLine), frame = intf.at(kFrame);
        const uint64_t now = nowNs();
        lq_panel_look(&watch, line, frame, before, now);
        if (now - began > kWatchUs * 1000ull) return watch.best_ns;
        IODelay(5);
    }
}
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
            count = lq_panel_offer(mhz, line, frame, offered);
            IOLog("liuqin panel: %u.%03u Hz measured, line %u clocks, frame %u, up to %u Hz offered\n",
                  mhz / 1000, mhz % 1000, line, frame, offered[count - 1]);
        }
    } else IOLog("liuqin panel: the display's registers do not answer, 60 Hz offered\n");
    if (count > most) count = most;
    for (unsigned i = 0; i < count; ++i) rates[i] = offered[i];
    return count;
}

// kern.unixnu_panel: the panel's rate measured now, the rate macOS has chosen, and the registers that a change of the panel's own timing
// would start from. Reading only.
extern "C" size_t liuqin_panel_report(char *out, size_t capacity) {
    const Window cc(kDispCc);
    Text text = {out, capacity, 0};
    if (!answers(cc)) {
        text.add("panel: the display's registers do not answer\n");
        return text.at;
    }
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
        text.registers(d.name, d.w, 0x000, 0x040);
        text.registers(d.name, d.w, 0x0b8, 0x0c8);
        text.registers(d.name, d.w, 0x10c, 0x124);
        text.registers(d.name, d.w, 0x1e4, 0x1f0);
        text.registers(d.name, d.w, 0x2a0, 0x2a8);
    }
    text.registers("pll0", cc, 0x000, 0x02c);
    text.registers("mdp", cc, kMdpRcg, kMdpRcg + 8);
    return text.at;
}
