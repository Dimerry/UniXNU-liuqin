#!/usr/bin/env python3
"""Host check of the panel's frames that the CPU copies (patches/gopframebuffer/0004): none is copied while the GPU draws it, none waits for
ever, and a swap that is gone while it waits takes nothing with it. The driver's own methods run here."""
import re
import subprocess
import tempfile
from pathlib import Path

PATCH = Path(__file__).resolve().parents[1] / 'patches/gopframebuffer/0004-wait-for-the-gpu-before-a-copy.patch'

TEST = r"""
#include <cassert>
#include <cstdint>
#include <cstdio>
#define OSSafeReleaseNULL(p) do {if (p) {(p)->release(); (p) = nullptr;}} while (0)
#define IOLog(...) (++told, snprintf(line, sizeof line, __VA_ARGS__))
static char line[300]; static unsigned told, timers; static uint64_t now = 1000; static bool refuse;
enum {kIOReturnSuccess, kIOReturnError};
struct OSObject {void release() {--timers;}};
struct IOTimerEventSource : OSObject {
	typedef void (*Action)(OSObject *, IOTimerEventSource *); uint32_t us = 0; Action action; OSObject *owner;
	static IOTimerEventSource *timerEventSource(OSObject *o, Action a) {static IOTimerEventSource one; one.us = 0; one.owner = o; one.action = a; ++timers; return &one;}
	void setTimeoutUS(uint32_t v) {us = v;} void cancelTimeout() {us = 0;}
	bool fire() {if (!us) return false; now += us; us = 0; action(owner, this); return true;}
};
struct IOWorkLoop {int addEventSource(IOTimerEventSource *) {return refuse ? kIOReturnError : kIOReturnSuccess;}};
static uint64_t nowUs() {return now;}
static OSObject *drawing; static uint64_t drawnAt; static unsigned asked;
extern "C" bool liuqin_gpu_surface_ready(const void *surface, uint32_t ms) {assert(!ms); ++asked; return surface != drawing || now >= drawnAt;}

struct Request {OSObject *surface; bool full;};
struct NativeLegacyDisplay : OSObject {
	IOWorkLoop loop; bool transferred = false, gpuBypass = false; const Request *gpuRequest = nullptr;
	const Request *head = nullptr; unsigned copied = 0, offered = 0; OSObject *last = nullptr; bool gpuThere = true;
	IOWorkLoop *getWorkLoop() {return &loop;}
#include "methods.inc"
	// kickOnce with the driver's three decisions in their order, and what it does around them left out.
	void kickSwapQueue() {
		if (transferred || !head) return;
		const Request *request = head; OSObject *surface = request->surface; const bool nativeFull = request->full;
		const bool byCPU = BY_CPU;
		if (byCPU && !copyReady(request, surface)) {transferred = true; return;}
		if (!byCPU && gpuThere) {++offered; transferred = true; gpuRequest = request; return;}
		if (!byCPU && !copyReady(request, surface)) {transferred = true; return;}
		assert(surface != drawing || now >= drawnAt || late);
		++copied; last = surface; head = nullptr; transferred = false; gpuBypass = false;
	}
	bool late = false;
};
int main() {
	OSObject a, b; const Request scaled = {&a, false}, full = {&a, true}, next = {&b, true};
	{   // drawn already: copied at once, without a timer
		NativeLegacyDisplay d; d.head = &scaled; d.kickSwapQueue(); assert(d.copied == 1 && !d.copyTimer && !told);
	}
	{   // 20 ms of drawing: copied within a poll of its end, once, and told once
		NativeLegacyDisplay d; drawing = &a; drawnAt = now + 20000; d.head = &scaled; d.kickSwapQueue();
		assert(!d.copied && d.transferred && told == 1);
		d.kickSwapQueue(); assert(!d.copied);   // another swap comes in meanwhile
		while (d.copyTimer->fire()) {}
		assert(d.copied == 1 && !d.transferred && !d.copyFor && now < drawnAt + 2 * d.kCopyPollUs && !d.copyTimer->us);
		drawnAt = now + 5000; d.head = &scaled; d.kickSwapQueue(); while (d.copyTimer->fire()) {}
		assert(d.copied == 2 && told == 1 && !d.copyLate && d.copyWaits == 2);
	}
	{   // the GPU never gets done: a quarter of a second, each time
		NativeLegacyDisplay d; d.late = true; drawnAt = UINT64_MAX;
		for (unsigned i = 1; i <= 2; ++i) {
			const uint64_t since = now; d.head = &scaled; d.kickSwapQueue(); while (d.copyTimer->fire()) {}
			assert(d.copied == i && d.copyLate == i && now - since >= d.kCopyMostUs && now - since <= d.kCopyMostUs + 1000);
		}
	}
	{   // a full frame is the GPU's; one it refused, or that nobody takes, is the CPU's and waits, and stays the CPU's
		NativeLegacyDisplay d; drawnAt = now + 3000; d.head = &full; d.kickSwapQueue(); assert(d.offered == 1 && !d.copied);
		d.gpuRequest = nullptr; d.transferred = false; d.gpuBypass = true; d.kickSwapQueue(); assert(!d.copied && d.transferred);
		d.gpuBypass = false; while (d.copyTimer->fire()) {} assert(d.copied == 1 && d.offered == 1);
		drawnAt = now + 3000; d.gpuThere = false; d.head = &full; d.kickSwapQueue(); assert(d.transferred && !d.copied == 0);
		while (d.copyTimer->fire()) {} assert(d.copied == 2 && d.offered == 1);
	}
	{   // the swap is cancelled while it waits: the timer is off; and a late timer lets a GPU copy alone
		NativeLegacyDisplay d; drawnAt = UINT64_MAX; d.head = &scaled; d.kickSwapQueue(); assert(d.copyTimer->us);
		d.forgetCopy(); d.transferred = false; assert(!d.copyTimer->us && !d.copyFor); d.head = nullptr; d.copyTick();
		d.head = &scaled; d.kickSwapQueue(); d.transferred = false; d.head = &next; d.kickSwapQueue(); assert(d.offered == 1 && d.transferred);
		assert(d.copyTimer->fire() && d.transferred && d.offered == 1 && !d.copied);
	}
	{   // no timer to be had: copied as before
		NativeLegacyDisplay d; d.late = true; refuse = true; d.head = &scaled; d.kickSwapQueue(); assert(d.copied == 1 && !d.copyTimer);
	}
	puts("PASS: the CPU copies a frame once the GPU has drawn it, after 250 ms at the most; the GPU's copies are left alone");
}
"""


def main():
    text = PATCH.read_text()
    added = [line[1:] for line in text.splitlines() if line.startswith('+') and not line.startswith('+++')]
    first = next(i for i, line in enumerate(added) if 'enum : uint32_t {kCopyPollUs' in line)
    methods = added[first:added.index('#endif', first)]
    rest = [line.strip() for line in added[first + len(methods):]]
    rule = next(re.search(r'const bool byCPU=(.*?);', line).group(1) for line in rest if 'copyFor==request;' in line)
    # The driver's own order: the CPU's frames wait, the others are offered, and those nobody takes wait too.
    order = ['if(byCPU && !copyReady(request,surface)) {transferred=true;return;}', 'if(!byCPU && native_legacy_gpu_offer(',
             'if(!byCPU && !copyReady(request,surface)) {transferred=true;return;}']
    at = [next(i for i, line in enumerate(rest) if line.startswith(what)) for what in order]
    assert at == sorted(at), 'the copy path asks in another order'
    assert sum('forgetCopy();' == line for line in rest) == 2, 'a stop and a cancelled swap both end the wait'
    with tempfile.TemporaryDirectory() as folder:
        folder = Path(folder)
        (folder / 'methods.inc').write_text('\n'.join(methods))
        (folder / 'wait.cpp').write_text(TEST.replace('BY_CPU', rule))
        subprocess.run(['c++', '-std=c++17', '-g', '-O1', '-Wall', '-Wextra', '-Wno-address', '-fsanitize=address,undefined',
                        '-fno-sanitize-recover=all', folder / 'wait.cpp', '-o', folder / 'wait'], check=True)
        subprocess.run([folder / 'wait'], check=True)


if __name__ == '__main__':
    main()
