#!/usr/bin/env python3
"""Host check of the built-in panel's refresh rates: what the interface's counters are taken for (package/LiuqinPanelRate.*, run on registers
that are made up here), and what the display driver does with the rates (patches/gopframebuffer/0005, its own methods)."""
import re
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PATCH = ROOT / 'patches/gopframebuffer/0005-refresh-rates.patch'

KIT = r"""
#pragma once
#include <cassert>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#define IOLog(...) snprintf(gLine, sizeof gLine, __VA_ARGS__)
inline char gLine[400];
inline uint64_t gNow = 1;
inline uint64_t mach_absolute_time() {return gNow;}
inline void absolutetime_to_nanoseconds(uint64_t t, uint64_t *ns) {*ns = t;}
inline void nanoseconds_to_absolutetime(uint64_t ns, uint64_t *t) {*t = ns;}
void IODelay(unsigned us);
enum {kIOMapAnywhere = 1, kIOMapInhibitCache = 2};
inline uint32_t gCc[0x4000], gIntf[2][0x400], gDsi[2][0x400];
inline int gMaps; inline bool gDisplayMapped;
struct IOMemoryMap {uint32_t *to; uintptr_t getVirtualAddress() {return uintptr_t(to);} void release() {--gMaps; delete this;}};
struct IODeviceMemory {
	uint64_t base;
	static IODeviceMemory *withRange(uint64_t b, uint64_t) {return new IODeviceMemory{b};}
	IOMemoryMap *map(int) {
		uint32_t *to = base == 0xaf00000 ? gCc : base == 0xae36000 ? gIntf[0] : base == 0xae37000 ? gIntf[1] : base == 0xae94000 ? gDsi[0] : gDsi[1];
		if (to != gCc) gDisplayMapped = true;
		++gMaps; return new IOMemoryMap{to};
	}
	void release() {delete this;}
};
"""

TEST = r"""
#include "kit.h"
#include "LiuqinPanelRate.cpp"
#include <vector>
static uint64_t gFrameNs; static bool gCounts = true; static unsigned gStalls;
void IODelay(unsigned us) {
	gNow += us * 1000 + 700;
	if (gStalls && gNow % 9973 < 40) gNow += gStalls * 1000;   // the thread was off the processor
	if (gCounts && (gIntf[0][0xa8 / 4] & 3) == 3) {gIntf[0][0xb0 / 4] = uint32_t(gNow % gFrameNs * 3122 / gFrameNs); gIntf[0][0xac / 4] = uint32_t(gNow / gFrameNs);}
}
extern "C" unsigned native_legacy_refresh_hz(void) {return 77;}
static std::vector<unsigned> ask(double hz, uint32_t line, uint32_t frame) {
	gFrameNs = hz ? uint64_t(1e9 / hz) : 1; gCounts = hz != 0; gIntf[0][2] = line << 16 | 2; gIntf[0][3] = frame; gIntf[0][0xb0 / 4] = 0;
	unsigned r[4] = {}; const unsigned n = liuqin_panel_rates(r, 4); assert(!gMaps); return {r, r + n};
}
typedef std::vector<unsigned> V;

// The driver's methods.
namespace driver {
static unsigned gVsync; static V gBoard; static bool gHasBoard;
struct IOService; struct OSObject {virtual ~OSObject() {}};
typedef int IOReturn; enum {kIOReturnSuccess, kIOReturnBadArgument = 9};
struct IOWorkLoop {IOReturn runAction(IOReturn (*a)(OSObject *, void *, void *, void *, void *), OSObject *o) {return a(o, nullptr, nullptr, nullptr, nullptr);}};
struct Timer {uint64_t at = 0; void wakeAtTime(uint64_t t) {at = t;}};
#define PE_parse_boot_argn(name, to, size) (*(to) = gVsync)
static unsigned board(unsigned *r, unsigned most) {unsigned n = 0; for (unsigned v : gBoard) if (n < most) r[n++] = v; return n;}
static unsigned (*liuqin_panel_rates_at)(unsigned *, unsigned) = board;
#define liuqin_panel_rates (*liuqin_panel_rates_at)
static unsigned gRates[4], gRateCount; static volatile unsigned gRateHz;
static constexpr uint64_t kDisplayColorID = 100, kDisplayTimingID = 1000;
static unsigned gPublished;
static bool native_legacy_set_refresh_properties(void *) {++gPublished; return true;}
struct NativeLegacyDisplay : OSObject {
	IOWorkLoop loop; Timer timer, *vsyncTimer = &timer; bool vsyncArmed = true, gopHwVblank = false;
	uint64_t vsyncInterval = 0, vsyncNext = 0, vsyncPllAnchor = 5, vsyncPllMaxSlew = 0, measuredPeriod = 5, lastConfirmedLatchAbs = 5; unsigned vsyncHz = 0;
	struct {void reset() {}} periodEst;
	IOWorkLoop *getWorkLoop() {return &loop;}
	IOReturn choose(uint32_t colorID, uint32_t timingID) {
MODE
		return kIOReturnSuccess;
	}
METHODS
};
}

int main() {
	gCc[0x9000 / 4] = 0x80000000; gCc[0x80a4 / 4] = 1; gCc[0x800c / 4] = 1;
	// The counters are off after the boot loader and get turned on; every rate of the panel is told from its neighbours.
	assert((ask(119.96, 448, 448 * 3122) == V{60, 120})); assert(gIntf[0][0xa8 / 4] == 3);
	assert((ask(143.743, 374, 374 * 3122) == V{60, 144})); assert((ask(89.99, 598, 598 * 3122) == V{60, 90}));
	assert((ask(60.0, 448, 448 * 6244) == V{60})); assert((ask(48, 0, 0) == V{60}));
	// What was measured counts, not what the timing says; without a measurement the timing does; without both it is 60 alone.
	assert((ask(60.1, 448, 448 * 3122) == V{60}));
	assert((ask(0, 448, 448 * 3122) == V{60, 120})); assert((ask(0, 374, 374 * 3122) == V{60, 144})); assert((ask(0, 449, 5) == V{60}));
	// The thread is off the processor now and then, at every place in the frame: never another rate.
	for (unsigned at = 0; at < 60; ++at) {
		gNow += 137000; gStalls = 300 + at * 40;
		assert((ask(120, 448, 448 * 3122) == V{60, 120})); assert((ask(144, 374, 374 * 3122) == V{60, 144})); assert((ask(60, 448, 448 * 6244) == V{60}));
	}
	gStalls = 0;
	// The report fits, ends in a line, and says both rates; a small buffer is not overrun.
	ask(120, 448, 448 * 3122); char text[4096]; for (auto &b : gDsi) for (auto &v : b) v = 0xffffffff;
	size_t n = liuqin_panel_report(text, sizeof text); assert(n == strlen(text) && n < 3500 && text[n - 1] == '\n');
	assert(!strncmp(text, "panel: 1", 8) && strstr(text, "macOS 77 Hz") && strstr(text, "dsi1+2a0") && strstr(text, "mdp+80ec"));
	char small[64]; memset(small, 'x', sizeof small); n = liuqin_panel_report(small, 40); assert(n == 39 && !small[39] && small[40] == 'x'); assert(!gMaps);
	// A display without power or clocks is not touched.
	for (auto at : {0x9000, 0x80a4, 0x800c}) {
		const uint32_t was = gCc[at / 4]; gCc[at / 4] = at == 0x9000 ? 0 : 0x80000001; gDisplayMapped = false;
		assert((ask(120, 448, 448 * 3122) == V{60})); liuqin_panel_report(text, sizeof text); assert(!gDisplayMapped && strstr(text, "do not answer")); gCc[at / 4] = was;
	}

	using namespace driver;
	NativeLegacyDisplay d;
	auto start = [&](unsigned vsync, V board) {gVsync = vsync; gBoard = board; gRateHz = 0; gPublished = 0; d.pickRates();};
	start(120, {60, 120}); assert(gRateCount == 2 && gRateHz == 120); start(60, {60, 120}); assert(gRateHz == 60);
	start(144, {60, 120}); assert(gRateHz == 120); start(120, {60}); assert(gRateHz == 60 && gRateCount == 1); start(120, {60, 144}); assert(gRateHz == 60);
	start(120, {}); assert(gRateCount == 1 && gRates[0] == 120 && !gRateHz); start(0, {60, 120}); assert(gRateCount == 1 && gRates[0] == 60 && !gRateHz);
	start(120, {60, 120});
	assert(d.choose(100, 1001) == 0 && !gPublished);   // the one it runs at
	assert(d.choose(100, 1000) == 0 && gRateHz == 60 && gPublished == 1 && d.vsyncHz == 60 && d.vsyncInterval == 16666666 && d.timer.at == gNow + 16666666);
	assert(!d.vsyncPllAnchor && !d.measuredPeriod);
	assert(d.choose(100, 1002) == 9 && d.choose(100, 999) == 9 && d.choose(101, 1001) == 9 && gRateHz == 60);
	d.vsyncArmed = false; d.timer.at = 0; assert(d.choose(100, 1001) == 0 && d.vsyncHz == 120 && !d.timer.at && gPublished == 2);
	d.vsyncTimer = nullptr; assert(d.choose(100, 1000) == 0 && gRateHz == 60);
	puts("panel rates: ok");
}
"""


def method(added, head):
    """A method that the patch adds as a whole, by its first line."""
    lines = added.split('\n')
    at = next(i for i, line in enumerate(lines) if line.startswith('    ' + head))
    end = next(i for i in range(at, len(lines)) if lines[i] == '    }')
    return '\n'.join(lines[at:end + 1])


def main():
    added = '\n'.join(line[1:] for line in PATCH.read_text().split('\n') if line.startswith('+') and not line.startswith('+++'))
    methods = '\n'.join(method(added, head) for head in ('static void pickRates()', 'void retimeVsync(', 'void setRate('))
    mode = re.search(r'^        if\(colorID!=.*\n        setRate\(.*$', added, re.M).group(0)
    with tempfile.TemporaryDirectory() as folder:
        folder = Path(folder)
        for name in ('IOKit/IODeviceMemory.h', 'IOKit/IOLib.h', 'kern/clock.h'):
            (folder / name).parent.mkdir(exist_ok=True)
            (folder / name).write_text('#include "kit.h"\n')
        (folder / 'kit.h').write_text(KIT)
        # The barrier is this processor's own; the check runs on others too.
        (folder / 'LiuqinPanelRate.cpp').write_text((ROOT / 'package/LiuqinPanelRate.cpp').read_text().replace('"dsb sy"', '""'))
        (folder / 'test.cpp').write_text(TEST.replace('METHODS', methods).replace('MODE', mode))
        subprocess.run(['c++', '-std=c++20', '-Wall', '-Wextra', '-Werror', '-Wno-address', '-Wno-unused-parameter', '-Wno-unused-variable', '-g', '-fsanitize=address,undefined',
                        '-I', folder, '-I', ROOT / 'package', folder / 'test.cpp', '-o', folder / 'test'], check=True)
        subprocess.run([folder / 'test'], check=True)


if __name__ == '__main__':
    main()
