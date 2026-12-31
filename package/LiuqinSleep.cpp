// SPDX-License-Identifier: BSD-2-Clause-Patent
// macOS's system sleep on liuqin (boot argument platform-sleep=1, a default of the macOS kernel). ArmCpu (drivers/ArmCpu) turns the other
// cores off and waits on the boot core with interrupts masked; this file tells it what ends the wait: the lid opening and the power
// key. The chips keep their power: only the processor stops, and Wi-Fi's radio goes off for that time. From UniXNU-sheng's
// ShengSleep.cpp, without its deeper processor state, which reset that tablet when its lid opened.
// - prepare: turns off every pin interrupt of this processor but the lid's.
// - should_wake: the lid was closed and is open, or the power key was pressed (ButtonProbe.cpp).
// - tick: feeds the hypervisor's 30 s watchdog, as BootReset.c's thread does while awake.
// These four run on the boot core alone with interrupts masked: no locks, no logging, no allocation.
// A wake by the lid or the power key asks the power manager for user activity, so that the display comes on.
#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOMessage.h>
#include <IOKit/pwr_mgt/RootDomain.h>
#include <kern/thread.h>
#include <pexpert/pexpert.h>
extern "C" {
#include "ShengSleep.h"
#include "TouchBoard.h"
}
#include "LiuqinSleep.h"

// ArmCpuSleep.h's layouts: the board does not build against the driver's headers.
struct armcpu_sleep_board {
    void (*prepare)(void);
    int (*should_wake)(uint32_t intid);
    void (*restore)(void);
    const uint32_t *wake_spis;
    uint32_t wake_spi_count;
    void (*tick)(void);
    uint32_t tick_s;
};
struct armcpu_sleep_stats {
    uint32_t phase, entries, spurious, last_intid, last_reason, cpu_off_failures;
    uint64_t asleep_ticks;
    uint32_t masked, ticks, unarmed;
};
static_assert(sizeof(armcpu_sleep_board) == 56 && sizeof(armcpu_sleep_stats) == 48, "ArmCpuSleep.h's layouts changed");
extern "C" int armcpu_sleep_register(const struct armcpu_sleep_board *);
extern "C" volatile struct armcpu_sleep_stats armcpu_sleep_stats;
extern "C" int sheng_buttons_sleep_check(void);
extern "C" volatile uint32_t native_keyboard_lid_closed;   // ButtonProbe.cpp: the lid as macOS was last told
extern "C" void boot_reset_watchdog_ping(void);
extern "C" volatile int32_t boot_reset_wdt_stats[4];
extern "C" void liuqin_gpu_after_sleep(void) __attribute__((weak_import));
extern "C" volatile int32_t native_battery_stats[16] __attribute__((weak_import));
extern "C" volatile int32_t native_charger_auth_stats[44] __attribute__((weak_import));
extern "C" void sheng_wifi_awdl_sleep_quiesce(void);   // WifiAwdl.cpp
extern "C" void sheng_battery_sleep(int sleeping);   // ShengBattery.cpp: waits up to 3 s until fast charging is given up
extern "C" void sheng_wifi_sleep_radio(int sleeping);   // WifiNet.cpp: waits up to 2 s for the radio to go off
extern "C" void liuqin_touch_sleep_changed(void) __attribute__((weak_import));   // TouchProbe.cpp
extern "C" void sheng_dp_sleep_quiesce(void) __attribute__((weak_import));   // ShengDp.cpp: a display on a dock is let go of
extern "C" void sheng_dp_sleep_wake(void) __attribute__((weak_import));      // ShengDp.cpp: and looked for again
extern "C" {
// Read by BootLog.c and BootDiagExport.c: [0] stage (1 probing, 2 registered, negatives: the step that failed), [1] waits prepared,
// [2] lid wakes, [3] power key wakes, [4] lid pin interrupts that woke nothing, [5] registration answer, [6] will sleep, [7] powered on.
volatile int32_t sheng_sleep_stats[8];
// 1 from the notice of a sleep to that of its end (ArmCpu, HidInputProbe.cpp).
volatile uint32_t sheng_system_sleeping;
extern volatile int32_t native_battery_raw[10], native_battery_stats[16];   // ShengBattery.cpp
}

namespace {
constexpr uint32_t kIo = 0x4, kIntrCfg = 0x8, kIntrStatus = 0xc;
constexpr IOOptionBits kWakeEventSource = 0x1;   // kIOPMWakeEventSource (IOPMPrivate.h)
IOMemoryMap *gMap;
uintptr_t gPins;
uint32_t gSaved[LQ_SLEEP_PINS];
uint32_t gEntries;   // the waits so far as the sleep under way was announced
volatile int gSource;   // sheng_wake_source of the last wake
bool gLidWasClosed;     // at the start of the wait or since
// What a sleep takes from the battery: the sum of its two gauges as the sleep was announced, and as the second or third round of readings
// after the wake has it. The percentage does not tell: the firmware lets it follow slowly after a wake (56 to 52 % within 4 minutes, 2026-12-30).
struct Charge {int64_t uah; int32_t mv; uint64_t at;};
Charge gBefore;
volatile uint32_t gReadAfter;   // the rounds of readings to wait for, 0: nothing to tell
const uint32_t kWakeSpis[] = {LQ_SLEEP_PIN_INTID, LQ_SLEEP_POWER_INTID};

volatile uint32_t &reg(uint32_t pin, uint32_t offset) {
    return *reinterpret_cast<volatile uint32_t *>(gPins + static_cast<uintptr_t>(pin) * TB_GPIO_STRIDE + offset);
}
void barrier() {__asm__ volatile("dsb sy" ::: "memory");}
bool lidClosed() {return !(reg(LQ_SLEEP_LID_PIN, kIo) & 1u);}
void count(unsigned i) {sheng_sleep_stats[i] = sheng_sleep_stats[i] + 1;}

void prepare() {
    gSource = ShengWakeNone;
    for (uint32_t i = 0; i < LQ_SLEEP_PINS; ++i) {
        if (!lq_sleep_pin_usable(i)) continue;
        gSaved[i] = reg(i, kIntrCfg);
        if (lq_sleep_pin_masked(i, gSaved[i])) reg(i, kIntrCfg) = gSaved[i] & ~1u;
    }
    // A lid opened too late for macOS to hear of it before the wait: counts as closed, and ends the wait at once.
    gLidWasClosed = lidClosed() || native_keyboard_lid_closed != 0;
    const uint32_t cfg = lq_sleep_lid_cfg(gSaved[LQ_SLEEP_LID_PIN], gLidWasClosed);
    reg(LQ_SLEEP_LID_PIN, kIntrCfg) = cfg;
    reg(LQ_SLEEP_LID_PIN, kIntrStatus) = 0;
    barrier();
    reg(LQ_SLEEP_LID_PIN, kIntrCfg) = cfg | 1u;
    barrier();
    count(1);
}

int shouldWake(uint32_t intid) {
    if (intid == LQ_SLEEP_PIN_INTID) {
        // Cleared before the pin is read, so that a move after the reading interrupts again.
        reg(LQ_SLEEP_LID_PIN, kIntrStatus) = 0;
        barrier();
        if (lq_sleep_lid_wakes(lidClosed(), &gLidWasClosed)) {gSource = ShengWakeLid; return 1;}
        count(4);
        return 0;
    }
    if (intid == LQ_SLEEP_POWER_INTID && sheng_buttons_sleep_check()) {gSource = ShengWakePower; return 1;}
    return 0;
}

// What the other pins latched meanwhile stays for their drivers, once interrupts are on again.
void restore() {
    for (uint32_t i = 0; i < LQ_SLEEP_PINS; ++i)
        if (i == LQ_SLEEP_LID_PIN || lq_sleep_pin_masked(i, gSaved[i])) reg(i, kIntrCfg) = gSaved[i];
    reg(LQ_SLEEP_LID_PIN, kIntrStatus) = 0;
    barrier();
    if (gSource == ShengWakeLid) count(2);
    if (gSource == ShengWakePower) count(3);
}

const armcpu_sleep_board gBoard = {prepare, shouldWake, restore, kWakeSpis, sizeof kWakeSpis / sizeof kWakeSpis[0],
                                   boot_reset_watchdog_ping, 10};

uint64_t counterMs(uint64_t ticks) {
    uint64_t hz;
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(hz));
    return hz >= 1000 ? ticks / (hz / 1000) : 0;
}

void powerSnapshot(const char *phase) {
    if (&native_battery_stats && &native_charger_auth_stats)
        IOLog("liuqin sleep: %s usb_type=%d pct=%d ma=%d auth=%d errors=%d waits=%u ticks=%u watchdog_pings=%d\n",
              phase, native_battery_stats[10], native_battery_stats[1], native_battery_stats[3],
              native_charger_auth_stats[0], native_charger_auth_stats[9],
              armcpu_sleep_stats.entries, armcpu_sleep_stats.ticks, boot_reset_wdt_stats[3]);
}

Charge charge() {
    uint64_t ticks;
    __asm__ volatile("isb\n\tmrs %0, cntpct_el0" : "=r"(ticks));
    const int32_t one = native_battery_raw[1], two = native_battery_raw[3];   // uAh, negative without a reading
    return {one >= 0 && two >= 0 && (one || two) ? static_cast<int64_t>(one) + two : -1, native_battery_stats[2], ticks};
}

void tellDrain() {
    const uint32_t due = __atomic_load_n(&gReadAfter, __ATOMIC_ACQUIRE);
    if (!due || static_cast<int32_t>(static_cast<uint32_t>(native_battery_stats[6]) - due) < 0) return;
    __atomic_store_n(&gReadAfter, 0u, __ATOMIC_RELEASE);
    const Charge now = charge(), before = gBefore;
    if (now.uah < 0 || before.uah < 0) return;
    const uint64_t ms = counterMs(now.at - before.at);
    IOLog("liuqin sleep: battery %lld mAh, %d mV before, %lld mAh, %d mV after %llu s: %d mA out of it on average%s\n", before.uah / 1000, before.mv,
          now.uah / 1000, now.mv, ms / 1000, lq_sleep_mean_ma(before.uah, now.uah, ms), native_battery_stats[5] & 2 ? "; a supply is there" : "");
}

IOReturn sleepWake(void *, void *, UInt32 message, IOService *, void *, vm_size_t) {
    IOPMrootDomain *root = IOService::getPMRootDomain();
    const char *source = gSource == ShengWakeLid ? "liuqin lid" : "liuqin power key";
    switch (message) {
    case kIOMessageSystemWillSleep:
        __atomic_store_n(&sheng_system_sleeping, 1u, __ATOMIC_RELEASE);
        if (&liuqin_touch_sleep_changed) liuqin_touch_sleep_changed();
        gSource = ShengWakeNone;   // a sleep taken back before the wait must not claim the wake of the one before
        gEntries = armcpu_sleep_stats.entries;
        __atomic_store_n(&gReadAfter, 0u, __ATOMIC_RELEASE);
        gBefore = charge();
        count(6);
        IOLog("liuqin sleep: going to sleep, lid %s\n", lidClosed() ? "closed" : "open");
        powerSnapshot("prepare");
        sheng_battery_sleep(1);
        if (sheng_dp_sleep_quiesce) sheng_dp_sleep_quiesce();
        sheng_wifi_awdl_sleep_quiesce();
        sheng_wifi_sleep_radio(1);
        boot_reset_watchdog_ping();
        powerSnapshot("radio-off");
        break;
    case kIOMessageSystemWillNotSleep:
        __atomic_store_n(&sheng_system_sleeping, 0u, __ATOMIC_RELEASE);
        if (&liuqin_touch_sleep_changed) liuqin_touch_sleep_changed();
        sheng_wifi_sleep_radio(0);
        sheng_battery_sleep(0);
        if (sheng_dp_sleep_wake) sheng_dp_sleep_wake();
        break;
    case kIOMessageSystemWillPowerOn:
        if (root && gSource != ShengWakeNone) root->claimSystemWakeEvent(root, kWakeEventSource, source);
        break;
    case kIOMessageSystemHasPoweredOn: {
        __atomic_store_n(&sheng_system_sleeping, 0u, __ATOMIC_RELEASE);
        if (&liuqin_touch_sleep_changed) liuqin_touch_sleep_changed();
        sheng_wifi_sleep_radio(0);
        sheng_battery_sleep(0);
        if (sheng_dp_sleep_wake) sheng_dp_sleep_wake();
        count(7);
        __atomic_store_n(&gReadAfter, (static_cast<uint32_t>(native_battery_stats[6]) + 2) | 1u, __ATOMIC_RELEASE);
        const volatile struct armcpu_sleep_stats &st = armcpu_sleep_stats;
        if (st.entries == gEntries) {IOLog("liuqin sleep: ended before the processor slept\n"); break;}
        if (liuqin_gpu_after_sleep) liuqin_gpu_after_sleep();
        powerSnapshot("resume-cached");
        IOLog("liuqin sleep: awake, by %s after %u waits\n", sheng_sleep_woke_by(st.last_reason, gSource), st.entries - gEntries);
        if (root && gSource != ShengWakeNone) root->requestUserActive(root, source);
        break;
    }
    default:
        break;
    }
    return kIOReturnSuccess;
}

// ArmCpu takes the wake sources once its boot core has started, after this probe: asked for up to a minute.
void sleepThread(void *, wait_result_t) {
    thread_set_thread_name(current_thread(), "liuqin sleep");
    int rc = -1;
    for (unsigned tries = 0; tries <= 240 && (rc = armcpu_sleep_register(&gBoard)) != 0; ++tries) IOSleep(250);
    sheng_sleep_stats[5] = rc;
    if (rc) {sheng_sleep_stats[0] = -3; IOLog("liuqin sleep: ArmCpu refused the wake sources (%d)\n", rc); return;}
    IONotifier *notifier = nullptr;
    for (unsigned tries = 0; tries <= 240 && !notifier; ++tries) {
        if (IOService::getPMRootDomain()) notifier = registerSleepWakeInterest(sleepWake, nullptr, nullptr);
        if (!notifier) IOSleep(250);
    }
    if (!notifier) {sheng_sleep_stats[0] = -4; IOLog("liuqin sleep: no sleep/wake interest\n"); return;}
    sheng_sleep_stats[0] = 2;
    IOLog("liuqin sleep: wakes by the lid (now %s) and the power key\n", lidClosed() ? "closed" : "open");
    // Every wait of the processor: one that ends without the display (a dark wake) sends this driver no message.
    for (uint32_t told = armcpu_sleep_stats.entries;; IOSleep(1000)) {
        const volatile struct armcpu_sleep_stats &st = armcpu_sleep_stats;
        tellDrain();
        if (st.entries == told) continue;
        told = st.entries;
        IOLog("liuqin sleep: wait %u took %llu ms, ended by %s (intid %u, reason %u); lid pin interrupts turned down %d, spurious %u, "
              "masked %u, ticks %u, unarmed %u, cpu_off failures %u\n", told, counterMs(st.asleep_ticks),
              sheng_sleep_woke_by(st.last_reason, gSource), st.last_intid, st.last_reason, sheng_sleep_stats[4], st.spurious, st.masked,
              st.ticks, st.unarmed, st.cpu_off_failures);
    }
}
}  // namespace

extern "C" void liuqin_sleep_probe(void) {
    unsigned enabled = 0;
    if (!PE_parse_boot_argn("platform-sleep", &enabled, sizeof enabled) || enabled != 1 || sheng_sleep_stats[0]) return;
    sheng_sleep_stats[0] = 1;
    IODeviceMemory *memory = IODeviceMemory::withRange(TB_TLMM_BASE, static_cast<IOByteCount>(LQ_SLEEP_PINS) * TB_GPIO_STRIDE);
    gMap = memory ? memory->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
    if (memory) memory->release();
    gPins = gMap ? static_cast<uintptr_t>(gMap->getVirtualAddress()) : 0;
    if (!gPins) {sheng_sleep_stats[0] = -2; return;}
    thread_t thread = nullptr;
    if (kernel_thread_start(sleepThread, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);
    else sheng_sleep_stats[0] = -5;
}
