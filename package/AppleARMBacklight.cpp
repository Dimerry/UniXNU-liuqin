// SPDX-License-Identifier: BSD-2-Clause-Patent
// Panel brightness for the sheng board (boot argument backlight=1, started by BacklightProbe.cpp). The panel's backlight is two Kinetic KTZ8866 drivers at I2C
// address 0x11, one on the QUP wrap1 serial engine 1 (i2c@a84000, "ktz8866a") and one on the I2C hub engine 2 (i2c@988000, "ktz8866b");
// both get the same 11-bit level in BL_BRT_LSB (0x04, bits 2:0) and BL_BRT_MSB (0x05), as the mainline ktz8866 driver writes it.
// The engines run the GENI I2C firmware the boot loaders left loaded and clocked; this code votes their clocks on again, keeps the clock
// and SCL timing the boot loader set and only issues FIFO transfers through the event-driven core in GeniI2c.c.
// Transfers never wait: each engine's interrupt (SPI 354 for a, SPI 466 for b, level) only reads and clears the engine's status, records
// it and signals the service's work loop, which advances the transfer. Until the interrupts are attached (the GIC driver may start
// later; attaching is retried every 250 ms from a timer) the work loop polls the status every millisecond while a transfer runs. A step
// that gets no answer within 25 ms is cancelled, then aborted. A newer level replaces one not yet written, so a fade never queues up.
// The class cannot be called AppleARMBacklight: AppleARMPlatform already defines that class, and a duplicate name panics the kernel when
// this file's classes are registered (int-229); the service answers user space's conformance query for it instead (publishFirst). Whether
// CoreBrightness drives ShengBacklight is what native_backlight_stats[1] (brightness sets) shows. CoreBrightness (backboardd) looks for a backlight service with backlight-control = true, reads min and max from
// IODisplayParameters brightness and sets {brightness, FadePeriod (16.16 seconds)} through setProperties. A fade is stepped every 16 ms by a
// timer on the service's own work loop. iPadOS 27 reads a nits range and sets brightness-nits (signed 16.16) instead, and ramps by itself.
#include <IOKit/IOService.h>
#include <IOKit/IOLib.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOInterruptEventSource.h>
#include <IOKit/IOPlatformExpert.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSSymbol.h>
#include <libkern/c++/OSArray.h>
#include <pexpert/pexpert.h>
#include "GeniI2c.h"
#include "LidClamshell.h"
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
#include <IOKit/IOMessage.h>
#include <IOKit/pwr_mgt/RootDomain.h>
#endif

// [0] stage (1 mapped, 2 engines ready, 3 published, 4 published as AppleARMBacklight, negative: the step that failed), [1] brightness requests, [2] the level
// the panel shows: read back at start, then the last one written (0: dark),
// [3] level read back from engine a at start, [4] from engine b, [5] transfer errors, [6] last M_IRQ status of a failed transfer,
// [7] engine a protocol and clock configuration (proto << 24 | M_CLK_CFG), [8] the same for engine b, [9] last error (engine << 8 | the
// GeniI2c.h error, or a setup code), [10] interrupts from engine a, [11] from engine b, [12] interrupt mode (0 polling, 1 attached, else
// the attach result), [13] transfer timeouts, [14] attach tries, [15] transfers done
extern "C" {extern volatile int32_t native_backlight_stats[16];}
// The last brightness asked for: [0] level, [1] fade in milliseconds; [2] request timer runs, [3] fades begun from a request; [4] interrupts
// with no status bit set, [5] the last status an interrupt saw.
extern "C" {volatile int32_t native_backlight_request[6];}
extern "C" int armcpu_spi_attach(uint32_t, bool, void (*)(void *), void *, uint32_t *, uint64_t *) __attribute__((weak_import));
extern "C" void sheng_als_target_reset(void) __attribute__((weak_import));
extern "C" void sheng_als_manual_adjust(uint32_t mnits) __attribute__((weak_import));
// The frames the display shows (GopFramebuffer NativeLegacyDisplay.cpp): [7] copies, [9] flips, [10] latches.
extern "C" volatile uint32_t native_legacy_swapstat[16] __attribute__((weak_import));

namespace {
// Xiaomi Pad 6 Pro (liuqin, SM8475): single Kinetic KTZ8866 at I2C 0x11 on i2c1@984000 (QUPv3 wrap0 SE1, GIC_SPI 602).
constexpr uint64_t kGcc = 0x100000, kGccMapSize = 0x70000, kSeA = 0x984000;
constexpr uint64_t kTlmm = 0x0f100000;
constexpr uint32_t kI2c1SdaGpio = 4, kI2c1SclGpio = 5, kGpioStride = 0x1000;
constexpr uint32_t kSpi[2] = {602, 0};
constexpr uint32_t kGccVote = 0x62008, kGccGpll0Vote = 0x62018;
// gcc-sm8450.c: wrap0 core_2x 9, core 8, m_ahb 6, s_ahb 7, s1 11.
constexpr uint32_t kVoteBits = (1u << 9) | (1u << 8) | (1u << 6) | (1u << 7) | (1u << 11);
constexpr uint32_t kHalt[] = {0x3300c, 0x33000, 0x27004, 0x27008, 0x27140};
// GENI_CLK_SEL (0x7c) = 0 (DFS level 0 = 19.2 MHz TCXO); i2c-qcom-geni.c 100 kHz table for 19.2 MHz: div=7, high=10, low=12, cycle=26.
constexpr uint32_t kGeniClkSel = 0x7cu, kI2c100kClkCfg = (7u << 4) | 1u, kI2c100kScl = (10u << 20) | (12u << 10) | 26u;
constexpr uint8_t kAddress = 0x11, kBlCfg1 = 0x02, kBrtLsb = 0x04, kBrtMsb = 0x05;
// BL_CFG1 bit 3 (BLED_MAP): 0 the chip turns a level into current exponentially, 1 in proportion. The boot loader chose it; read once.
constexpr uint8_t kBledMapLinear = 1u << 3;
constexpr uint32_t kLinearFloor = 12;
// The range CoreBrightness works in. The top level stands for kMaxNits: the panel's luminance has not been measured, so these set the slider's
// scale, not an absolute brightness. kMidNits is CoreBrightness's own default.
// Match SharkyWoA Adreno740-KMD g_PctToDbv[101] (linear DBV 100..2047 over KTZ8866 hardware exponential mode
// BLED_MAP=0, 1.003040572^code): 0% slider stays readable at DBV 362 (~3.0 nits) instead of turning invisible.
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
constexpr uint32_t kMinNits = 12, kMinMilliNits = 12000, kMinLevel = 818;
constexpr uint32_t kMidNits = 114, kMaxNits = 500, kMaxLevel = 2047;
#else
constexpr uint32_t kMinNits = 2;
constexpr uint32_t kMidNits = 140, kMaxNits = 500, kMaxLevel = 2047;
#endif
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
#ifdef __APPLE__
#define SHENG_BL_RO_CONST __attribute__((section("__DATA_CONST,__const")))
#else
#define SHENG_BL_RO_CONST
#endif
// 17-entry marketing table aligned 1:1 with SharkyWoA g_PctToDbv[101] (linear DBV 100..2047, signed 16.16 nits):
// 0 bars (0.0%) = DBV 818 (12.0 nits, readable minimum, never off), 8 bars (50.0%) = DBV 1074 (26.07 nits),
// 12 bars (75.0%) = DBV 1560 (113.99 nits), 16 bars (100.0%) = DBV 2047 (500.00 nits).
static const int32_t kMacMarketingTable[17] SHENG_BL_RO_CONST = {
    0x000bfb6b, 0x000cb18f, 0x000d7284, 0x000e3eee,  // DBV 818, 837, 856, 875
    0x000f233b, 0x00100956, 0x0010fd1c, 0x0011ff3b,  // DBV 895, 914, 933, 952
    0x0005f127, 0x0008947b, 0x000c6d50, 0x0011ff3b,  // DBV 587, 708, 830, 952
    0x001a10e5, 0x0025a2d1, 0x0036824e, 0x004ef1aa,  // DBV 1074, 1195, 1317, 1439
    0x0071fcee, 0x00a516c9, 0x00ef18d5, 0x01593ba6,  // DBV 1560, 1682, 1804, 1925
    (int32_t)(kMaxNits << 16),                       // DBV 2047 (500 nits)
};
#endif
constexpr uint32_t kStepMs = 16, kPollMs = 1, kStepDeadlineMs = 25, kAttachMs = 250, kAttachTries = 240;
constexpr uint64_t kManualPauseNs = 30ull * 1000ull * 1000ull * 1000ull;
constexpr uint64_t kRelightGraceNs = 3ull * 1000ull * 1000ull * 1000ull;

struct Window {IOMemoryMap *map; volatile uint32_t *va;};
Window gGcc, gSe[2];
volatile uint32_t gIrqStatus[2];
IOInterruptEventSource *volatile gInbox;
// The newest brightness asked for: goal << 16 | fade milliseconds, with bit 63 set while the work loop has not taken it.
volatile uint64_t gRequest;
// 1 while the keyboard cover's lid is closed (sheng_backlight_lid): the level written to the panel is none (LidClamshell.h).
volatile uint32_t gLidClosed;
// 1 when the chip maps levels in proportion (kBledMapLinear).
volatile uint32_t gLinearMap;
// The lid timer of the running service, armed by sheng_backlight_lid to apply the lid on the work loop.
IOTimerEventSource *volatile gLidTimer;
// 1 from the system's will-sleep notification (macOS platform sleep) until the display shows frames again after the wake
// (lid_backlight_wake_ready): the panel is dark too.
volatile uint32_t gSystemAsleep;
// 1 from the has-powered-on notification until then, with the display's frame count and the time at the wake.
volatile uint32_t gWaking, gWakeFrames;
volatile uint64_t gWakeAt;
// The wake timer of the running service, armed by the has-powered-on notification.
IOTimerEventSource *volatile gWakeTimer;
IOTimerEventSource *volatile gReqTimer;
volatile uint64_t gManualBacklightNs;
volatile uint64_t gRelightGraceUntilNs;
volatile uint32_t gDisplayOff;
extern "C" volatile int32_t native_als_auto = 1;
// [0] ALS updates applied, [1] last ALS goal level, [2] skipped (manual pause), [3] skipped (off/lid)
extern "C" volatile uint32_t native_backlight_als_stats[4] = {};
static inline uint64_t backlightNowNs(void) {
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return ns;
}
uint32_t shownFrames(bool &counted) {
    counted = &native_legacy_swapstat != nullptr;
    return counted ? native_legacy_swapstat[7] + native_legacy_swapstat[9] + native_legacy_swapstat[10] : 0;
}

#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
// Whether the screen is locked, as WindowServer tells it to the kernel in the registry's root (LidClamshell.h lid_backlight_lock).
lid_backlight_lock gLock = LID_BACKLIGHT_LOCK_INIT;
IOSimpleLock *gLockLock;
unsigned gLockLogged;
uint64_t nowMs() {uint64_t ns = 0; absolutetime_to_nanoseconds(mach_absolute_time(), &ns); return ns / NSEC_PER_MSEC;}
bool isTrue(OSDictionary *d, const char *key) {return d->getObject(key) == kOSBooleanTrue;}
IOReturn sessionChanged(void *, void *, UInt32, IOService *, void *, vm_size_t) {
    OSObject *property = IORegistryEntry::getRegistryRoot()->copyProperty("IOConsoleUsers");
    bool signedIn = false, locked = false;
    if (OSArray *users = OSDynamicCast(OSArray, property))
        for (unsigned i = 0; i < users->getCount(); ++i) {
            OSDictionary *user = OSDynamicCast(OSDictionary, users->getObject(i));
            if (!user || !isTrue(user, "kCGSSessionOnConsoleKey") || !isTrue(user, "kCGSessionLoginDoneKey")) continue;
            signedIn = true;
            locked = isTrue(user, "CGSSessionScreenIsLocked");
        }
    if (property) property->release();
    IOSimpleLockLock(gLockLock);
    const bool change = gLock.signed_in != signedIn || gLock.locked != (signedIn && locked);
    lid_backlight_session(&gLock, signedIn, locked, nowMs());
    IOSimpleLockUnlock(gLockLock);
    if (change && gLockLogged < 64) {
        ++gLockLogged;
        IOLog("liuqin backlight: screen %s\n", !signedIn ? "belongs to the login page" : locked ? "locked" : "unlocked");
    }
    return kIOReturnSuccess;
}
lid_backlight_lock lockNow() {
    IOSimpleLockLock(gLockLock);
    const lid_backlight_lock s = gLock;
    IOSimpleLockUnlock(gLockLock);
    return s;
}
bool lockReady(const char *&why) {
    const lid_backlight_lock s = lockNow();
    why = !s.signed_in ? "nobody signed in" : s.locked ? "locked" : s.wanted ? "not locked" : "no lock wanted";
    return lid_backlight_lock_ready(&s, nowMs());
}
bool lockBuilt() {const lid_backlight_lock s = lockNow(); return lid_backlight_lock_built(&s, nowMs());}
#else
bool lockReady(const char *&why) {why = "no lock looked for"; return true;}
bool lockBuilt() {return true;}
#endif

bool mapWindow(Window &w, uint64_t base, uint64_t size) {
    IODeviceMemory *memory = IODeviceMemory::withRange(base, size);
    w.map = memory ? memory->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
    if (memory) memory->release();
    w.va = w.map ? reinterpret_cast<volatile uint32_t *>(w.map->getVirtualAddress()) : nullptr;
    return w.va != nullptr;
}
uint32_t rd(volatile uint32_t *base, uint32_t reg) {
    uint32_t v;
    const uintptr_t addr = reinterpret_cast<uintptr_t>(base) + reg;
    __asm__ volatile("ldr %w0, [%1]" : "=r"(v) : "r"(addr) : "memory");
    return v;
}
void wr(volatile uint32_t *base, uint32_t reg, uint32_t value) {
    const uintptr_t addr = reinterpret_cast<uintptr_t>(base) + reg;
    __asm__ volatile("str %w0, [%1]\n\tdsb sy" :: "r"(value), "r"(addr) : "memory");
}
uint32_t ioRead(void *ctx, uint32_t reg) {return rd(static_cast<volatile uint32_t *>(ctx), reg);}
void ioWrite(void *ctx, uint32_t reg, uint32_t value) {wr(static_cast<volatile uint32_t *>(ctx), reg, value);}
void fail(int step, int error) {native_backlight_stats[9] = error; native_backlight_stats[0] = -step;}
void bump(int index) {native_backlight_stats[index] = native_backlight_stats[index] + 1;}

// Interrupt context: read and clear the engine's status, keep it for the work loop and signal it. Nothing else.
void seIrq(void *context) {
    const unsigned index = (unsigned)(uintptr_t)context;
    volatile uint32_t *se = gSe[index].va;
    const uint32_t status = rd(se, GENI_M_IRQ_STATUS);
    // The TX watermark is a level: it is raised again as soon as it is cleared while the FIFO is below the watermark, which stays so
    // until the work loop puts the data in. Cleared here alone it kept the line up (int-279: 25 million interrupts per engine in 300 s,
    // the work loop starved and ran 2 of 188 brightness requests), so the watermark is turned off here; the status bit still tells the
    // work loop to fill the FIFO.
    if (status & GENI_M_TX_WATERMARK) wr(se, GENI_TX_WATERMARK, 0);
    if (status) wr(se, GENI_M_IRQ_CLEAR, status);
    else native_backlight_request[4] = native_backlight_request[4] + 1;
    native_backlight_request[5] = (int32_t)status;
    __atomic_fetch_or(&gIrqStatus[index], status, __ATOMIC_RELEASE);
    bump(10 + (int)index);
    IOInterruptEventSource *inbox = gInbox;
    if (inbox && status) inbox->interruptOccurred(nullptr, nullptr, 0);
}
}  // namespace

class ShengBacklight : public IOService {
    OSDeclareDefaultStructors(ShengBacklight)
    // What one engine is doing: reading the mapping and the level at start, then writing LSB and MSB of the newest level asked for.
    enum Step : uint8_t {StepNone, StepReadCfg, StepReadLsb, StepReadMsb, StepWriteLsb, StepWriteMsb};
    struct Engine {GeniI2c bus; Step step; bool started, usable; uint8_t lsb; int32_t written; uint32_t sending; uint64_t deadline;};
    Engine engine[2] = {};
    IOWorkLoop *loop = nullptr;
    IOTimerEventSource *fade = nullptr, *tick = nullptr, *attachTimer = nullptr, *request = nullptr, *lid = nullptr, *wake = nullptr;
    IOInterruptEventSource *inbox = nullptr;
    uint32_t level = 0, from = 0, to = 0, target = 0, attachTries = 0;
    uint32_t lastLitLevel = kMaxLevel / 2, darkFrames = 0, requestsLogged = 0;
    uint32_t asked = kMaxLevel;   // the level of the last request taken
    uint32_t brightnessSeen = 0;  // nonzero after the system's first lit brightness request
    int32_t cfg1 = -1;
    uint64_t start = 0, period = 0, darkSince = 0;
    bool irqMode = false, published = false, darkWatch = false;

    static uint64_t now() {return mach_absolute_time();}
    static uint64_t after(uint32_t ms) {uint64_t delta = 0; nanoseconds_to_absolutetime((uint64_t)ms * NSEC_PER_MSEC, &delta); return now() + delta;}

    // Starts the engine's next transfer when it is free.
    void kick(unsigned i) {
        Engine &e = engine[i];
        if (!e.usable || geni_i2c_busy(&e.bus)) return;
        int rc = 0;
        if (!e.started) {e.step = StepReadCfg; rc = geni_i2c_start_read(&e.bus, kBlCfg1);}
        else if (e.written != (int32_t)target) {e.sending = target; e.step = StepWriteLsb; rc = geni_i2c_start_write(&e.bus, kBrtLsb, (uint8_t)(target & 7));}
        else {e.step = StepNone; return;}
        if (rc) {e.step = StepNone; return;}
        e.deadline = after(kStepDeadlineMs);
    }
    void noteFailure(unsigned i) {
        const Engine &e = engine[i];
        bump(5);
        native_backlight_stats[6] = (int32_t)e.bus.error_status;
        native_backlight_stats[9] = (int32_t)(i << 8 | e.bus.error);
        native_backlight_stats[13] = (int32_t)(engine[0].bus.timeouts + engine[1].bus.timeouts);
    }
    // A transfer ended: the next step of the engine's sequence.
    void finished(unsigned i, int result) {
        Engine &e = engine[i];
        const bool ok = result == GeniDone;
        if (!ok) noteFailure(i);
        else bump(15);
        int rc = 0;
        switch (e.step) {
        case StepReadCfg:
            if (ok) {cfg1 = e.bus.data; __atomic_store_n(&gLinearMap, (e.bus.data & kBledMapLinear) ? 1u : 0u, __ATOMIC_RELEASE);}
            rc = geni_i2c_start_read(&e.bus, kBrtLsb); e.step = StepReadLsb;
            if (rc) {e.started = true; e.written = -1; native_backlight_stats[3 + i] = -1;}
            break;
        case StepReadLsb:
            if (ok) {e.lsb = e.bus.data; rc = geni_i2c_start_read(&e.bus, kBrtMsb); e.step = StepReadMsb; break;}
            e.started = true; e.written = -1; native_backlight_stats[3 + i] = -1;
            break;
        case StepReadMsb:
            e.started = true;
            e.written = ok ? (int32_t)(((uint32_t)e.bus.data << 3) | (e.lsb & 7)) : -1;
            native_backlight_stats[3 + i] = e.written;
            break;
        case StepWriteLsb:
            if (ok) {rc = geni_i2c_start_write(&e.bus, kBrtMsb, (uint8_t)((e.sending >> 3) & 0xff)); e.step = StepWriteMsb; break;}
            e.written = (int32_t)e.sending;  // given up: written again with the next level asked for
            break;
        case StepWriteMsb:
            e.written = (int32_t)e.sending;
            if (ok) native_backlight_stats[2] = (int32_t)e.sending;
            break;
        default:
            break;
        }
        if (rc) noteFailure(i);
        if (geni_i2c_busy(&e.bus)) {e.deadline = after(kStepDeadlineMs); return;}
        e.step = StepNone;
        if (!published && engine[0].started && engine[1].started) publishFirst();
        kick(i);
    }
    void advance(unsigned i, uint32_t status) {
        Engine &e = engine[i];
        if (!geni_i2c_busy(&e.bus)) return;
        const int result = geni_i2c_event(&e.bus, status);
        if (result != GeniPending) finished(i, result);
    }
    void armTick() {
        bool busy = false;
        for (const Engine &e : engine) if (geni_i2c_busy(&e.bus)) {busy = true; break;}
        if (!busy) {tick->cancelTimeout(); return;}
        // Always poll every 1 ms while an I2C transfer is in flight (0.3 ms per write, 0% idle CPU):
        // immune to GIC SPI routing/masking differences while still waking early on IRQ when delivered.
        tick->setTimeoutMS(kPollMs);
    }
    // The work loop's view of the engines: gather both IRQ-captured status and live M_IRQ_STATUS, then deadlines.
    void service() {
        for (unsigned i = 0; i < 2; ++i) {
            if (!engine[i].usable || !gSe[i].va) continue;
            uint32_t status = __atomic_exchange_n(&gIrqStatus[i], 0u, __ATOMIC_ACQUIRE);
            const uint32_t direct = rd(gSe[i].va, GENI_M_IRQ_STATUS);
            if (direct) wr(gSe[i].va, GENI_M_IRQ_CLEAR, direct);
            status |= direct;
            if (status) advance(i, status);
            Engine &e = engine[i];
            if (geni_i2c_busy(&e.bus) && now() >= e.deadline) {
                const int result = geni_i2c_timeout(&e.bus);
                native_backlight_stats[13] = (int32_t)(engine[0].bus.timeouts + engine[1].bus.timeouts);
                if (result != GeniPending) finished(i, result);
                else e.deadline = after(kStepDeadlineMs);
            }
        }
        armTick();
    }
    static void inboxFired(OSObject *owner, IOInterruptEventSource *, int) {
        ShengBacklight *self = static_cast<ShengBacklight *>(owner);
        if (!self) return;
        self->service();
    }
    // A brightness request on the work loop (setProperties arms this timer at once): the newest one asked for, if not yet taken.
    static void requestFired(OSObject *owner, IOTimerEventSource *) {
        ShengBacklight *self = static_cast<ShengBacklight *>(owner);
        if (!self) return;
        native_backlight_request[2] = native_backlight_request[2] + 1;
        const uint64_t request = __atomic_exchange_n(&gRequest, 0ull, __ATOMIC_ACQUIRE);
        if (request >> 63) {
            native_backlight_request[3] = native_backlight_request[3] + 1;
            const uint32_t goal = (uint32_t)(request >> 16) & 0xffff;
            // The first requests, and later ones that turn the panel dark or lit again.
            if (self->requestsLogged < 12 || (goal == 0) != (self->to == 0)) {
                ++self->requestsLogged;
                IOLog("liuqin backlight: request %d for level %u over %u ms\n", native_backlight_stats[1], goal, (unsigned)(request & 0xffff));
            }
            const bool relit = lid_backlight_relit(self->asked, goal, __atomic_load_n(&gSystemAsleep, __ATOMIC_ACQUIRE) != 0,
                                                   __atomic_load_n(&gWaking, __ATOMIC_ACQUIRE) != 0);
            // The display went dark by itself, without a sleep of the system, and comes back before the lock screen is there.
            const bool early = !relit && self->asked == 0 && goal != 0 && !__atomic_load_n(&gSystemAsleep, __ATOMIC_ACQUIRE) && !lockBuilt();
            if (early) __atomic_store_n(&gSystemAsleep, 1u, __ATOMIC_RELEASE);
            self->asked = goal;
            self->beginFade(goal, (uint32_t)request & 0xffff);
            if (self->published) self->publish(goal);
            if (relit || early) {
                IOLog("liuqin backlight: %s, panel waits for the display\n", early ? "light before the lock screen" : "the sleep was taken back");
                waitForDisplay();
            }
        }
    }
    static void tickFired(OSObject *owner, IOTimerEventSource *) {
        if (ShengBacklight *self = static_cast<ShengBacklight *>(owner)) self->service();
    }
    // The lid changed (sheng_backlight_lid): the level now shown is written again through the lid, dark or back to it.
    static void lidFired(OSObject *owner, IOTimerEventSource *) {
        ShengBacklight *self = static_cast<ShengBacklight *>(owner);   // see impersonate()
        if (!self || !self->published) return;
        self->setLevel(self->level);
    }
    // After a wake, every 20 ms until the display shows frames again (LidClamshell.h lid_backlight_wake_ready): then the level comes back.
    // On iPadOS 27, CoreBrightness sets brightness-nits=0 on screen lock but does not always send a non-zero nits update on power-button wake
    // even though backboardd resumes rendering frames. Watching shownFrames while level==0 restores lastLitLevel within 50 ms of wake.
    // macOS is not iPadOS: its lock screen keeps drawing after the display sleeps, so that watch would relight a locked panel.
    static void wakeFired(OSObject *owner, IOTimerEventSource *sender) {
        ShengBacklight *self = static_cast<ShengBacklight *>(owner);   // see impersonate()
        if (!self) return;
        if (__atomic_load_n(&gWaking, __ATOMIC_ACQUIRE)) {
            bool counted = false;
            const uint32_t frames = shownFrames(counted);
            uint64_t ns = 0;
            absolutetime_to_nanoseconds(now() - gWakeAt, &ns);
            const uint64_t ms = ns / NSEC_PER_MSEC;
            const char *lock = "";
            if (!lid_backlight_wake_ready(counted, gWakeFrames, frames, ms) || !lockReady(lock)) {sender->setTimeoutMS(20); return;}
            __atomic_store_n(&gWaking, 0u, __ATOMIC_RELEASE);
            __atomic_store_n(&gSystemAsleep, 0u, __ATOMIC_RELEASE);
            IOLog("sheng backlight: panel back to its level %llu ms after the wake, %u frames shown%s, %s\n", ms, frames - gWakeFrames,
                  counted ? "" : " (no frame count)", lock);
            if (self->published) self->setLevel(self->level);
            return;
        }
#if !defined(XNU_TARGET_OS_OSX) || !XNU_TARGET_OS_OSX
        if (!self->darkWatch || self->level != 0) {self->darkWatch = false; return;}
        bool counted = false;
        const uint32_t frames = shownFrames(counted);
        if (!counted) {self->darkWatch = false; return;}
        uint64_t ns = 0;
        absolutetime_to_nanoseconds(now() - self->darkSince, &ns);
        if (ns < 600ull * NSEC_PER_MSEC) {
            self->darkFrames = frames;
            sender->setTimeoutMS(50);
            return;
        }
        if (frames - self->darkFrames >= 2) {
            self->darkWatch = false;
            const uint32_t restore = self->lastLitLevel ? self->lastLitLevel : kMaxLevel / 2;
            self->level = self->to = restore;
            self->setLevel(restore);
            self->publish(restore);
            IOLog("liuqin backlight: display resumed after dark (%u frames), restored level %u\n",
                  frames - self->darkFrames, restore);
            return;
        }
        sender->setTimeoutMS(50);
#endif
    }
    // Attaching the two lines, retried while the GIC driver is not up yet; the engines keep working by polling meanwhile.
    static void attachFired(OSObject *owner, IOTimerEventSource *sender) {
        ShengBacklight *self = static_cast<ShengBacklight *>(owner);   // see impersonate()
        if (!self || self->irqMode) return;
        if (!armcpu_spi_attach) {native_backlight_stats[12] = -1; return;}
        native_backlight_stats[14] = (int32_t)++self->attachTries;
        int rc = armcpu_spi_attach(32 + kSpi[0], false, seIrq, (void *)(uintptr_t)0, nullptr, nullptr);
        if (rc == kIOReturnNotReady && self->attachTries < kAttachTries) {sender->setTimeoutMS(kAttachMs); return;}
        if (!rc && kSpi[1] && self->engine[1].usable) rc = armcpu_spi_attach(32 + kSpi[1], false, seIrq, (void *)(uintptr_t)1, nullptr, nullptr);
        // Engine a alone attached: its interrupts still arrive and are used; the deadline timer covers engine b only in polling mode.
        if (rc) {native_backlight_stats[12] = rc; return;}
        self->irqMode = true;
        native_backlight_stats[12] = 1;
        self->service();
    }

    // The panel's hold for a sleep ends once the display shows frames again (wakeFired).
    static void waitForDisplay() {
        bool counted = false;
        gWakeFrames = shownFrames(counted);
        gWakeAt = now();
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
        IOSimpleLockLock(gLockLock);
        lid_backlight_woke(&gLock, nowMs());
        IOSimpleLockUnlock(gLockLock);
#endif
        __atomic_store_n(&gWaking, 1u, __ATOMIC_RELEASE);
        if (IOTimerEventSource *timer = gWakeTimer) {timer->setTimeoutMS(20); return;}
        __atomic_store_n(&gWaking, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&gSystemAsleep, 0u, __ATOMIC_RELEASE);
        if (IOTimerEventSource *lidTimer = gLidTimer) lidTimer->setTimeoutUS(1);
    }

#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
    // The system sleeps (platform sleep): the work loop writes the level shown again, dark, as for the lid. It has woken: the panel stays
    // dark until the display shows frames again (wakeFired). Returning at once with the notification's returnValue left 0 acknowledges
    // it; the timers carry the change, so this never waits.
    static IOReturn sleepWake(void *, void *, UInt32 message, IOService *, void *, vm_size_t) {
        if (message != kIOMessageSystemWillSleep && message != kIOMessageSystemHasPoweredOn) return kIOReturnSuccess;
        if (message == kIOMessageSystemWillSleep) {
            __atomic_store_n(&gWaking, 0u, __ATOMIC_RELEASE);
            __atomic_store_n(&gSystemAsleep, 1u, __ATOMIC_RELEASE);
            IOSimpleLockLock(gLockLock);
            lid_backlight_slept(&gLock, nowMs());
            IOSimpleLockUnlock(gLockLock);
            IOLog("sheng backlight: system going to sleep, panel dark\n");
            if (IOTimerEventSource *timer = gLidTimer) timer->setTimeoutUS(1);
            return kIOReturnSuccess;
        }
        IOLog("sheng backlight: system awake, panel waits for the display\n");
        waitForDisplay();
        return kIOReturnSuccess;
    }
#endif
    void setLevel(uint32_t value) {
        if (value > 0) {
            lastLitLevel = value;
            darkWatch = false;
#if !defined(XNU_TARGET_OS_OSX) || !XNU_TARGET_OS_OSX
        } else if (published) {
            bool counted = false;
            darkFrames = shownFrames(counted);
            darkSince = now();
            if (counted && wake) {
                darkWatch = true;
                wake->setTimeoutMS(100);
            }
#endif
        }
        target = lid_backlight_level(value, lid_backlight_dark(__atomic_load_n(&gLidClosed, __ATOMIC_ACQUIRE) != 0,
                                                              __atomic_load_n(&gSystemAsleep, __ATOMIC_ACQUIRE) != 0));
        kick(0); kick(1);
        armTick();
    }
    static void fadeStep(OSObject *owner, IOTimerEventSource *sender) {
        ShengBacklight *self = static_cast<ShengBacklight *>(owner);   // see impersonate()
        if (!self) return;
        const uint64_t elapsed = now() - self->start;
        uint32_t next = self->to;
        if (elapsed < self->period)
            next = (uint32_t)((int64_t)self->from + ((int64_t)self->to - (int64_t)self->from) * (int64_t)elapsed / (int64_t)self->period);
        if (next != self->level) {self->setLevel(next); self->level = next;}
        if (next != self->to) sender->setTimeoutMS(kStepMs);
    }
    // On the work loop: a fade from the level now shown to goal.
    void beginFade(uint32_t goal, uint32_t milliseconds) {
        fade->cancelTimeout();
        from = level;
        to = goal;
        start = now();
        nanoseconds_to_absolutetime((uint64_t)milliseconds * NSEC_PER_MSEC, &period);
        fadeStep(this, fade);
    }
    static IOReturn begin(OSObject *owner, void *, void *, void *, void *) {
        ShengBacklight *self = static_cast<ShengBacklight *>(owner);   // see impersonate()
        if (!self) return kIOReturnBadArgument;
        self->kick(0); self->kick(1);
        if (!self->published && self->engine[0].started && self->engine[1].started) self->publishFirst();
        self->armTick();
        self->attachTimer->setTimeoutMS(1);
        return kIOReturnSuccess;
    }
    void publish(uint32_t value) {
        OSDictionary *brightness = OSDictionary::withCapacity(3), *milliNits = OSDictionary::withCapacity(3), *parameters = OSDictionary::withCapacity(2);
        OSNumber *min = OSNumber::withNumber(0ULL, 32), *max = OSNumber::withNumber(kMaxLevel, 32), *current = OSNumber::withNumber(value, 32);
        OSNumber *minMilli = OSNumber::withNumber(
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
            kMinMilliNits
#else
            kMinNits * 1000ULL
#endif
            , 32), *maxMilli = OSNumber::withNumber(kMaxNits * 1000ULL, 32);
        OSNumber *currentMilli = OSNumber::withNumber(milliNitsForLevel(value), 32);
        if (brightness && milliNits && parameters && min && max && current && minMilli && maxMilli && currentMilli) {
            brightness->setObject("min", min); brightness->setObject("max", max); brightness->setObject("value", current);
            milliNits->setObject("min", minMilli); milliNits->setObject("max", maxMilli); milliNits->setObject("value", currentMilli);
            parameters->setObject("brightness", brightness);
            // BrightnessControl takes the nits range and the current nits from here on iPadOS 27.
            parameters->setObject("BrightnessMilliNits", milliNits);
            setProperty("IODisplayParameters", parameters);
        }
        OSSafeReleaseNULL(min); OSSafeReleaseNULL(max); OSSafeReleaseNULL(current); OSSafeReleaseNULL(minMilli); OSSafeReleaseNULL(maxMilli);
        OSSafeReleaseNULL(currentMilli); OSSafeReleaseNULL(brightness); OSSafeReleaseNULL(milliNits); OSSafeReleaseNULL(parameters);
    }
    // CoreBrightness's Display.m fails without a marketing table (equally spaced slider samples, signed 16.16 nits), and without calibration
    // parameters it reads that table before loading it. Both describe the same range as BrightnessMilliNits. BrightnessControl takes the
    // product luminances from their own properties, not from the calibration dictionary: at zero the table rescales to infinity and every
    // slider position means the maximum.
    void publishCalibration() {
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
        if (OSData *marketing = OSData::withBytes(kMacMarketingTable, sizeof kMacMarketingTable)) {
            setProperty("backlight-marketing-table", marketing);
            marketing->release();
        }
        // LmaxProduct is read as 4 bytes of 16.16. LmidProduct and LminProduct take a number as it is; as data they would be read as a float.
        if (OSData *value = OSData::withBytes(&kMacMarketingTable[16], sizeof kMacMarketingTable[16])) {
            setProperty("LmaxProduct", value);
            value->release();
        }
#else
        const int32_t table[] = {(int32_t)(kMinNits << 16), (int32_t)(kMidNits << 16), (int32_t)(kMaxNits << 16)};
        if (OSData *marketing = OSData::withBytes(table, sizeof table)) {
            setProperty("backlight-marketing-table", marketing);
            marketing->release();
        }
        // LmaxProduct is read as 4 bytes of 16.16. LmidProduct and LminProduct take a number as it is; as data they would be read as a float.
        if (OSData *value = OSData::withBytes(&table[2], sizeof table[2])) {
            setProperty("LmaxProduct", value);
            value->release();
        }
#endif
        const struct {const char *key; uint32_t nits;} products[] = {{"LminProduct", kMinNits}, {"LmidProduct", kMidNits}};
        for (const auto &product : products) {
            if (OSNumber *value = OSNumber::withNumber(product.nits, 32)) {
                setProperty(product.key, value);
                value->release();
            }
        }
        OSDictionary *calibration = OSDictionary::withCapacity(6);
        if (!calibration) return;
        const struct {const char *key; uint32_t nits;} fields[] = {
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
            {"lMinProduct", (uint32_t)kMacMarketingTable[0]}, {"lMidProduct", (uint32_t)kMacMarketingTable[12]},
            {"lMaxProduct", (uint32_t)kMacMarketingTable[16]}, {"lMinPanel", (uint32_t)kMacMarketingTable[0]},
            {"lMidPanel", (uint32_t)kMacMarketingTable[12]}, {"lMaxPanel", (uint32_t)kMacMarketingTable[16]}
#else
            {"lMinProduct", kMinNits << 16}, {"lMidProduct", kMidNits << 16}, {"lMaxProduct", kMaxNits << 16},
            {"lMinPanel", kMinNits << 16}, {"lMidPanel", kMidNits << 16}, {"lMaxPanel", kMaxNits << 16}
#endif
        };
        for (const auto &field : fields) {
            if (OSNumber *number = OSNumber::withNumber(field.nits, 32)) {
                calibration->setObject(field.key, number);
                number->release();
            }
        }
        setProperty("backlight-calibration-parameters", calibration);
        calibration->release();
    }
    // The service presents itself as AppleARMBacklight (AppleARMPlatform's class, loaded but without a device on this board): its
    // vtable is copied and getMetaClass (slot 7) answers that metaclass. IOObjectConformsTo and the sandbox both go through it: the
    // sandbox decides iokit-set-properties by walking getMetaClass's superclass chain by name, and backboardd's profile lets it set
    // the brightness keys on AppleARMBacklight only (int-275: "deny iokit-set-properties iokit-class:ShengBacklight property:FadePeriod").
    // AppleARMBacklight and IOService stay in that chain, so OSDynamicCast to IOService works; to ShengBacklight it does not, which is
    // why the event source actions cast statically. No loaded kext looks this class up (AppleSPU, AppleEmbeddedLightSensor and
    // AppleM68Buttons do, and are not part of this kernel), and the service is never freed.
    static inline const OSMetaClass *gAppleClass = nullptr;
    static inline bool gImpersonating = false;
    static const OSMetaClass *appleMetaClass(const OSMetaClassBase *) {return gAppleClass;}
    bool impersonate() {
        enum {kSlots = 320, kGetMetaClass = 7};
        const OSSymbol *name = OSSymbol::withCString("AppleARMBacklight");
        gAppleClass = name ? OSMetaClass::getMetaClassWithName(name) : nullptr;
        OSSafeReleaseNULL(name);
        if (!gAppleClass) return false;
#if __has_feature(ptrauth_calls)
        // arm64e: the vtable pointer and its entries are signed, so a copied vtable would not authenticate. getMetaClass itself
        // answers the AppleARMBacklight metaclass once this flag is set (its definition below the class).
        __atomic_store_n(&gImpersonating, true, __ATOMIC_RELEASE);
        return true;
#endif
        uintptr_t *copy = static_cast<uintptr_t *>(IOMalloc(kSlots * sizeof(uintptr_t)));
        if (!copy) return false;
        memcpy(copy, *reinterpret_cast<uintptr_t **>(this), kSlots * sizeof(uintptr_t));
        copy[kGetMetaClass] = reinterpret_cast<uintptr_t>(&appleMetaClass);
        __asm__ volatile("dmb ish" ::: "memory");
        *reinterpret_cast<uintptr_t **>(this) = copy;
        return true;
    }
    // Both engines answered (or gave up) the level read: publish what the panel shows now and let CoreBrightness find the service.
    void publishFirst() {
        published = true;
        const int32_t read = native_backlight_stats[3] > 0 ? native_backlight_stats[3] : native_backlight_stats[4];
        level = to = target = read > 0 ? (uint32_t)read : kMaxLevel / 2;
        __atomic_store_n(&gDisplayOff, level == 0 ? 1u : 0u, __ATOMIC_RELEASE);
        // The CPU and GPU governors take 0 for a dark panel; until the first brightness write it shows the level read.
        if (native_backlight_stats[2] == 0) native_backlight_stats[2] = (int32_t)level;
        // CoreBrightness finds the backlight by backlight-control = true and takes it for the built-in display's only when
        // IOObjectConformsTo(service, "AppleARMBacklight") holds (CBDisplayContaineriOS findBacklight). Only for the built-in display
        // does CoreBrightness start the libEDR server (com.apple.libEDR.Notification) that QuartzCore's IOMFBServer sends to
        // synchronously once backlight-control makes CADeviceHasBacklight true. int-236 published backlight-control without the
        // conformance: the server never started, the send blocked with the display server lock held and the screen stopped updating.
        // backlight-control=0 leaves both out.
        uint32_t control = 1;
        PE_parse_boot_argn("backlight-control", &control, sizeof control);
        // backboardd's sandbox profile refuses FadePeriod on this service (int-276), and CoreBrightness sends it with every brightness;
        // on macOS WindowServer/corebrightnessd drive AppleARMBacklight instead of backboardd. The grant
        // (patches/xnu/zzwb-native-sandbox-grant-set-properties.patch) lets these processes set its properties, which setProperties checks itself.
        if (control == 1 && impersonate()) {
            setProperty("NativeSandboxGrantProcess", "backboardd,WindowServer,corebrightnessd");
            setProperty("backlight-control", true);
            // macOS BrightnessControl (BCAppleBacklightBrtControl setNits:error:) refuses direct AppleARMBacklight
            // writes unless dfr-brightness-control or force-brightness-control is present as a 1-byte non-zero OSData.
            const uint8_t force = 1;
            if (OSData *data = OSData::withBytes(&force, sizeof force)) {
                setProperty("force-brightness-control", data);
                data->release();
            }
        }
        const bool impersonated = control == 1 && gAppleClass;
        publishCalibration();
        publish(level);
        registerService();
        native_backlight_stats[0] = impersonated ? 4 : 3;
        IOLog("liuqin backlight: published st=%d lvl=%u read=%d cfg=0x%x err=%d map=%s (0x%x)\n",
              native_backlight_stats[0], level, native_backlight_stats[3],
              (unsigned)native_backlight_stats[7], native_backlight_stats[9],
              cfg1 < 0 ? "unread" : (cfg1 & kBledMapLinear) ? "linear" : "exponential", (unsigned)cfg1);
        // A lid closed before the service was up: the panel goes dark now, with the level read kept as the one shown.
        if (__atomic_load_n(&gLidClosed, __ATOMIC_ACQUIRE)) setLevel(level);
    }
public:
    bool startBacklight(const bool usable[2]) {
        loop = IOWorkLoop::workLoop();
        fade = IOTimerEventSource::timerEventSource(this, &ShengBacklight::fadeStep);
        tick = IOTimerEventSource::timerEventSource(this, &ShengBacklight::tickFired);
        attachTimer = IOTimerEventSource::timerEventSource(this, &ShengBacklight::attachFired);
        inbox = IOInterruptEventSource::interruptEventSource(this, &ShengBacklight::inboxFired);
        request = IOTimerEventSource::timerEventSource(this, &ShengBacklight::requestFired);
        lid = IOTimerEventSource::timerEventSource(this, &ShengBacklight::lidFired);
        wake = IOTimerEventSource::timerEventSource(this, &ShengBacklight::wakeFired);
        if (!loop || !fade || !tick || !attachTimer || !inbox || !request || !lid || !wake) return false;
        if (loop->addEventSource(fade) || loop->addEventSource(tick) || loop->addEventSource(attachTimer) || loop->addEventSource(inbox) ||
            loop->addEventSource(request) || loop->addEventSource(lid) || loop->addEventSource(wake)) return false;
        gLidTimer = lid;
        gWakeTimer = wake;
        gReqTimer = request;
        unsigned als = 1;
        PE_parse_boot_argn("als-auto", &als, sizeof als);
        __atomic_store_n(&native_als_auto, als ? 1 : 0, __ATOMIC_RELEASE);
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
        gLockLock = IOSimpleLockAlloc();
        if (!gLockLock) return false;
        if (!registerSleepWakeInterest(&sleepWake, nullptr, nullptr)) IOLog("sheng backlight: no sleep/wake interest\n");
        if (!IOService::getServiceRoot()->registerInterest(gIOConsoleSecurityInterest, &sessionChanged, nullptr, nullptr))
            IOLog("liuqin backlight: macOS does not say when the screen is locked\n");
#endif
        for (unsigned i = 0; i < 2; ++i) {
            uint32_t config = 0;
            if (usable[i] && gSe[i].va) {
                const GeniIo io = {ioRead, ioWrite, (void *)gSe[i].va};
                engine[i].usable = geni_i2c_prepare(&engine[i].bus, &io, kAddress, &config) == 0;
            } else {
                engine[i].usable = false;
            }
            native_backlight_stats[7 + i] = (int32_t)config;
            engine[i].started = !engine[i].usable;
            engine[i].written = -1;
            if (!engine[i].usable) native_backlight_stats[3 + i] = -1;
        }
        if (!engine[0].usable && !engine[1].usable) return false;
        gInbox = inbox;
        native_backlight_stats[0] = 2;
        loop->runAction(&ShengBacklight::begin, this);
        return true;
    }
    // The panel's nits for a level, taking the top level for kMaxNits. With the chip's exponential mapping (BL_CFG1 bit 3 clear)
    // current_ratio(code) = 1.003040572^code / 500, so nits(code) = 1.003040572^code; Q24 powers 1.003040572^(2^k) for k = 0..10 avoid
    // floating point in the kernel. With the linear mapping they are in proportion.
    static uint32_t milliNitsForLevel(uint32_t value) {
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
        if (value == 0) return 0;
        if (value >= kMaxLevel) return kMaxNits * 1000;
        if (__atomic_load_n(&gLinearMap, __ATOMIC_ACQUIRE)) {
            const uint32_t milli = (uint32_t)((uint64_t)value * kMaxNits * 1000 / kMaxLevel);
            return milli < kMinMilliNits ? kMinMilliNits : milli;
        }
        if (value <= kMinLevel) return kMinMilliNits;
        static const uint64_t kExpBitQ24[11] SHENG_BL_RO_CONST = {
            16828228, 16879396, 16982198, 17189684, 17612293, 18488935,
            20375295, 24745026, 36496897, 79394785, 375719779
        };
        uint64_t acc = 1ULL << 24;
        for (unsigned bit = 0; bit < 11; ++bit) {
            if ((value >> bit) & 1u) acc = (acc * kExpBitQ24[bit] + (1ULL << 23)) >> 24;
        }
        const uint32_t milli = (uint32_t)((acc * 1000 + (1ULL << 23)) >> 24);
        return milli < kMinMilliNits ? kMinMilliNits : milli > kMaxNits * 1000 ? kMaxNits * 1000 : milli;
#else
        return (uint32_t)((uint64_t)value * kMaxNits * 1000 / kMaxLevel);
#endif
    }
    // Signed 16.16 nits. macOS inverts the chip's curve so that the light tracks the nits asked for; iPadOS keeps its proportional mapping.
    // Zero (display off, sleep, lid closed) is dark; anything above it stays readable.
    static uint32_t levelForNits(int32_t fixed) {
        if (fixed <= 0) return 0;
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
        const uint32_t floor = __atomic_load_n(&gLinearMap, __ATOMIC_ACQUIRE) ? kLinearFloor : kMinLevel;
        if (fixed <= kMacMarketingTable[0]) return floor;
        if (fixed >= (int32_t)(kMaxNits << 16)) return kMaxLevel;
        const uint64_t targetMilli = ((uint64_t)(uint32_t)fixed * 1000 + (1ULL << 15)) >> 16;
        uint32_t low = floor, high = kMaxLevel;
        while (low < high) {
            const uint32_t middle = low + (high - low + 1) / 2;
            if (milliNitsForLevel(middle) <= targetMilli) low = middle;
            else high = middle - 1;
        }
        return low;
#else
        const uint64_t scale = (uint64_t)kMaxNits << 16;
        const uint64_t scaled = ((uint64_t)fixed * kMaxLevel + scale / 2) / scale;
        return scaled < 1 ? 1 : scaled > kMaxLevel ? kMaxLevel : (uint32_t)scaled;
#endif
    }
    IOReturn setProperties(OSObject *properties) override {
        OSDictionary *dictionary = OSDynamicCast(OSDictionary, properties);
        if (!dictionary) return kIOReturnBadArgument;
        // iPadOS 27 sends signed 16.16 nits and ramps them itself (zero or less is the display going dark); iPadOS 17 sends a level and a
        // fade period in 16.16 seconds.
        uint32_t goal;
        uint64_t milliseconds = 0;
        if (OSNumber *nits = OSDynamicCast(OSNumber, dictionary->getObject("brightness-nits"))) {
            goal = levelForNits((int32_t)nits->unsigned32BitValue());
        } else if (OSNumber *brightness = OSDynamicCast(OSNumber, dictionary->getObject("brightness"))) {
            OSNumber *fadePeriod = OSDynamicCast(OSNumber, dictionary->getObject("FadePeriod"));
            const int32_t requested = (int32_t)brightness->unsigned32BitValue();
            goal = requested < 0 ? 0 : (uint32_t)requested > kMaxLevel ? kMaxLevel : (uint32_t)requested;
            milliseconds = fadePeriod ? ((uint64_t)fadePeriod->unsigned32BitValue() * 1000) >> 16 : 0;
            if (milliseconds > 5000) milliseconds = 5000;
        } else {
            return kIOReturnSuccess;
        }
        bump(1);
        native_backlight_request[0] = (int32_t)goal;
        native_backlight_request[1] = (int32_t)milliseconds;
        // Handed to the work loop without waiting for it (a runAction here blocks backboardd's brightness thread on the work loop's
        // gate; int-277 got 53 requests in the first 41 s and none after): a newer request replaces one not yet taken. The request timer, not
        // the interrupt source, carries it: int-278 signalled the interrupt source for 345 requests and wrote none.
        // Only pause auto-brightness on genuine manual brightness adjustments, not no-op refreshes,
        // ±8 DBV nits-quantization round-trips, display-off (goal == 0) writes, or the brightness
        // restored on boot/wake/lid-open. A fade to off must not clear gDisplayOff mid-way either, or
        // an ALS tick can overwrite the pending dark request.
        const uint64_t nowNs = backlightNowNs();
        const uint32_t wasOff = __atomic_load_n(&gDisplayOff, __ATOMIC_ACQUIRE);
        const bool dark = wasOff || __atomic_load_n(&gSystemAsleep, __ATOMIC_ACQUIRE) ||
                          __atomic_load_n(&gWaking, __ATOMIC_ACQUIRE) || __atomic_load_n(&gLidClosed, __ATOMIC_ACQUIRE);
        const bool firstLit = __atomic_load_n(&brightnessSeen, __ATOMIC_ACQUIRE) == 0;
        __atomic_store_n(&gDisplayOff, goal == 0 ? 1u : 0u, __ATOMIC_RELEASE);
        if (goal == 0) __atomic_store_n(&gRelightGraceUntilNs, 0ull, __ATOMIC_RELEASE);
        else if (dark || firstLit) __atomic_store_n(&gRelightGraceUntilNs, nowNs + kRelightGraceNs, __ATOMIC_RELEASE);
        const uint32_t diffA = goal > asked ? goal - asked : asked - goal;
        const uint32_t diffL = goal > level ? goal - level : level - goal;
        if (goal > 0) {
            if (firstLit) {
                __atomic_store_n(&brightnessSeen, 1u, __ATOMIC_RELEASE);
                if (&sheng_als_target_reset) sheng_als_target_reset();
            } else if (dark) {
                // Restored after display-off/sleep/lid: let the ALS controller emit its target again.
                if (&sheng_als_target_reset) sheng_als_target_reset();
            } else {
                const uint64_t grace = __atomic_load_n(&gRelightGraceUntilNs, __ATOMIC_ACQUIRE);
                if (grace && nowNs < grace) {
                    // CoreBrightness ramps the restored level in small steps after a wake; none of
                    // them is a manual adjustment, and the ALS must not interleave with them.
                    if (&sheng_als_target_reset) sheng_als_target_reset();
                } else if (diffA > 8 && diffL > 8) {
                    __atomic_store_n(&gManualBacklightNs, nowNs, __ATOMIC_RELEASE);
                    if (&sheng_als_target_reset) sheng_als_target_reset();
                    if (&sheng_als_manual_adjust && __atomic_load_n(&native_als_auto, __ATOMIC_ACQUIRE))
                        sheng_als_manual_adjust(milliNitsForLevel(goal));
                }
            }
        } else if (&sheng_als_target_reset) {
            sheng_als_target_reset();
        }
        __atomic_store_n(&gRequest, 1ull << 63 | (uint64_t)goal << 16 | milliseconds, __ATOMIC_RELEASE);
        request->setTimeoutUS(1);
        publish(goal);
        return kIOReturnSuccess;
    }
};
#if __has_feature(ptrauth_calls)
// OSDefineMetaClassAndStructors(ShengBacklight, IOService) with getMetaClass answering the AppleARMBacklight metaclass after impersonate().
ShengBacklight::MetaClass ShengBacklight::gMetaClass;
const OSMetaClass * const ShengBacklight::metaClass = &ShengBacklight::gMetaClass;
const OSMetaClass * const ShengBacklight::superClass = &IOService::gMetaClass;
ShengBacklight::ShengBacklight(const OSMetaClass *meta) : IOService(meta) {}
ShengBacklight::~ShengBacklight() {}
const OSMetaClass *ShengBacklight::getMetaClass() const
{
    return __atomic_load_n(&gImpersonating, __ATOMIC_ACQUIRE) && gAppleClass ? gAppleClass : &gMetaClass;
}
OSMetaClassConstructorInit(ShengBacklight, IOService, )
OSDefineDefaultStructors(ShengBacklight, IOService)
#else
OSDefineMetaClassAndStructors(ShengBacklight, IOService)
#endif

// The keyboard cover's lid (KeyboardProbe.cpp publishLid, macOS): closed, the panel goes dark; open, it shows the level asked for again.
// Called from the keyboard thread; the work loop applies it (a timer carries it, as setProperties does a brightness), so this never waits.
extern "C" void sheng_backlight_als_reset_manual(void) {
    __atomic_store_n(&gManualBacklightNs, 0ull, __ATOMIC_RELEASE);
}

// Returns 1 when an ALS brightness request was accepted and armed on the backlight work loop, 0 when skipped.
extern "C" int sheng_backlight_set_als_nits(int32_t nits_16_16) {
    if (!__atomic_load_n(&native_als_auto, __ATOMIC_ACQUIRE) ||
        __atomic_load_n(&gLidClosed, __ATOMIC_ACQUIRE) ||
        __atomic_load_n(&gSystemAsleep, __ATOMIC_ACQUIRE) ||
        __atomic_load_n(&gDisplayOff, __ATOMIC_ACQUIRE)) {
        native_backlight_als_stats[3] = native_backlight_als_stats[3] + 1u;
        return 0;
    }
    const uint64_t now = backlightNowNs();
    const uint64_t grace = __atomic_load_n(&gRelightGraceUntilNs, __ATOMIC_ACQUIRE);
    if (grace && now < grace) {
        native_backlight_als_stats[3] = native_backlight_als_stats[3] + 1u;
        return 0;
    }
    const uint64_t manual = __atomic_load_n(&gManualBacklightNs, __ATOMIC_ACQUIRE);
    if (manual && now > manual && (now - manual) < kManualPauseNs) {
        native_backlight_als_stats[2] = native_backlight_als_stats[2] + 1u;
        return 0;
    }
    IOTimerEventSource *timer = gReqTimer;
    if (!timer) return 0;
    const uint32_t goal = ShengBacklight::levelForNits(nits_16_16);
    if (goal < 1) return 0;
    __atomic_store_n(&gRequest, 1ull << 63 | (uint64_t)goal << 16 | 400ull, __ATOMIC_RELEASE);
    timer->setTimeoutMS(1);
    native_backlight_als_stats[0] = native_backlight_als_stats[0] + 1u;
    native_backlight_als_stats[1] = goal;
    return 1;
}

extern "C" void sheng_backlight_lid(bool closed) {
    __atomic_store_n(&gLidClosed, closed ? 1u : 0u, __ATOMIC_RELEASE);
    IOLog("sheng backlight: lid %s, panel %s\n", closed ? "closed" : "open", closed ? "dark" : "back to its level");
    if (IOTimerEventSource *timer = gLidTimer) timer->setTimeoutUS(1);
}

// Called by BacklightProbe.cpp once this file's classes are registered (its static initializer runs between preModLoad and postModLoad).
// The service starts with the engines' level reads in flight and publishes itself when they are answered.
extern "C" void sheng_backlight_start(void) {
    Window tlmm = {};
    if (!mapWindow(gGcc, kGcc, kGccMapSize) || !mapWindow(gSe[0], kSeA, 0x4000)) {fail(1, -12); return;}
    native_backlight_stats[0] = 1;
    wr(gGcc.va, kGccGpll0Vote, rd(gGcc.va, kGccGpll0Vote) | 1u);
    wr(gGcc.va, kGccVote, rd(gGcc.va, kGccVote) | kVoteBits);
    for (uint32_t halt : kHalt) {
        if (rd(gGcc.va, halt) & (1u << 1)) continue;
        unsigned us = 0;
        while ((rd(gGcc.va, halt) & (1u << 31)) && us < 200) {IODelay(1); ++us;}
        if (us == 200) {fail(2, (int)halt); IOLog("liuqin backlight: clock halt timeout 0x%x\n", halt); return;}
    }
    // Ensure TLMM GPIO 4/5 are muxed to qup1 (func 1, 2 mA, pull-up) for i2c1@984000.
    if (mapWindow(tlmm, kTlmm + kI2c1SdaGpio * kGpioStride, 2 * kGpioStride)) {
        const uint32_t pinCfg = (1u << 2) | (0u << 6) | 3u;
        wr(tlmm.va, 0, pinCfg);
        wr(tlmm.va, (kI2c1SclGpio - kI2c1SdaGpio) * kGpioStride, pinCfg);
        tlmm.map->release();
    }
    // If ABL cleared GENI_CLK_CFG or GENI_SCL_COUNTERS after splash, program 100 kHz timing on 19.2 MHz TCXO (DFS level 0).
    if (!(rd(gSe[0].va, GENI_CLK_CFG) & 1u) || !rd(gSe[0].va, GENI_SCL_COUNTERS)) {
        wr(gSe[0].va, kGeniClkSel, 0);
        wr(gSe[0].va, GENI_CLK_CFG, kI2c100kClkCfg);
        wr(gSe[0].va, GENI_SCL_COUNTERS, kI2c100kScl);
    }
    const bool usable[2] = {true, false};
    ShengBacklight *backlight = OSTypeAlloc(ShengBacklight);
    if (!backlight || !backlight->init() || !backlight->attach(IOService::getPlatform()) || !backlight->startBacklight(usable)) {
        if (backlight) backlight->release();
        fail(3, -19);
        IOLog("liuqin backlight: start failed cfg=0x%x scl=0x%x ifd=0x%x\n",
              rd(gSe[0].va, GENI_FW_REVISION), rd(gSe[0].va, GENI_SCL_COUNTERS), rd(gSe[0].va, GENI_IF_DISABLE));
        return;
    }
    backlight->release();
}
