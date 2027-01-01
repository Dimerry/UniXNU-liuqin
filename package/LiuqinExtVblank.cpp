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
#include <pexpert/pexpert.h>
#include <stdint.h>
#include "LiuqinExtVblank.h"

extern "C" {
void sheng_ext_vblank_register(void (*cb)(uint64_t, uint64_t, void *), void *ctx);
void sheng_ext_vblank_frame(uint32_t lines, uint32_t frame_ns);
void sheng_ext_vblank_enable(bool on);
uint32_t sheng_ext_vblank_count(void);
uint32_t sheng_ext_underrun_count(void);

extern volatile uint32_t sheng_system_sleeping __attribute__((weak_import));
volatile uint32_t liuqin_int_vblank_stats[4];
void liuqin_int_vblank_start(void);
int sheng_dpu_vblank_register(void (*cb)(void *), void *ctx);
void sheng_dpu_vblank_arm(bool enable);
uint64_t sheng_dpu_vblank_last_abs(void);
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

namespace {
constexpr uint64_t kIntf1 = 0x0ae36000;
constexpr uint32_t kIntTimingEnable = 0x000, kIntHsyncControl = 0x008, kIntVsyncPeriod = 0x00c, kIntCountEnable = 0x0a8;
volatile uint32_t gIntStarted, gIntReady, gIntArmed, gIntCbSpin;
uint32_t gIntSleep;
volatile uint32_t *gIntf1;
IOLock *gIntLock;
void (*gIntCb)(void *);
void *gIntCtx;
uint32_t gIntLines = 3122u, gIntFrameNs = 8333333u;
volatile uint64_t gIntLastAbs;

inline void intCbLock() {
    while (__atomic_test_and_set(&gIntCbSpin, __ATOMIC_ACQUIRE))
        __asm__ volatile("yield" ::: "memory");
}
inline void intCbUnlock() {
    __atomic_clear(&gIntCbSpin, __ATOMIC_RELEASE);
}

void watchInt(void *, wait_result_t) {
    thread_set_thread_name(current_thread(), "liuqin int vblank");
    bool known = false;
    uint32_t last = 0, refreshTicks = 0;
    uint32_t lines = gIntLines, frameNs = gIntFrameNs;
    IOLockLock(gIntLock);
    for (;;) {
        const bool armed = __atomic_load_n(&gIntArmed, __ATOMIC_ACQUIRE) != 0;
        const bool sleeping = (&sheng_system_sleeping != nullptr) &&
                              (__atomic_load_n(&sheng_system_sleeping, __ATOMIC_RELAXED) != 0);
        if (!armed || sleeping) {
            known = false;
            uint64_t idleWait = 0;
            nanoseconds_to_absolutetime(4000000ull, &idleWait);
            IOLockSleepDeadline(gIntLock, &gIntSleep, mach_absolute_time() + idleWait, THREAD_UNINT);
            continue;
        }
        if (!(gIntf1[kIntTimingEnable / 4] & 1u)) {
            known = false;
            uint64_t offWait = 0;
            nanoseconds_to_absolutetime(8000000ull, &offWait);
            IOLockSleepDeadline(gIntLock, &gIntSleep, mach_absolute_time() + offWait, THREAD_UNINT);
            continue;
        }
        if (!known || (refreshTicks++ % 120u) == 0u) {
            const uint32_t vt = lq_int_vtotal(gIntf1[kIntHsyncControl / 4], gIntf1[kIntVsyncPeriod / 4]);
            if (vt) lines = vt;
        }
        uint32_t frame = gIntf1[kFrameCount / 4];
        uint32_t line = gIntf1[kLineCount / 4];
        const uint32_t frame2 = gIntf1[kFrameCount / 4];
        if (frame2 != frame) {
            frame = frame2;
            line = gIntf1[kLineCount / 4];
        }
        const uint64_t now = mach_absolute_time();
        const uint32_t since = lq_ext_since_vsync_ns(line, lines, frameNs);
        if (known && frame != last) {
            uint64_t ago = 0;
            nanoseconds_to_absolutetime(since, &ago);
            const uint64_t vblankAbs = now > ago ? (now - ago) : now;
            __atomic_store_n(&gIntLastAbs, vblankAbs, __ATOMIC_RELEASE);
            liuqin_int_vblank_stats[0] = liuqin_int_vblank_stats[0] + 1u;
            liuqin_int_vblank_stats[1] = lines;
            liuqin_int_vblank_stats[2] = frameNs;
            liuqin_int_vblank_stats[3] = frame;
            intCbLock();
            void (*cb)(void *) = gIntCb;
            void *ctx = gIntCtx;
            intCbUnlock();
            if (cb) cb(ctx);
        }
        last = frame;
        known = true;
        uint64_t deadline = 0;
        nanoseconds_to_absolutetime(lq_ext_wait_ns(since, frameNs), &deadline);
        IOLockSleepDeadline(gIntLock, &gIntSleep, now + deadline, THREAD_UNINT);
    }
}
}  // namespace

extern "C" void liuqin_int_vblank_start(void) {
    if (__atomic_exchange_n(&gIntStarted, 1u, __ATOMIC_ACQ_REL)) return;
    gIntLock = IOLockAlloc();
    gIntf1 = window(kIntf1);
    if (!gIntLock || !gIntf1) return;
    unsigned hz = 0;
    if (PE_parse_boot_argn("vsync", &hz, sizeof(hz)) && hz >= 24u && hz <= 240u)
        gIntFrameNs = lq_int_frame_ns_from_hz(hz);
    const uint32_t timing = gIntf1[kIntTimingEnable / 4];
    const uint32_t counters = gIntf1[kIntCountEnable / 4];
    const uint32_t hsync = gIntf1[kIntHsyncControl / 4];
    const uint32_t vper = gIntf1[kIntVsyncPeriod / 4];
    const uint32_t vt = lq_int_vtotal(hsync, vper);
    if (vt) gIntLines = vt;
    liuqin_int_vblank_stats[1] = gIntLines;
    liuqin_int_vblank_stats[2] = gIntFrameNs;
    thread_t thread = nullptr;
    if (kernel_thread_start(watchInt, nullptr, &thread) != KERN_SUCCESS) return;
    if (thread) thread_deallocate(thread);
    __atomic_store_n(&gIntReady, 1u, __ATOMIC_RELEASE);
    IOLog("liuqin-vblank: INTF1 hw vblank ready (lines=%u frame_ns=%u timing=%u counters=%u)\n",
          gIntLines, gIntFrameNs, timing, counters);
}

extern "C" int sheng_dpu_vblank_register(void (*cb)(void *), void *ctx) {
    if (cb && !__atomic_load_n(&gIntReady, __ATOMIC_ACQUIRE)) return -1;
    intCbLock();
    gIntCb = cb;
    gIntCtx = ctx;
    intCbUnlock();
    if (!cb) __atomic_store_n(&gIntArmed, 0u, __ATOMIC_RELEASE);
    return 0;
}

extern "C" void sheng_dpu_vblank_arm(bool enable) {
    __atomic_store_n(&gIntArmed, (enable && __atomic_load_n(&gIntReady, __ATOMIC_ACQUIRE)) ? 1u : 0u, __ATOMIC_RELEASE);
}

extern "C" uint64_t sheng_dpu_vblank_last_abs(void) {
    return __atomic_load_n(&gIntLastAbs, __ATOMIC_ACQUIRE);
}
