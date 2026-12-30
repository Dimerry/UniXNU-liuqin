// SPDX-License-Identifier: BSD-2-Clause-Patent
// The Xiaomi Pad 6 Pro's magnetic keyboard cover: keys and touchpad behind the Nanosic WN8030 bridge on the tablet's side of the pogo
// pins, I2C13 (QUP1 SE5, 0xa94000), client 0x4c. On this tablet the bridge starts its own firmware: it needs its rails, a reset and
// 500 ms, then sends frames by itself (LiuqinKeyboardFrame.h), without a firmware image or authentication. The hardware facts are
// those of the working Linux port (yzddmr6/linux-sm8450-liuqin sm8475-xiaomi-liuqin.dts, drivers/hid/hid-nanosic.c); the transfer and
// HID parts follow UniXNU-sheng's KeyboardProbe.cpp, whose HID devices (KeyboardCover.cpp) and touchpad conversion (Wn8030.h) are used
// as they are. One kernel thread brings it up in order:
//   1  pins: bridge held in reset, I2C function, inputs
//   2  rails L12C 1.8 V and L13C 3.3 V through active TCS 2 of the apps RSC (shared with USB and the microphones, under AppsSmmuLock),
//      then the bridge's supply switch, reset released, wake high
//   3  QUP1 clocks and the GENI I2C engine at 100 kHz from the 19.2 MHz DFS level
//   4  the engine interrupt (SPI 358)
//   5  the bridge answers: its version is asked for, and the HID devices are published with the first valid frame
//   6  the frame interrupt (GPIO 50, through the shared TLMM summary interrupt SPI 208)
//   7  serving: one 68-byte frame read per interrupt
// keyboard=0 leaves all of it out. The log never shows which keys were pressed: a key report is only counted.
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOService.h>
#include <IOKit/IOMessage.h>
#include <libkern/c++/OSMetaClass.h>
#include <kern/thread.h>
#include <kern/clock.h>
#include <pexpert/pexpert.h>
#include <mach/kmod.h>
#include <string.h>
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
#include <IOKit/pwr_mgt/RootDomain.h>
#endif
#include "AppsSmmuLock.h"
extern "C" {
#include "GeniI2c.h"
#include "LiuqinKeyboardFrame.h"
#include "QcomRpmh.h"
#include "TouchBoard.h"
#include "Wn8030.h"
}

extern kmod_info_t g_kernel_kmod_info;
extern "C" kern_return_t OSKextLoadKextWithIdentifier(const char *);
extern "C" void sheng_keyboard_cover_static_init(void) __asm__("__GLOBAL__sub_I_KeyboardCover.cpp");
extern "C" IOService *sheng_keyboard_cover_allocate(void);
extern "C" void sheng_keyboard_cover_input(IOService *, const uint8_t *, uint32_t);
extern "C" int armcpu_spi_attach(uint32_t, bool, void (*)(void *), void *, uint32_t *, uint64_t *) __attribute__((weak_import));
extern "C" int armcpu_spi_share(uint32_t, void (*)(void *), void *) __attribute__((weak_import));
extern "C" bool sm8550_gcc_update32(volatile uint32_t *, uint32_t, uint32_t) __attribute__((weak_import));
extern "C" volatile uint32_t native_keyboard_lid_closed;   // ButtonProbe.cpp: the lid sensor
extern "C" volatile int32_t native_keyboard_hid_stats[6];   // KeyboardCover.cpp

// BootLog.c's keyboard line, as far as this bridge has it: [0] stage (the list above; negative: the step that failed), [1] the failure's
// detail, [2] engine: protocol << 24 | clock config, [5] frame interrupts, [6] frames read, [7] keyboard | consumer << 8 |
// touchpad << 16 reports passed (low 8 bits each), [8] HID devices published, [10] input passes (the lid is open), [11] I2C failures,
// [12] engine interrupts, [13] last I2C error | its M_IRQ status << 8, [15] frames that are none |
// vendor reports << 16, [16] palms sent as lifted
extern "C" {volatile int32_t native_keyboard_stats[17];}
// The touchpad's own coordinates over every touching contact: X min, X max, Y min, Y max (-1 before the first).
extern "C" {volatile int32_t native_keyboard_touch_range[4] = {-1, -1, -1, -1};}
// Reports with a key, button or finger in them: the CPU and GPU governors take them as user input, like touches on the screen.
extern "C" {volatile uint32_t native_keyboard_input_count;}
// 1 while the magnetic keyboard cover reports itself attached (also exported as kern.liuqin_kbd_attached).
extern "C" {volatile uint32_t native_keyboard_attached;}

namespace {
constexpr uint64_t kSe = 0x00a94000ULL, kRsc = 0x17a20000ULL, kCmdDb = 0x80860000ULL;
constexpr uint32_t kCmdDbSize = 0x20000, kRscTcs = 0xd00, kTcs = 2;
// gcc-sm8450.c, enable register 0x62008: bit 18 wrap1 core 2x, 19 core, 20 M AHB, 21 S AHB, 27 SE5; then their halt registers.
constexpr uint32_t kVoteBits = (1u << 18) | (1u << 19) | (1u << 20) | (1u << 21) | (1u << 27);
constexpr uint32_t kHalts[] = {0x3314c, 0x33140, 0x28004, 0x28008, 0x28610}, kRcg = 0x28618;
constexpr uint32_t kSeIntid = 32 + 358, kTlmmIntid = 32 + TB_TLMM_SUMMARY_IRQ;
constexpr uint32_t kResetMs = 100, kReadyMs = 500, kRetryMs = 25, kLogMs = 30000;
constexpr unsigned kFailuresBeforeReset = 3, kResetsMax = 5;
// TLMM per pin (pinctrl-sm8450.c): CTL bits 1:0 pull (1 down, 3 up), 5:2 function, 8:6 drive (0: 2 mA), 9 output enable; IO bit 0 in,
// bit 1 out; INTR_CFG bit 0 enable, 1 polarity, 3:2 detection (1 rising), 4 raw status, 7:5 target (3 the application processor);
// INTR_STATUS bit 0, acknowledged with 0.
constexpr uint32_t kCtl = 0x0, kIo = 0x4, kIntrCfg = 0x8, kIntrStatus = 0xc;
constexpr uint32_t kPullDown = 1, kPullUp = 3, kOutput = 1u << 9, kFuncQup13 = 1u << 2;
enum PinIndex {PinIrq, PinStatus, PinReset, PinWake, PinPower, PinSda, PinScl, PinFolio, PinCount};
constexpr unsigned kPins[PinCount] = {50, 46, 83, 42, 62, 48, 49, 23};

uint32_t rd32(uintptr_t base, uint32_t reg) {return *reinterpret_cast<volatile uint32_t *>(base + reg);}
void wr32(uintptr_t base, uint32_t reg, uint32_t value) {
    *reinterpret_cast<volatile uint32_t *>(base + reg) = value;
    __asm__ volatile("dsb sy" ::: "memory");
}
uint32_t ioRd(void *ctx, uint32_t reg) {return rd32(reinterpret_cast<uintptr_t>(ctx), reg);}
void ioWr(void *ctx, uint32_t reg, uint32_t value) {wr32(reinterpret_cast<uintptr_t>(ctx), reg, value);}
// A device mapping; it stays for the life of the system unless the caller releases *map.
uintptr_t mapRegion(uint64_t phys, uint64_t length, IOMemoryMap **map = nullptr) {
    IODeviceMemory *memory = IODeviceMemory::withRange(phys, length);
    if (!memory) return 0;
    IOMemoryMap *mapped = memory->map(kIOMapAnywhere | kIOMapInhibitCache);
    memory->release();
    if (map) *map = mapped;
    return mapped ? static_cast<uintptr_t>(mapped->getVirtualAddress()) : 0;
}
uint64_t nowMs() {uint64_t ns; absolutetime_to_nanoseconds(mach_absolute_time(), &ns); return ns / 1000000;}
uint64_t deadlineMs(uint32_t ms) {uint64_t d; clock_interval_to_deadline(ms, kMillisecondScale, &d); return d;}
bool fail(int step, int32_t detail) {native_keyboard_stats[1] = detail; native_keyboard_stats[0] = -step; return false;}
void bump(unsigned index, int32_t by = 1) {native_keyboard_stats[index] = native_keyboard_stats[index] + by;}

struct Keyboard {
    uintptr_t pin[PinCount], gccLow, gccWrap, gccSe, gccVote, se;
    GeniI2c bus;
    IOSimpleLock *busLock;
    volatile int busResult;           // written by the engine interrupt
    volatile uint32_t frameIrqs;      // written by the pin interrupt
    // The thread's own from here on.
    IOService *hid;
    bool hidTried, passing;
    char version[LQ_KB_VERSION_BYTES + 1];
    uint32_t reports[LqKbVendor + 1], failures, resets, vendorLogged;
    uint64_t lastTypingMs, lastActivityMs;
    uint8_t frame[LQ_KB_FRAME_BYTES];
};
Keyboard *gKb;
volatile uint32_t gFrameWake, gBusWake;

uintptr_t pin(PinIndex i) {return gKb->pin[i];}
void setOutput(PinIndex i, bool high) {wr32(pin(i), kIo, high ? 2u : 0u);}
unsigned level(PinIndex i) {return rd32(pin(i), kIo) & 1u;}

// The engine interrupt: the transfer core moves FIFO words and reports the end; the thread is woken only then.
void busIrq(void *) {
    Keyboard *kb = gKb;
    IOSimpleLockLock(kb->busLock);
    const int result = geni_i2c_poll(&kb->bus);
    if (result != GeniPending) __atomic_store_n(&kb->busResult, result, __ATOMIC_RELEASE);
    IOSimpleLockUnlock(kb->busLock);
    bump(12);
    if (result != GeniPending) thread_wakeup((event_t)&gBusWake);
}

// The TLMM summary interrupt, shared with the touch screen: the bridge's frame pin only.
void frameIrq(void *) {
    if (!(rd32(pin(PinIrq), kIntrStatus) & 1u)) return;
    wr32(pin(PinIrq), kIntrStatus, 0);
    native_keyboard_stats[5] = (int32_t)__atomic_add_fetch(&gKb->frameIrqs, 1, __ATOMIC_RELEASE);
    thread_wakeup((event_t)&gFrameWake);
}

// One transfer: started under the lock the interrupt handler takes, then the thread sleeps until the handler reports its end or the
// step's deadline passes (the core then cancels, then aborts). A failed one leaves the engine ready for the next.
template <typename Start> bool transfer(Start start, uint32_t bytes) {
    Keyboard *kb = gKb;
    const uint32_t ms = 10 + bytes * 9 * 2 / 100;   // twice the time on the wire at 100 kHz
    IOInterruptState state = IOSimpleLockLockDisableInterrupt(kb->busLock);
    kb->busResult = GeniPending;
    const int started = start(&kb->bus);
    IOSimpleLockUnlockEnableInterrupt(kb->busLock, state);
    int result = started ? GeniFailed : GeniPending;
    for (unsigned step = 0; step < 4 && result == GeniPending; ++step) {
        const uint64_t deadline = deadlineMs(ms);
        wait_result_t waited = THREAD_AWAKENED;
        while ((result = __atomic_load_n(&kb->busResult, __ATOMIC_ACQUIRE)) == GeniPending && waited != THREAD_TIMED_OUT) {
            assert_wait_deadline((event_t)&gBusWake, THREAD_UNINT, deadline);
            if (__atomic_load_n(&kb->busResult, __ATOMIC_ACQUIRE) != GeniPending) {clear_wait(current_thread(), THREAD_AWAKENED); continue;}
            waited = thread_block(THREAD_CONTINUE_NULL);
        }
        if (result != GeniPending) break;
        state = IOSimpleLockLockDisableInterrupt(kb->busLock);
        result = __atomic_load_n(&kb->busResult, __ATOMIC_ACQUIRE);
        if (result == GeniPending) result = geni_i2c_timeout(&kb->bus);
        IOSimpleLockUnlockEnableInterrupt(kb->busLock, state);
    }
    if (result == GeniDone) return true;
    bump(11);
    native_keyboard_stats[13] = (int32_t)(kb->bus.error | (kb->bus.error_status << 8));
    state = IOSimpleLockLockDisableInterrupt(kb->busLock);
    geni_i2c_recover(&kb->bus, [](unsigned us) {IODelay(us);});
    IOSimpleLockUnlockEnableInterrupt(kb->busLock, state);
    return false;
}
bool readFrameOnce() {
    static const uint8_t reg = WN8030_REG_READ;
    uint8_t *frame = gKb->frame;
    return transfer([frame](GeniI2c *g) {return geni_i2c_start_read_buffer(g, &reg, 1, frame, LQ_KB_FRAME_BYTES);}, 1 + LQ_KB_FRAME_BYTES);
}
// The bridge can miss a read right after its wake or a reset; the Linux driver repeats a failed one once after the same time.
bool readFrame() {
    if (readFrameOnce()) return true;
    IOSleep(kRetryMs);
    return readFrameOnce();
}

bool setupPins() {
    Keyboard *kb = gKb;
    for (unsigned i = 0; i < PinCount; ++i)
        if (!(kb->pin[i] = mapRegion(TB_TLMM_BASE + tb_tlmm_ctl(kPins[i]), 0x1000))) return fail(1, (int32_t)kPins[i]);
    wr32(pin(PinIrq), kIntrCfg, rd32(pin(PinIrq), kIntrCfg) & ~1u);
    IOLog("liuqin keyboard: pins before setup irq=%u wake=%u reset=%u power=%u sda=%u scl=%u folio=%u\n", level(PinIrq), level(PinWake),
          level(PinReset), level(PinPower), level(PinSda), level(PinScl), level(PinFolio) ^ 1u);
    setOutput(PinReset, false);
    wr32(pin(PinReset), kCtl, kOutput);
    setOutput(PinWake, false);
    wr32(pin(PinWake), kCtl, kOutput | kPullDown);
    wr32(pin(PinIrq), kCtl, 0);
    wr32(pin(PinStatus), kCtl, 0);
    wr32(pin(PinFolio), kCtl, kPullUp);
    wr32(pin(PinSda), kCtl, kFuncQup13 | kPullUp);
    wr32(pin(PinScl), kCtl, kFuncQup13 | kPullUp);
    return true;
}

// Both rails in high power mode at their devicetree voltage, one request of three commands each (mode, millivolts, enable), as the RPMh
// regulator driver sends them. Nothing in this system asks for them otherwise, and without them the bridge holds both bus lines low.
bool setupRails() {
    struct CmdDbCopy {uint8_t *bytes = static_cast<uint8_t *>(IOMallocData(kCmdDbSize)); ~CmdDbCopy() {if (bytes) IOFreeData(bytes, kCmdDbSize);}} copy;
    struct Window {IOMemoryMap *map = nullptr; uintptr_t va = 0; ~Window() {if (map) map->release();}} db, rsc;
    db.va = mapRegion(kCmdDb, kCmdDbSize, &db.map);
    rsc.va = mapRegion(kRsc, 0x10000, &rsc.map);
    if (!copy.bytes || !db.va || !rsc.va) return fail(2, -12);
    for (uint32_t i = 0; i < kCmdDbSize; i += 4) {const uint32_t w = rd32(db.va, i); memcpy(copy.bytes + i, &w, 4);}
    const struct {const char *name; uint32_t millivolts;} rails[] = {{"ldoc12", 1800}, {"ldoc13", 3304}};
    const QcomRscLayout layout = qcom_rsc_layout(rd32(rsc.va, 0));
    const uint32_t tcs = kRscTcs + layout.tcs_stride * kTcs;
    for (unsigned i = 0; i < 2; ++i) {
        QcomRpmhResource r;
        if (qcom_cmd_db_find(copy.bytes, kCmdDbSize, rails[i].name, &r)) return fail(2, 0x100 + (int32_t)i);
        const uint32_t addresses[3] = {r.address + 8, r.address, r.address + 4}, values[3] = {7, rails[i].millivolts, 1};
        QcomRpmhWrite writes[16];
        AppsSmmuLock owner;
        if (!owner.ready()) return fail(2, -16);
        const unsigned n = qcom_rpmh_active_request(&layout, kTcs, addresses, values, 3, writes, 16);
        for (unsigned k = 0; k < n; ++k) wr32(rsc.va, kRscTcs + writes[k].offset, writes[k].value);
        IOSleep(2);
        const bool idle = rd32(rsc.va, tcs + layout.status) & 1u;
        const unsigned m = qcom_rpmh_finish(&layout, kTcs, writes, 16);
        for (unsigned k = 0; k < m; ++k) wr32(rsc.va, kRscTcs + writes[k].offset, writes[k].value);
        IOLog("liuqin keyboard: rail %s at 0x%x voted %u mV, request %s\n", rails[i].name, r.address, rails[i].millivolts,
              idle ? "done" : "still running after 2 ms");
    }
    return true;
}

void powerOn() {
    setOutput(PinPower, true);
    wr32(pin(PinPower), kCtl, kOutput);
    IOSleep(2);                        // the supply switch's start-up time
    setOutput(PinReset, true);
    setOutput(PinWake, true);
}

bool setupClocks() {
    Keyboard *kb = gKb;
    kb->gccLow = mapRegion(TB_GCC_BASE, 0x1000);
    kb->gccSe = mapRegion(TB_GCC_BASE + 0x28000, 0x1000);
    kb->gccWrap = mapRegion(TB_GCC_BASE + 0x33000, 0x1000);
    kb->gccVote = mapRegion(TB_GCC_BASE + 0x62000, 0x1000);
    if (!kb->gccLow || !kb->gccSe || !kb->gccWrap || !kb->gccVote) return fail(3, -12);
    auto vote = [&](uint32_t reg, uint32_t bits) {
        volatile uint32_t *address = reinterpret_cast<volatile uint32_t *>(kb->gccVote + (reg & 0xfff));
        return sm8550_gcc_update32 && sm8550_gcc_update32(address, 0, bits);
    };
    if (!vote(TB_GCC_GPLL0_ENABLE, 1u)) return fail(3, -5);
    for (unsigned i = 0; i < 1000 && !(rd32(kb->gccLow, TB_GCC_GPLL0_MODE) & (1u << 31)); ++i) IODelay(10);
    if (!vote(TB_GCC_VOTE_ENABLE, kVoteBits)) return fail(3, -5);
    for (unsigned i = 0; i < 2000; ++i) {
        bool running = true;
        for (uint32_t reg : kHalts) {
            const uint32_t v = rd32((reg >> 12) == 0x28 ? kb->gccSe : kb->gccWrap, reg & 0xfff);
            if ((v & TB_CBCR_CLK_OFF) && !(v & 2u)) running = false;   // off is right for a clock gated by its hardware
        }
        if (running) return true;
        IODelay(10);
    }
    return fail(3, -60);               // an engine without running clocks must not be touched
}

// 100 kHz from 19.2 MHz (i2c-qcom-geni.c: divider 7, high 10, low 12, cycle 26), as the devicetree sets this bus.
bool setupBus() {
    Keyboard *kb = gKb;
    if (!(kb->se = mapRegion(kSe, TB_SE_SIZE))) return fail(3, -12);
    const uintptr_t se = kb->se, rcg = kb->gccSe + (kRcg & 0xfff);
    unsigned dfs = TB_DFS_LEVELS;
    for (unsigned l = 0; l < TB_DFS_LEVELS && dfs == TB_DFS_LEVELS; ++l)
        if (tb_dfs_level_hz(rd32(rcg, TB_RCG_PERF_CFG(l)), rd32(rcg, TB_RCG_PERF_M(l)), rd32(rcg, TB_RCG_PERF_N(l))) == 19200000ULL) dfs = l;
    const uint32_t protocol = (rd32(se, GENI_FW_REVISION) >> 8) & 0xff;
    native_keyboard_stats[2] = (int32_t)(protocol << 24 | (rd32(se, GENI_CLK_CFG) & 0xffffff));
    if (protocol != GENI_PROTO_I2C) return fail(3, (int32_t)(0x200 | protocol));
    if (dfs == TB_DFS_LEVELS) return fail(3, 0x300);
    wr32(se, 0x28, rd32(se, 0x28) | 0x7fu);     // clock gating controls on
    wr32(se, 0xe30, rd32(se, 0xe30) | 0xfu);    // DMA clock gating controls on
    wr32(se, 0x24, 0x7fu);                      // default output control
    wr32(se, 0x20, 1u);                         // force default
    wr32(se, 0xe18, 0);                         // no GSI events
    wr32(se, 0x7c, dfs);
    wr32(se, GENI_CLK_CFG, 7u << 4 | 1u);
    wr32(se, GENI_SCL_COUNTERS, 10u << 20 | 12u << 10 | 26u);
    const GeniIo io = {ioRd, ioWr, reinterpret_cast<void *>(se)};
    uint32_t config = 0;
    if (geni_i2c_prepare(&kb->bus, &io, WN8030_ADDRESS, &config)) return fail(3, (int32_t)config);
    native_keyboard_stats[2] = (int32_t)config;
    return true;
}

// This can run before the interrupt controller driver has started, so its readiness is waited for (as the buttons driver does).
bool attachEngineIrq() {
    if (!armcpu_spi_attach || !armcpu_spi_share) return fail(4, -78);
    int rc = 0;
    for (unsigned tries = 0;; ++tries) {
        rc = armcpu_spi_attach(kSeIntid, false, busIrq, nullptr, nullptr, nullptr);
        if (rc != kIOReturnNotReady || tries == 240) break;
        IOSleep(250);
    }
    return rc ? fail(4, rc) : true;
}
bool armFrameIrq() {
    const int rc = armcpu_spi_share(kTlmmIntid, frameIrq, nullptr);
    if (rc) return fail(6, rc);
    const uint32_t cfg = (rd32(pin(PinIrq), kIntrCfg) & ~((7u << 5) | (3u << 2) | 1u)) | (3u << 5) | (1u << 4) | (1u << 2) | (1u << 1);
    wr32(pin(PinIrq), kIntrCfg, cfg);
    wr32(pin(PinIrq), kIntrStatus, 0);
    wr32(pin(PinIrq), kIntrCfg, cfg | 1u);
    return true;
}

// The HID classes register once, after their family (their superclass is IOHIDFamily's IOHIDDevice), then the cover's device attaches to
// IOHIDResource, as HidInputProbe.cpp does for the buttons and the touch screen.
IOService *createHid() {
    if (OSKextLoadKextWithIdentifier("com.apple.iokit.IOHIDFamily")) return nullptr;
    void *handle = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
    if (!handle) return nullptr;
    sheng_keyboard_cover_static_init();
    if (OSMetaClass::postModLoad(handle)) return nullptr;
    OSDictionary *match = IOService::serviceMatching("IOHIDResource");
    IOService *resource = match ? IOService::waitForMatchingService(match, 5000000000ULL) : nullptr;
    IOService *device = resource ? sheng_keyboard_cover_allocate() : nullptr;
    bool attached = false, started = false;
    if (device && device->init()) {
        attached = device->attach(resource);
        started = attached && device->start(resource);
    }
    if (!started && device) {
        if (attached) device->detach(resource);
        OSSafeReleaseNULL(device);
    }
    OSSafeReleaseNULL(resource);
    OSSafeReleaseNULL(match);
    return device;
}

void releaseInputs() {
    uint8_t keyboard[WN8030_KEYBOARD_REPORT], consumer[WN8030_CONSUMER_REPORT], touchpad[WN8030_TOUCHPAD_REPORT];
    wn8030_release_reports(keyboard, consumer, touchpad);
    if (!gKb->hid) return;
    sheng_keyboard_cover_input(gKb->hid, keyboard, sizeof keyboard);
    sheng_keyboard_cover_input(gKb->hid, consumer, sizeof consumer);
    sheng_keyboard_cover_input(gKb->hid, touchpad, sizeof touchpad);
}

// Whether the cover is on, for user space: userland/osk shows the on-screen keyboard while it is off. The bridge tells of it at start too
// when the cover is on, so no property means that it is off.
void publishAttached(bool attached) {
    static const char kKey[] = "keyboard-cover-attached";   // userland/osk/OskPolicy.h OSK_COVER_KEY
    __atomic_store_n(&native_keyboard_attached, attached ? 1u : 0u, __ATOMIC_RELEASE);
    if (!gKb->hid) return;
    gKb->hid->setProperty(kKey, attached);
    gKb->hid->messageClients(kIOMessageServicePropertyChange, const_cast<char *>(kKey));
}

// A key, a button or a finger counts as the user being there, so it keeps the display on and wakes it.
void noteUser(uint64_t now) {
    native_keyboard_input_count = native_keyboard_input_count + 1;
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
    Keyboard *kb = gKb;
    if (!wn8030_rate_limit_elapsed(kb->lastActivityMs, now, WN8030_USER_ACTIVITY_MIN_MS)) return;
    IOPMrootDomain *root = IOService::getPMRootDomain();
    if (!root) return;
    kb->lastActivityMs = now ? now : 1;
    root->requestUserActive(kb->hid ? kb->hid : static_cast<IOService *>(root), "liuqin keyboard");
#else
    (void)now;
#endif
}

void noteTouchRange(const uint8_t *report) {
    volatile int32_t *r = native_keyboard_touch_range;
    for (uint32_t f = 0; f < WN8030_TOUCHPAD_FINGERS; ++f) {
        const uint8_t *p = report + 2 + 6 * f;
        if (!(p[0] & 1u)) continue;
        const int32_t x = p[2] | p[3] << 8, y = p[4] | p[5] << 8;
        if (r[0] < 0 || x < r[0]) r[0] = x;
        if (x > r[1]) r[1] = x;
        if (r[2] < 0 || y < r[2]) r[2] = y;
        if (y > r[3]) r[3] = y;
    }
}

// For the log: how many fingers the touchpad's reports carry, the highest contact ID and count they told of, and the reports as the
// bridge sent them for a moment while three or more are down. Whether it tells of a fourth finger, and how, is not known.
struct {uint32_t reports[WN8030_TOUCHPAD_FINGERS + 1], highestId, mostTold, bursts, left, endedMs;} gFingers;

void noteFingers(const uint8_t *bytes, uint32_t now) {
    uint32_t touching = 0;
    for (uint32_t f = 0; f < WN8030_TOUCHPAD_FINGERS; ++f) {
        const uint8_t *p = bytes + 2 + 6 * f;
        if (!(p[0] & 1u)) continue;
        ++touching;
        if (p[1] > gFingers.highestId) gFingers.highestId = p[1];
    }
    const uint32_t told = bytes[WN8030_TOUCHPAD_REPORT - 1];
    if (told > gFingers.mostTold) gFingers.mostTold = told;
    ++gFingers.reports[touching];
    if (!gFingers.left && (touching >= 3 || told > 3) && gFingers.bursts < 24 && (!gFingers.bursts || now - gFingers.endedMs > 3000)) {
        ++gFingers.bursts;
        gFingers.left = 20;
    }
    if (!gFingers.left) return;
    if (!--gFingers.left) gFingers.endedMs = now;
    char hex[2 * WN8030_TOUCHPAD_REPORT + 1];
    for (unsigned i = 0; i < WN8030_TOUCHPAD_REPORT; ++i) snprintf(hex + 2 * i, 3, "%02x", bytes[i]);
    IOLog("liuqin keyboard: fingers %u at %u ms %s\n", gFingers.bursts, now, hex);
}

void handleReport(const lq_kb_report &r) {
    Keyboard *kb = gKb;
    const uint64_t now = nowMs();
    static const char *const kNames[] = {"mouse", "keyboard", "consumer", "touchpad", "vendor"};
    if (!kb->reports[r.kind]++) IOLog("liuqin keyboard: first %s report, ID 0x%02x\n", kNames[r.kind], r.bytes[0]);
    if (r.kind == LqKbVendor) {
        bump(15, 1 << 16);
        lq_kb_version(&r, kb->version);
        const int attached = lq_kb_attached(&r);
        if (attached >= 0) {
            IOLog("liuqin keyboard: cover %s\n", attached ? "attached" : "detached");
            publishAttached(attached != 0);
        }
        if (!attached) releaseInputs();    // what was held when the cover came off
        // The header of the first few (ID, sequence, source, target, message, length), to learn what this cover sends; never a payload.
        if (kb->vendorLogged < 8 && r.length >= 7) {
            ++kb->vendorLogged;
            IOLog("liuqin keyboard: vendor report %02x %02x %02x %02x %02x %02x %02x\n", r.bytes[0], r.bytes[1], r.bytes[2], r.bytes[3],
                  r.bytes[4], r.bytes[5], r.bytes[6]);
        }
        return;
    }
    if (r.kind == LqKbMouse || !kb->hid) return;   // the touchpad reports carry the same movement
    const bool pass = __atomic_load_n(&native_keyboard_lid_closed, __ATOMIC_ACQUIRE) == 0;
    if (kb->passing && !pass) releaseInputs();     // the closed lid presses keys
    kb->passing = pass;
    native_keyboard_stats[10] = pass;
    if (!pass) return;
    uint8_t touchpad[WN8030_TOUCHPAD_REPORT];
    const uint8_t *bytes = r.bytes;
    if (r.kind == LqKbTouchpad) {
        noteTouchRange(r.bytes);
        noteFingers(r.bytes, static_cast<uint32_t>(now));
        // While someone types, a lone contact the bridge calls a palm is one; otherwise it is taken as the finger (Wn8030.c).
        const int keepLone = wn8030_keep_lone_contact;
        if (kb->lastTypingMs && now - kb->lastTypingMs < WN8030_TYPING_PALM_MS) wn8030_keep_lone_contact = 0;
        bump(16, (int32_t)wn8030_touchpad_report(r.bytes, touchpad));
        wn8030_keep_lone_contact = keepLone;
        bytes = touchpad;
    } else if (r.kind == LqKbKeys && wn8030_is_typing_key(r.bytes)) kb->lastTypingMs = now;
    // The touching bits of the contacts, or any key: a report of a release alone is not the user acting.
    uint8_t active = 0;
    if (r.kind == LqKbTouchpad) {
        active = bytes[1];
        for (uint32_t f = 0; f < WN8030_TOUCHPAD_FINGERS; ++f) active |= bytes[2 + 6 * f] & 1u;
    } else for (uint32_t i = 1; i < r.length; ++i) active |= bytes[i];
    if (active) noteUser(now);
    sheng_keyboard_cover_input(kb->hid, bytes, r.length);
    bump(7, r.kind == LqKbKeys ? 1 : r.kind == LqKbConsumer ? 0x100 : 0x10000);
}

// Reads one frame and hands its reports on; false when the bus failed. The first valid frame publishes the HID devices: a tablet whose
// bridge never answers shows no keyboard.
bool handleFrame() {
    Keyboard *kb = gKb;
    if (!readFrame()) return false;
    const int kind = lq_kb_frame(kb->frame);
    if (kind < 0) {bump(15); return true;}
    bump(6);
    if (!kb->hidTried) {
        kb->hidTried = true;
        kb->hid = createHid();
        native_keyboard_stats[8] = kb->hid ? 1 : -1;
        IOLog("liuqin keyboard: HID keyboard and touchpad %s\n", kb->hid ? "published" : "did not start");
    }
    lq_kb_report r;
    for (uint32_t at = LQ_KB_FIRST_REPORT; kind > 0 && lq_kb_next(kb->frame, &at, &r);) handleReport(r);
    return true;
}

void resetBridge() {
    setOutput(PinReset, false);
    IOSleep(kResetMs);
    setOutput(PinReset, true);
    IOSleep(kReadyMs);
}

// Asks for the version, up to three times, and reads the frame with the answer: whether the bridge runs and the bus works at all.
void askVersion() {
    Keyboard *kb = gKb;
    static uint8_t command[LQ_KB_COMMAND_BYTES];
    lq_kb_version_command(command);
    for (unsigned attempt = 0; attempt < 3 && !kb->version[0]; ++attempt) {
        if (attempt) IOSleep(kRetryMs);
        if (!transfer([](GeniI2c *g) {return geni_i2c_start_write_buffer(g, command, sizeof command);}, sizeof command)) continue;
        IOSleep(2);
        handleFrame();
    }
    IOLog("liuqin keyboard: bridge %s, version \"%s\", i2c failures %d last 0x%x, irq=%u status=%u sda=%u scl=%u ios=0x%x\n",
          native_keyboard_stats[6] ? "answers" : "does not answer", kb->version, native_keyboard_stats[11], native_keyboard_stats[13], level(PinIrq),
          level(PinStatus), level(PinSda), level(PinScl), rd32(kb->se, 0x908));
}

void logCounts() {
    const Keyboard *kb = gKb;
    IOLog("liuqin keyboard: fingers down 0:%u 1:%u 2:%u 3:%u, highest ID %u, most told of %u\n", gFingers.reports[0], gFingers.reports[1],
          gFingers.reports[2], gFingers.reports[3], gFingers.highestId, gFingers.mostTold);
    IOLog("liuqin keyboard: irqs=%u frames=%d keys=%u consumer=%u touchpad=%u mouse=%u vendor=%u hid=%d/%d/%d range x%d-%d y%d-%d "
          "palms=%d i2c failures=%d resets=%u\n", kb->frameIrqs, native_keyboard_stats[6], kb->reports[LqKbKeys], kb->reports[LqKbConsumer],
          kb->reports[LqKbTouchpad], kb->reports[LqKbMouse], kb->reports[LqKbVendor], native_keyboard_hid_stats[0], native_keyboard_hid_stats[1],
          native_keyboard_hid_stats[2], native_keyboard_touch_range[0], native_keyboard_touch_range[1], native_keyboard_touch_range[2],
          native_keyboard_touch_range[3], native_keyboard_stats[16], native_keyboard_stats[11], kb->resets);
}

void serve() {
    Keyboard *kb = gKb;
    uint32_t seen = 0;
    int32_t logged = 0;
    uint64_t logAt = 0;
    for (;;) {
        const uint32_t irqs = __atomic_load_n(&kb->frameIrqs, __ATOMIC_ACQUIRE);
        if (irqs != seen) {
            seen = irqs;
            if (handleFrame()) kb->failures = 0;
            else if (++kb->failures >= kFailuresBeforeReset && kb->resets < kResetsMax) {
                // The vendor driver's recovery: a reset pulse. Bounded, so a bridge that stays silent is left alone.
                kb->failures = 0;
                ++kb->resets;
                IOLog("liuqin keyboard: %u reads in a row failed (last i2c error 0x%x), bridge reset %u\n", kFailuresBeforeReset,
                      native_keyboard_stats[13], kb->resets);
                releaseInputs();
                resetBridge();
            }
            continue;
        }
        // Counters go to the log at most every 30 s, and only when frames came since the last line.
        const bool news = native_keyboard_stats[6] != logged;
        const uint64_t now = nowMs();
        if (news && now >= logAt) {
            logged = native_keyboard_stats[6];
            logAt = now + kLogMs;
            logCounts();
            continue;
        }
        if (news) assert_wait_deadline((event_t)&gFrameWake, THREAD_UNINT, deadlineMs((uint32_t)(logAt - now)));
        else assert_wait((event_t)&gFrameWake, THREAD_UNINT);
        if (__atomic_load_n(&kb->frameIrqs, __ATOMIC_ACQUIRE) != seen) clear_wait(current_thread(), THREAD_AWAKENED);
        else thread_block(THREAD_CONTINUE_NULL);
    }
}

bool bringUp() {
    native_keyboard_stats[0] = 1;
    if (!setupPins()) return false;
    native_keyboard_stats[0] = 2;
    if (!setupRails()) return false;
    powerOn();
    const uint64_t ready = nowMs() + kReadyMs;
    native_keyboard_stats[0] = 3;
    if (!setupClocks() || !setupBus()) return false;
    IOLog("liuqin keyboard: powered, engine 0x%x, sda=%u scl=%u irq=%u folio=%u\n", native_keyboard_stats[2], level(PinSda), level(PinScl),
          level(PinIrq), level(PinFolio) ^ 1u);
    native_keyboard_stats[0] = 4;
    if (!attachEngineIrq()) return false;
    const uint64_t now = nowMs();
    if (now < ready) IOSleep((unsigned)(ready - now));
    native_keyboard_stats[0] = 5;
    askVersion();
    native_keyboard_stats[0] = 6;
    if (!armFrameIrq()) return false;
    native_keyboard_stats[0] = 7;
    return true;
}

void keyboardThread(void *, wait_result_t) {
    thread_set_thread_name(current_thread(), "keyboard");
    if (bringUp()) serve();
    IOLog("liuqin keyboard: failed at stage %d, detail 0x%x\n", native_keyboard_stats[0], native_keyboard_stats[1]);
}
}  // namespace

extern "C" void sheng_keyboard_probe(void) {
    unsigned enabled = 1;
    PE_parse_boot_argn("keyboard", &enabled, sizeof enabled);
    if (!enabled || gKb) return;
    Keyboard *kb = static_cast<Keyboard *>(IOMallocType(Keyboard));
    if (!kb) {fail(8, -12); return;}
    bzero(kb, sizeof *kb);
    kb->busLock = IOSimpleLockAlloc();
    if (!kb->busLock) {IOFreeType(kb, Keyboard); fail(8, -12); return;}
    gKb = kb;
    thread_t thread = nullptr;
    if (kernel_thread_start(keyboardThread, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);
    else fail(8, -12);
}
