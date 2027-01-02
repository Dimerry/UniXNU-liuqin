#!/usr/bin/env python3
"""Host check of the built-in panel's refresh rates: what the interface's counters are taken for (package/LiuqinPanelRate.*, run on registers
that are made up here), the change to 144 Hz and back on a model of both interfaces and both links, and what the display driver does with the rates (patches/gopframebuffer/0005, its own methods)."""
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
#include <cstdlib>
#define IOLog(...) snprintf(gLine, sizeof gLine, __VA_ARGS__)
inline char gLine[400];
inline uint64_t gNow = 1;
inline uint64_t mach_absolute_time() {return gNow;}
inline void absolutetime_to_nanoseconds(uint64_t t, uint64_t *ns) {*ns = t;}
inline void nanoseconds_to_absolutetime(uint64_t ns, uint64_t *t) {*t = ns;}
void IODelay(unsigned us);
inline void IOSleep(unsigned ms) {for (unsigned i = 0; i < ms * 10; ++i) IODelay(100);}
inline void *IOMallocData(size_t n) {return malloc(n);}
inline void IOFreeData(void *p, size_t) {free(p);}
typedef int IOSimpleLock, IOInterruptState;
inline IOSimpleLock gQuiet; inline int gHeld;
inline IOSimpleLock *IOSimpleLockAlloc() {return &gQuiet;}
inline void IOSimpleLockFree(IOSimpleLock *) {assert(!gHeld);}
inline int IOSimpleLockLockDisableInterrupt(IOSimpleLock *) {++gHeld; return 0;}
inline void IOSimpleLockUnlockEnableInterrupt(IOSimpleLock *, int) {--gHeld;}
typedef void *thread_t; typedef int wait_result_t;
inline void (*gThread)(void *, wait_result_t); inline unsigned gThreads;
enum {KERN_SUCCESS};
inline int kernel_thread_start(void (*f)(void *, wait_result_t), void *, thread_t *) {gThread = f; ++gThreads; return 0;}
inline void thread_deallocate(thread_t) {}
inline unsigned gNo144;
typedef uint32_t ppnum_t; typedef int boolean_t;
#define PAGE_SHIFT 14
#define PAGE_SIZE 16384u
inline uint32_t gPage[0x400]; inline bool gKernels, gEight;   // the page is the kernel's; 8 GB, where nothing below 4 GiB is
inline bool PE_parse_boot_argn(const char *name, void *to, unsigned) {if (strcmp(name, "panel-144") || !gNo144) return false; *(unsigned *)to = 0; return true;}
enum {kIOMapAnywhere = 1, kIOMapInhibitCache = 2};
inline uint32_t gCc[0x4000], gIntf[2][0x400], gDsi[2][0x400], gTop[0x400], gCtl[0x400], gRsc[0x4000], gDb[0x8000];
inline int gMaps; inline bool gDisplayMapped;
struct IOMemoryMap {uint32_t *to; uintptr_t getVirtualAddress() {return uintptr_t(to);} void release() {--gMaps; delete this;}};
struct IODeviceMemory {
	uint64_t base;
	static IODeviceMemory *withRange(uint64_t b, uint64_t) {return new IODeviceMemory{b};}
	IOMemoryMap *map(int) {
		uint32_t *to = base == 0xaf00000 ? gCc : base == 0xae36000 ? gIntf[0] : base == 0xae37000 ? gIntf[1] : base == 0xae94000 ? gDsi[0] : base == 0xae96000 ? gDsi[1]
			: base == 0xae01000 ? gTop : base == 0xae16000 ? gCtl : base == 0x17a20000 ? gRsc : base == 0x80860000 ? gDb : base == 0xf5fff000 ? gPage : nullptr;
		assert(to);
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
static uint64_t gFrameNs, gBegan; static uint32_t gFrame; static bool gCounts = true; static unsigned gStalls, gLatches;
static bool gDry, gDeaf, gSettingLost, gBusy2; static unsigned gSetting; static uint64_t gRan; static unsigned gVotes, gWrongRate;
extern "C" {
bool sm8550_apps_smmu_lock(void) {return true;} void sm8550_apps_smmu_unlock(void) {}
int qcom_cmd_db_find(const uint8_t *, size_t, const char *name, QcomRpmhResource *out) {out->address = !strcmp(name, "mxc.lvl") ? 1 : !strcmp(name, "mmcx.lvl") ? 2 : 0; return !out->address;}
int qcom_rpmh_level_index(const QcomRpmhResource *, uint32_t level, uint32_t *index) {assert(level == 256); *index = 7; return 0;}
QcomRscLayout qcom_rsc_layout(uint32_t) {return {};}
unsigned qcom_rpmh_active_request(const QcomRscLayout *, unsigned tcs, const uint32_t *a, const uint32_t *v, unsigned n, QcomRpmhWrite *w, unsigned) {
	assert(tcs == 2 && n == 1 && *v == 7); gVotes |= *a; *w = {0, 0}; return 1;}
unsigned qcom_rpmh_finish(const QcomRscLayout *, unsigned, QcomRpmhWrite *w, unsigned) {*w = {0, 0}; return 1;}
volatile uint32_t native_legacy_panel_off, native_touch_wake_diag[6];
boolean_t pmap_valid_page(ppnum_t page) {return gKernels || (!gEight && page != 0xf5fff000u >> 14);}
volatile uint32_t native_ufs_dpu_smmu[24] = {1u << 31, 0, 0, 0, 0, 0, 1u << 16}, native_ufs_dpu_state;
static unsigned gFollowed; static uint64_t gFollows; static bool gHand;
void native_legacy_panel_follow(unsigned hz) {gFollowed = hz; gFollows = gFollows * 1000 + hz;}
bool sheng_battery_pen_in_hand(void) {return gHand;}
}
static uint32_t mdpKhz() {return lq_panel_mdp_khz(lq_panel_pll_khz(gCc[4], gCc[5]), gCc[0x80f0 / 4]);}
// The hardware's side: what was written takes effect at the next frame, and only as a whole.
static void frameBegins() {
	const bool ctl = gCtl[0x18 / 4] >> 31, links = gDsi[0][0x1e4 / 4] && gDsi[1][0x1e4 / 4];
	assert(ctl == links); if (!ctl || gDeaf) return;
	assert(gCtl[0x110 / 4] == 6 && gDsi[0][0x1e8 / 4] == 1 && gDsi[1][0x1e8 / 4] == 1);
	const uint32_t line = gIntf[0][2] >> 16;
	for (unsigned k = 0; k < 2; ++k) {
		const uint32_t *i = gIntf[k];
		assert(i[2] >> 16 == line && i[3] == line * 3122 && i[5] == 2 * line && i[7] == 216 * line && i[9] == 3096 * line - 1 && i[0x170 / 4] == 3121 * line + 1);
		assert(gDsi[k][0x2c / 4] == (3121u << 16 | (line - 1))); gDsi[k][0x1e4 / 4] = 0;
	}
	if (line == 374) assert(mdpKhz() >= 424500 && mdpKhz() <= 500100 && gVotes == 3);
	gFrameNs = uint64_t(double(gIntf[0][3]) * 1e9 / (120.0 * 448 * 3122)); if (gWrongRate) gFrameNs = 1000000000 / gWrongRate; gCtl[0x18 / 4] = 0; ++gLatches;
}
// The links' command engines: a write of 1 to the end's bit clears it (the other end's bit always stands here), both triggers begin one
// transfer, which the panel takes when it is the vendor's packets in low power below the picture.
static void links() {
	for (auto &d : gDsi) if (d[0x110 / 4] == 1) d[0x110 / 4] = 0x10000;
	const uint32_t go = gDsi[0][0x90 / 4] + gDsi[1][0x90 / 4]; if (!go) return;
	assert(go == 2 && gVotes == 3);
	for (unsigned k = 0; k < 2; ++k) {
		uint32_t *d = gDsi[k]; assert(d[0x3c / 4] == (k ? 0x94000000 : 0xd4000000) && d[0x100 / 4] == (1u << 28 | 3097) && d[0x48 / 4] == 0xf5fff000 && d[0x4c / 4] == 24);
		assert(d[0x110 / 4] == 0x10000 && (d[0x84 / 4] & 7) == 4); d[0x90 / 4] = 0; if (!gSettingLost) d[0x110 / 4] |= 1;
	}
	if (gSettingLost) return;
	const uint8_t *b = (const uint8_t *)gPage; const uint8_t head[4] = {2, 0, 0x39, 0x40}, last[4] = {2, 0, 0x39, 0xc0};
	assert(!memcmp(b, head, 4) && !memcmp(b + 8, head, 4) && !memcmp(b + 16, last, 4) && b[4] == 0xff && b[5] == 0x10 && b[12] == 0xb3 && b[20] == 0xb2);
	gSetting = b[13] == 0 && b[21] == 0 ? 144 : b[13] == 0x40 && b[21] == 0x91 ? 120 : 0; assert(gSetting);
}
// What happens while the watching thread runs: each at its time, and not within a change.
struct Event {uint64_t at; void (*what)();}; static std::vector<Event> gEvents;
void IODelay(unsigned us) {
	assert(!gHeld);
	if (!gBusy && !gEvents.empty() && gNow >= gEvents[0].at) {const auto e = gEvents[0]; gEvents.erase(gEvents.begin()); e.what();}
	links(); if (gBusy2 && gNow - gRan > 2000000) gRan = gNow += 41000000;   // 2 ms of the processor, 41 ms without
	gNow += us * 1000 + 700;
	if (gStalls && gNow % 9973 < 40) gNow += gStalls * 1000;   // the thread was off the processor
	gTop[5] &= ~gTop[6]; gTop[6] = 0;
	if (gCc[0x80ec / 4] & 1) gCc[0x80ec / 4] &= ~1u;
	if (!gCounts) return;
	while (gNow - gBegan >= gFrameNs) {gBegan += gFrameNs; ++gFrame; frameBegins(); if (gDry && gFrameNs < 7500000) gTop[5] |= 1u << 28;}
	if ((gIntf[0][0xa8 / 4] & 3) == 3) {gIntf[0][0xb0 / 4] = uint32_t((gNow - gBegan) * 3122 / gFrameNs); gIntf[0][0xac / 4] = gFrame;}
}
extern "C" unsigned native_legacy_refresh_hz(void) {return 77;}
static std::vector<unsigned> ask(double hz, uint32_t line, uint32_t frame) {
	gCan = false; gFrameNs = hz ? uint64_t(1e9 / hz) : 1; gBegan = gNow; gCounts = hz != 0; gIntf[0][2] = line << 16 | 2; gIntf[0][3] = frame; gIntf[0][0xb0 / 4] = 0;
	unsigned r[4] = {}; const unsigned n = liuqin_panel_rates(r, 4); assert(!gMaps); return {r, r + n};
}
// The registers as the vendor's formulas give them for 120 Hz, with the display clock at 375 MHz.
static void vendor120() {
	for (auto &i : gIntf) {memset(i, 0, sizeof i); i[2] = 448 << 16 | 2; i[3] = 448 * 3122; i[5] = 896; i[7] = 216 * 448; i[9] = 3096 * 448 - 1; i[0x3c / 4] = 347 << 16 | 48; i[0x170 / 4] = 3121 * 448 + 1;}
	for (auto &d : gDsi) {memset(d, 0, sizeof d); d[9] = 348 << 16 | 48; d[0x2c / 4] = 3121u << 16 | 447; d[1] = 0x1f7; d[2] = 8; d[0x28 / 4] = 0xc1800d8; d[0x3c / 4] = 0x14000000; d[0x110 / 4] = 0x10000;}
	memset(gCtl, 0, sizeof gCtl); memset(gTop, 0, sizeof gTop); gCtl[0xf4 / 4] = 6; gCc[4] = 58; gCc[5] = 0x9800; gCc[0x80f0 / 4] = 1 << 8 | 5;
	gRuns = gRefused = gLowered = false; gWatched = 0; gThread = nullptr; native_legacy_panel_off = 0; gFollowed = 0;
}
typedef std::vector<unsigned> V;

// The driver's methods.
namespace driver {
static unsigned gVsync; static V gBoard; static bool gHasBoard;
struct IOService; struct OSObject {virtual ~OSObject() {}};
typedef int IOReturn; enum {kIOReturnSuccess, kIOReturnBadArgument = 9};
struct IOWorkLoop {IOReturn runAction(IOReturn (*a)(OSObject *, void *, void *, void *, void *), OSObject *o) {return a(o, nullptr, nullptr, nullptr, nullptr);}};
struct Timer {uint64_t at = 0; void wakeAtTime(uint64_t t) {at = t;}};
#undef PE_parse_boot_argn
#define PE_parse_boot_argn(name, to, size) (*(to) = gVsync)
static unsigned board(unsigned *r, unsigned most) {unsigned n = 0; for (unsigned v : gBoard) if (n < most) r[n++] = v; return n;}
static unsigned (*liuqin_panel_rates_at)(unsigned *, unsigned) = board;
#define liuqin_panel_rates (*liuqin_panel_rates_at)
static unsigned gRates[4], gRateCount; static volatile unsigned gRateHz;
struct NativeLegacyDisplay; static NativeLegacyDisplay *gRateDisplay;
static unsigned gPanel; static unsigned panelSet(unsigned hz) {return hz == 144 && !gPanel ? 120 : hz;}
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
	for (auto &d : gDsi) d[0x1e4 / 4] = d[0x90 / 4] = 0;   // nothing waits to be taken over
	size_t n = liuqin_panel_report(text, sizeof text); assert(n == strlen(text) && n < 3500 && text[n - 1] == '\n');
	assert(strstr(text, "\npanel: 1") && !strncmp(text, "144 Hz: ", 8) && strstr(text, "macOS 77 Hz") && strstr(text, "dsi1+2a0") && strstr(text, "mdp+80ec"));
	char small[64]; memset(small, 'x', sizeof small); n = liuqin_panel_report(small, 40); assert(n == 39 && !small[39] && small[40] == 'x'); assert(!gMaps);
	// A display without power or clocks is not touched.
	for (auto at : {0x9000, 0x80a4, 0x800c}) {
		const uint32_t was = gCc[at / 4]; gCc[at / 4] = at == 0x9000 ? 0 : 0x80000001; gDisplayMapped = false;
		assert((ask(120, 448, 448 * 3122) == V{60})); liuqin_panel_report(text, sizeof text); assert(!gDisplayMapped && strstr(text, "do not answer")); gCc[at / 4] = was;
	}

	// 144 Hz: offered when all registers are the vendor's, and none of them written for that.
	vendor120(); assert((ask(120, 448, 448 * 3122) == V{60, 120, 144})); assert(!strcmp(gWhy, "ready") && !gLatches);
	auto fast = [] {return gFrameNs < 7000000 && gIntf[1][2] >> 16 == 374 && gDsi[1][0x2c / 4] == (3121u << 16 | 373) && mdpKhz() == 450000;};
	auto slow = [] {uint32_t i0[0x400], d0[0x400], cfg = gCc[0x80f0 / 4]; memcpy(i0, gIntf[1], sizeof i0); memcpy(d0, gDsi[1], sizeof d0); const uint32_t db = d0[0x1e8 / 4];
		vendor120(); gDsi[1][0x1e8 / 4] = db; for (unsigned at : {0x48, 0x4c, 0x50, 0x110}) gDsi[1][at / 4] = d0[at / 4]; return gFrameNs > 8000000 && !memcmp(i0, gIntf[1], sizeof i0) && !memcmp(d0, gDsi[1], sizeof d0) && cfg == gCc[0x80f0 / 4];};
	assert(liuqin_panel_set(120) == 120 && liuqin_panel_set(60) == 60 && !gLatches);
	assert(liuqin_panel_set(144) == 144 && fast() && gLatches == 1 && gThreads == 1 && !gMaps);
	assert(liuqin_panel_set(144) == 144 && gLatches == 1);
	liuqin_panel_report(text, sizeof text); assert(strstr(text, "panel: 143.") && strstr(text, "144 Hz: running"));
	assert(liuqin_panel_set(60) == 60 && gLatches == 2 && !gRefused); gThread(nullptr, 0); assert(!gWatched && !gFollowed); assert(slow());
	// The power key within half a minute: back, and 144 is not taken again until macOS had another rate.
	assert(liuqin_panel_set(144) == 144); native_legacy_panel_off = 1; gThread(nullptr, 0); assert(gFollowed == 120 && !gRuns && gFrameNs > 8000000);
	assert(liuqin_panel_set(144) == 120 && !gRuns); assert(liuqin_panel_set(60) == 60 && liuqin_panel_set(144) == 144 && gRuns);
	// Later the power key means nothing; running dry still does.
	native_legacy_panel_off = 0; gNow += 31000000000ull; gBegan = gNow; native_legacy_panel_off = 1; gDry = true; gFollowed = 0; gThread(nullptr, 0);
	assert(gFollowed == 120 && strstr(gWhy, "ran dry")); assert(slow());
	assert(liuqin_panel_set(144) == 120 && strstr(gWhy, "dry at once") && !gThread); gDry = false; assert(slow());
	gWrongRate = 100; assert(liuqin_panel_set(144) == 120 && strstr(gWhy, "not reached") && strstr(gWhy, "did not come back")); gWrongRate = 0; vendor120();
	gCounts = false; assert(liuqin_panel_set(144) == 120); gCounts = true; assert(slow());
	// The touch controller: one watchdog is its own affair, two send the panel back, and the setting that keeps it going comes first.
	assert(liuqin_panel_set(144) == 144 && gSetting == 144); native_touch_wake_diag[2] = native_touch_wake_diag[2] + 1; native_legacy_panel_off = 1; gThread(nullptr, 0);
	assert(strstr(gWhy, "turned off") && gSetting == 120); assert(slow());
	assert(liuqin_panel_set(144) == 144); native_touch_wake_diag[2] = native_touch_wake_diag[2] + 2; gThread(nullptr, 0);
	assert(gFollowed == 120 && strstr(gWhy, "touch stopped") && gSetting == 120 && liuqin_panel_set(144) == 120); assert(slow());
	const unsigned latches = gLatches; gSettingLost = true; assert(liuqin_panel_set(144) == 120 && gLatches == latches && strstr(gWhy, "not sent")); gSettingLost = false; vendor120();
	gKernels = true; assert(liuqin_panel_set(144) == 120 && gLatches == latches && strstr(gWhy, "is the kernel's")); assert(slow());
	assert((ask(120, 448, 448 * 3122) == V{60, 120})); gKernels = false; vendor120();
	gEight = true; gPage[3] = 0x1234; assert((ask(120, 448, 448 * 3122) == V{60, 120, 144}) && liuqin_panel_set(144) == 144 && gSetting == 144 && gPage[3] == 0x1234);
	assert(liuqin_panel_set(60) == 60); gThread(nullptr, 0); gEight = false; vendor120();
	native_ufs_dpu_state = 1u << 31; assert(liuqin_panel_set(144) == 120 && gLatches == latches + 2 && strstr(gWhy, "translated")); native_ufs_dpu_state = 0; assert(slow());
	// Few looks on a busy processor: it goes on until there is a measurement.
	gBusy2 = true; gRan = gNow; assert(liuqin_panel_set(144) == 144 && gRuns); gBusy2 = false; assert(liuqin_panel_set(120) == 120 && strstr(gWhy, "back at 120")); gThread(nullptr, 0); assert(slow());
	// The pen: 120 while it is off the tablet, 144 when it is back, and what macOS chooses in between counts.
	const uint64_t s = 1000000000ull; auto at = [&](double t) {return gNow + uint64_t(t * s);};
	const auto take = [] {gHand = true;}; const auto put = [] {gHand = false;};
	assert(liuqin_panel_set(144) == 144); gFollows = 0; uint32_t slowed = native_panel_slowed;
	gEvents = {{at(40), take}, {at(43), [] {assert(!gRuns && gLowered && gSetting == 120 && gFollowed == 120 && strstr(gWhy, "pen") && liuqin_panel_held() == 1 && liuqin_panel_set(144) == 120);}},
		{at(44), put}, {at(47), [] {assert(gRuns && !liuqin_panel_held() && gSetting == 144 && gFollowed == 144); native_legacy_panel_off = 1;}},   // proven: the power key means nothing now
		{at(48), take}, {at(50), [] {assert(gRuns); native_legacy_panel_off = 0;}},      // not while the panel is off
		{at(53), [] {assert(!gRuns); native_legacy_panel_off = 1; gHand = false;}}, {at(55), [] {assert(!gRuns); native_legacy_panel_off = 0;}},
		{at(58), [] {assert(gRuns && liuqin_panel_set(60) == 60);}}};
	gThread(nullptr, 0); assert(gEvents.empty() && !gWatched && !gRuns && !gLowered && gFollows == 120144120144ull && native_panel_slowed == slowed + 3); assert(slow());
	// Chosen with the pen in hand: 120 until it is back, and then a first time under the same guard as any. Another rate ends it.
	gProven = false; gHand = true; gFollows = 0; assert(liuqin_panel_set(144) == 120 && gLowered && gWatched && !gRuns);
	gEvents = {{at(50), put}, {at(53), [] {assert(gRuns); native_legacy_panel_off = 1;}}}; gThread(nullptr, 0);
	assert(gFollows == 144120 && strstr(gWhy, "turned off") && !gLowered && liuqin_panel_set(144) == 120 && liuqin_panel_held() == 2); assert(slow() && liuqin_panel_set(120) == 120 && !liuqin_panel_held());
	gHand = true; assert(liuqin_panel_set(144) == 120); gEvents = {{at(3), [] {assert(liuqin_panel_set(120) == 120);}}}; gFollows = 0; gThread(nullptr, 0);
	assert(!gFollows && !gLowered && !gWatched); assert(slow());
	gForPen = false; assert(liuqin_panel_set(144) == 144 && gRuns && liuqin_panel_set(60) == 60); gForPen = true; gHand = false; gThread(nullptr, 0); assert(slow());
	// Any register that is something else: 144 is not offered, and choosing it does nothing.
	const struct {uint32_t *at; uint32_t value; const char *why;} others[] = {
		{&gIntf[1][2], 449 << 16 | 2, "interface 2 register 0x8"}, {&gIntf[0][7], 216 * 448 + 3, "0x1c"}, {&gIntf[1][9], 3096 * 448, "0x24"}, {&gIntf[0][0x170 / 4], 3121 * 448, "0x170"},
		{&gDsi[1][0x2c / 4], 3121u << 16 | 448, "link 1"}, {&gDsi[0][9], 400 << 16 | 48, "link 0"}, {&gCtl[0xf4 / 4], 2, "control 0"}, {&gCc[0x80f0 / 4], 5, "display clock"}, {&gCc[4], 30, "display clock"}};
	for (const auto &o : others) {vendor120(); *o.at = o.value; assert((ask(120, 448, 448 * 3122) == V{60, 120}) && strstr(gWhy, o.why)); assert(liuqin_panel_set(144) == 144 && !gRuns && !liuqin_panel_held());}
	vendor120(); gNo144 = 1; assert((ask(120, 448, 448 * 3122) == V{60, 120})); gNo144 = 0;
	// Registers that are not in use stay 0, a clock that is fast enough stays, others get the slowest divider that will do.
	vendor120(); gIntf[0][0x170 / 4] = gIntf[1][0x170 / 4] = 0; assert(ask(120, 448, 448 * 3122).size() == 3 && !::gFast.intf[0][7] && !::gFast.intf[1][5]);
	assert(lq_panel_mdp_144(1500000, 0x105) == 0x105 && lq_panel_mdp_144(1500000, 0x107) == 0x106 && lq_panel_mdp_144(975000, 0x105) == 0x103 && !lq_panel_mdp_144(600000, 0x105));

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
	// The board's answer counts, and what it does later by itself.
	d.vsyncArmed = true; start(120, {60, 120, 144}); gPanel = 1; assert(gRateHz == 120 && d.choose(100, 1002) == 0 && gRateHz == 144 && d.vsyncHz == 144 && gRateDisplay == &d);
	d.followRate(120); assert(gRateHz == 120 && d.vsyncHz == 120); gPanel = 0; gPublished = 0; assert(d.choose(100, 1002) == 0 && gRateHz == 120 && !gPublished);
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
    methods = '\n'.join(method(added, head) for head in ('static void pickRates()', 'void retimeVsync(', 'void setRate(', 'void followRate(')).replace('liuqin_panel_set', 'panelSet')
    mode = re.search(r'^        if\(colorID!=.*\n        setRate\(.*$', added, re.M).group(0)
    with tempfile.TemporaryDirectory() as folder:
        folder = Path(folder)
        for name in ('IOKit/IODeviceMemory.h', 'IOKit/IOLib.h', 'kern/clock.h', 'kern/thread.h', 'pexpert/pexpert.h'):
            (folder / name).parent.mkdir(exist_ok=True)
            (folder / name).write_text('#include "kit.h"\n')
        (folder / 'kit.h').write_text(KIT)
        # The barrier is this processor's own; the check runs on others too.
        (folder / 'LiuqinPanelRate.cpp').write_text((ROOT / 'package/LiuqinPanelRate.cpp').read_text().replace('"dsb sy"', '""'))
        (folder / 'test.cpp').write_text(TEST.replace('METHODS', methods).replace('MODE', mode))
        flags = ['-std=c++20', '-Wall', '-Wextra', '-Werror', '-Wno-address', '-Wno-unused-parameter', '-Wno-unused-variable']
        probe = subprocess.run(['c++', '-Werror', '-Wno-volatile', '-x', 'c++', '-fsyntax-only', '-'],
                               input='', text=True, capture_output=True)
        if probe.returncode == 0:
            flags.append('-Wno-volatile')
        subprocess.run(['c++', *flags, '-Dweak_import=weak', '-g', '-fsanitize=address,undefined',
                        '-I', folder, '-I', ROOT / 'package', folder / 'test.cpp', '-o', folder / 'test'], check=True)
        subprocess.run([folder / 'test'], check=True)


if __name__ == '__main__':
    main()
