// SPDX-License-Identifier: BSD-2-Clause-Patent
// The external display's vertical sync, for ShengExternalDisplay.cpp. On the Xiaomi Pad 6S Pro it comes with the display controller's
// interrupt, which its standby driver owns. Nothing owns that interrupt on this tablet, and the boot loader's display runs on the same
// controller, so it stays off here: while the external display scans out, a thread reads the interface's own frame and line counters just
// after each frame begins, and works out from the line when that was.
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <stdint.h>
#include "LiuqinExtVblank.h"

extern "C" {
void sheng_ext_vblank_register(void (*cb)(uint64_t, uint64_t, void *), void *ctx);
void sheng_ext_vblank_frame(uint32_t lines, uint32_t frame_ns);
void sheng_ext_vblank_enable(bool on);
uint32_t sheng_ext_vblank_count(void);
uint32_t sheng_ext_underrun_count(void);
}

namespace {
constexpr uint64_t kMdp = 0x0ae01000, kIntf0 = 0x0ae35000;
constexpr uint32_t kIntrStatus = 0x14, kIntrClear = 0x18, kUnderrun = 1u << 24;     // INTF_0, dpu_hw_interrupts.c
constexpr uint32_t kFrameCount = 0xac, kLineCount = 0xb0;
IOLock *volatile gLock;
volatile uint32_t *gMdp, *gIntf;
void (*gCallback)(uint64_t, uint64_t, void *);      // this and what follows under gLock
void *gContext;
bool gOn, gThread;
uint32_t gLines = 1125, gFrameNs = 16666667;
volatile uint32_t gCount, gUnderruns;

volatile uint32_t *window(uint64_t base) {
    IODeviceMemory *memory = IODeviceMemory::withRange(base, 0x1000);
    IOMemoryMap *map = memory ? memory->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
    if (memory) memory->release();
    return map ? reinterpret_cast<volatile uint32_t *>(map->getVirtualAddress()) : nullptr;     // kept
}

IOLock *lock() {
    IOLock *have = __atomic_load_n(&gLock, __ATOMIC_ACQUIRE);
    if (have) return have;
    IOLock *made = IOLockAlloc();
    if (!made) return nullptr;
    if (__atomic_compare_exchange_n(&gLock, &have, made, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return made;
    IOLockFree(made);
    return have;
}

// The registers are read and the callback is made with the lock held, so neither happens once enable(false) or register has returned. The
// callback only notes the time and arms a timer.
void watch(void *, wait_result_t) {
    thread_set_thread_name(current_thread(), "liuqin ext vblank");
    bool known = false;
    uint32_t last = 0;
    IOLockLock(gLock);
    for (;;) {
        if (!gOn) {
            known = false;
            IOLockSleep(gLock, &gOn, THREAD_UNINT);
            continue;
        }
        const uint32_t frame = gIntf[kFrameCount / 4], line = gIntf[kLineCount / 4];
        const uint64_t now = mach_absolute_time(), wall = mach_continuous_time();
        const uint32_t since = lq_ext_since_vsync_ns(line, gLines, gFrameNs);
        if (known && frame != last) {
            uint64_t ago = 0;
            nanoseconds_to_absolutetime(since, &ago);
            __atomic_fetch_add(&gCount, frame - last, __ATOMIC_RELAXED);
            if (gCallback) gCallback(now - ago, wall - ago, gContext);
        }
        last = frame;
        known = true;
        if (gMdp[kIntrStatus / 4] & kUnderrun) {
            gMdp[kIntrClear / 4] = kUnderrun;
            __atomic_fetch_add(&gUnderruns, 1u, __ATOMIC_RELAXED);
        }
        uint64_t deadline = 0;
        nanoseconds_to_absolutetime(lq_ext_wait_ns(since, gFrameNs), &deadline);
        IOLockSleepDeadline(gLock, &gOn, now + deadline, THREAD_UNINT);
    }
}
}

extern "C" void sheng_ext_vblank_register(void (*cb)(uint64_t, uint64_t, void *), void *ctx) {
    IOLock *held = lock();
    if (!held) return;
    IOLockLock(held);
    gCallback = cb;
    gContext = ctx;
    IOLockUnlock(held);
}

// The lines and the duration of a frame, before the display is turned on.
extern "C" void sheng_ext_vblank_frame(uint32_t lines, uint32_t frame_ns) {
    IOLock *held = lock();
    if (!held) return;
    IOLockLock(held);
    if (lines) gLines = lines;
    if (frame_ns) gFrameNs = frame_ns;
    IOLockUnlock(held);
}

extern "C" void sheng_ext_vblank_enable(bool on) {
    IOLock *held = lock();
    if (!held) return;
    IOLockLock(held);
    if (on && !gMdp) gMdp = window(kMdp);
    if (on && !gIntf) gIntf = window(kIntf0);
    if (on && gMdp && gIntf && !gThread) {
        thread_t thread = nullptr;
        gThread = kernel_thread_start(watch, nullptr, &thread) == KERN_SUCCESS;
        if (thread) thread_deallocate(thread);
    }
    on = on && gThread;
    if (on && !gOn) {
        __atomic_store_n(&gUnderruns, 0u, __ATOMIC_RELAXED);
        gMdp[kIntrClear / 4] = kUnderrun;
        __asm__ volatile("dsb sy" ::: "memory");
    }
    gOn = on;
    IOLockWakeup(held, &gOn, false);
    IOLockUnlock(held);
}

extern "C" uint32_t sheng_ext_vblank_count(void) {return __atomic_load_n(&gCount, __ATOMIC_RELAXED);}
extern "C" uint32_t sheng_ext_underrun_count(void) {return __atomic_load_n(&gUnderruns, __ATOMIC_RELAXED);}
