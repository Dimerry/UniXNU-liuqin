// SPDX-License-Identifier: BSD-2-Clause-Patent
// SM8550 USB device controller behind Apple's own stack. The DWC3 programming model, endpoints, control transfers and everything
// above them (IOUSBDeviceFamily, AppleUSBDeviceMux, configd's USBDeviceConfiguration, lockdownd) stay the unchanged system parts:
// this class only supplies what an Apple SoC subclass of AppleUSBXDCI supplies, namely the register window, the interrupt, power
// and the PHY. Hardware facts come from mainline Linux: sm8550.dtsi, gcc-sm8550.c, dwc3-qcom.c, phy-snps-eusb2.c.
#include "OriginalUsbXdciABI.h"
#include "OriginalUsbXhciABI.h"
#include "QcomEusb2Phy.h"
#include "LiuqinQmpUsb3.h"
#include "GeniI2c.h"
#include "QcomUcsi.h"
#include "QcomRpmh.h"
#include "AppsSmmuLock.h"
#include "PortRole.h"
#include <IOKit/IOLib.h>
#include <kern/thread.h>
#include <kern/clock.h>
#include <pexpert/pexpert.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOCatalogue.h>
#include <IOKit/IOFilterInterruptEventSource.h>
#include <IOKit/IOTimerEventSource.h>
#include <libkern/c++/OSUnserialize.h>
extern "C" {
int armcpu_spi_attach(uint32_t, bool, void (*)(void *), void *, uint32_t *, uint64_t *);
int armcpu_spi_mask(uint32_t, bool);
bool sm8550_gcc_update32(volatile uint32_t *, uint32_t, uint32_t);
// [0] stage (negative: the step that failed), [1] GSNPSID, [2] GUID-free hardware parameter 0, [3] parameter 3, [4] parameter 7,
// [5] GDSC USB30, [6] GDSC PHY, [7] SMMU slot | bank << 16, [8] repeater status, [9] RPMh rails found, [10] VBUS override state,
// [11] interrupts, [12] powerOn calls, [13] powerOff calls, [14] controllerReset result, [15] DSTS at power on, [16] DCFG after
// reset, [17] GCTL after reset, [18] GUSB2PHYCFG after reset, [19] start result, [20] power state request result, [21] kext load result,
// with usb=2, every 2 s: [22] GSBUSCFG0, [23] GSBUSCFG1, [24] GUCTL1, [25] SMMU global fault, [26] DSTS, [27] DALEPENA,
// [28] GEVNTCOUNT, [29] DEPCMD of EP0 OUT, [30] bypass bank fault status, [31] GEVNTSIZ.
// [32] retimer: chip id | stage << 16, [33] QMP PCS status, [34] orientation GPIO, [35] VBUS changes | last value << 16,
// [44] role applied | wanted << 8 | core << 16, [45] role changes, [46] xHCI load << 16 | start, [47] USBCMD, [48] USBSTS, [49] [50] PORTSC 1 and 2,
// [51] HCSPARAMS1,
// [40] UCSI state | version << 16, [41] UCSI connector status, [42] CCI, [43] changes | errors << 16,
// [36] bit mask of the SuperSpeed link states seen (GDBGLTSSM bits 25:22), [37] GDBGLTSSM, [38] GUSB3PIPECTL, [39] cable test steps.
volatile uint32_t native_usb_stats[54];
// The port manager's data role for Xiaomi's chargers: connections, SET_UOR sent, BUSY read during it, why it was refused (QcomUcsi.h).
volatile uint32_t native_ucsi_role_stats[4];
}
namespace {
// The DWC3 global, device and OTG registers in the window Apple's class addresses: base + 0xc000.
// Xiaomi Pad 6 Pro (liuqin, SM8475): cmd-db 0x80860000, USB apps_smmu SID 0x0, eUSB2 PHY 0x088e3000, NXP repeater 0x4f on i2c5@994000.
constexpr uint64_t kCore = 0x0a600000, kAppleWindow = kCore + 0xc000, kQscratch = kCore + 0xf8800, kGcc = 0x100000,
    kPhy = 0x088e3000, kSmmu = 0x15000000, kRsc = 0x17a20000, kCmdDb = 0x80860000;
constexpr uint32_t kCmdDbSize = 0x20000, kIrq = 133 + 32, kSid = 0x0;
constexpr unsigned kOwnedTcs = 2;   // active TCS 2 (ADSP uses TCS 1)
struct Region {IOMemoryMap *map; volatile uint32_t *va;};
Region gGcc, gScratch, gPhy;
bool gSuperSpeed;            // the core runs on the QMP PHY's clock: the host role with USB 3
void stage(int value) {native_usb_stats[0] = (uint32_t)value;}
bool mapRegion(Region &r, uint64_t pa, uint64_t bytes) {
    IODeviceMemory *d = IODeviceMemory::withRange(pa, bytes);
    r.map = d ? d->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
    OSSafeReleaseNULL(d);
    r.va = r.map ? reinterpret_cast<volatile uint32_t *>(r.map->getVirtualAddress()) : nullptr;
    return r.va != nullptr;
}
void barrier() {__asm__ volatile("dsb sy" ::: "memory");}
bool waitBits(volatile uint32_t *reg, uint32_t mask, uint32_t value, unsigned ms) {
    for (unsigned i = 0; i < ms * 10; ++i) {
        if ((*reg & mask) == value) return true;
        IODelay(100);
    }
    return (*reg & mask) == value;
}
// Votes to the power manager by the names of its command database, one at a time in the TCS this driver owns.
class Rpmh {
    uint8_t *db = nullptr;
    Region dbw = {}, rsc = {};
    QcomRscLayout layout = {};
    AppsSmmuLock guard;     // the one other user of the same TCS (keyboard and microphone rails) takes it too
public:
    Rpmh() {
        db = static_cast<uint8_t *>(IOMallocData(kCmdDbSize));
        if (!db || !mapRegion(dbw, kCmdDb, kCmdDbSize) || !mapRegion(rsc, kRsc, 0x10000)) return;
        for (uint32_t i = 0; i < kCmdDbSize; i += 4) {const uint32_t w = dbw.va[i / 4]; memcpy(db + i, &w, 4);}
        layout = qcom_rsc_layout(rsc.va[0]);
    }
    ~Rpmh() {
        if (dbw.map) dbw.map->release();
        if (rsc.map) rsc.map->release();
        if (db) IOFreeData(db, kCmdDbSize);
    }
    Rpmh(const Rpmh &) = delete;
    Rpmh &operator=(const Rpmh &) = delete;
    bool ready() const {return db && dbw.va && rsc.va;}
    bool find(const char *name, QcomRpmhResource *out) const {return !qcom_cmd_db_find(db, kCmdDbSize, name, out);}
    void send(uint32_t address, uint32_t value) {
        QcomRpmhWrite writes[16];
        const unsigned n = qcom_rpmh_active_request(&layout, kOwnedTcs, &address, &value, 1, writes, 16);
        for (unsigned i = 0; i < n; ++i) rsc.va[(0xd00 + writes[i].offset) / 4] = writes[i].value;
        IOSleep(2);
        const unsigned m = qcom_rpmh_finish(&layout, kOwnedTcs, writes, 16);
        for (unsigned i = 0; i < m; ++i) rsc.va[(0xd00 + writes[i].offset) / 4] = writes[i].value;
    }
    bool rail(const char *name, uint32_t mv) {
        QcomRpmhResource res;
        if (!find(name, &res)) return false;
        send(res.address + 8, 7);
        send(res.address, mv);
        send(res.address + 4, 1);
        return true;
    }
};
// Rails of the eUSB2 PHY, its repeater and the QMP PHY, the reference clock and the path to memory (dwc3-qcom usb-ddr).
bool powerRails() {
    Rpmh rpmh;
    if (!rpmh.ready()) return false;
    static const struct {const char *name; uint32_t mv;} rails[] = {
        {"ldob5", 880}, {"ldoc10", 1200}, {"smpb10", 1800}, {"ldob2", 3075}};
    for (unsigned i = 0; i < sizeof rails / sizeof rails[0]; ++i) {
        if (!rpmh.rail(rails[i].name, rails[i].mv)) return false;
        native_usb_stats[9] = native_usb_stats[9] | (1u << i);
    }
    QcomRpmhResource res;
    if (!rpmh.find("xo.lvl", &res)) return false;
    rpmh.send(res.address, 3);
    // SN2 carries qnm_aggre1_noc on SM8475 when present in cmd-db (optional: best-effort vote).
    if (rpmh.find("SN2", &res)) {
        uint32_t vote = 0x400;
        if (res.level_count >= 3 && (res.levels[0] | (uint32_t)res.levels[1] << 16) && res.levels[2]) {
            const uint64_t unit = res.levels[0] | (uint32_t)res.levels[1] << 16;
            const uint64_t x = (((2500000ull * res.levels[2] + 15) / 16) * 1000 + unit - 1) / unit;
            vote = x < 1 ? 1 : x > 0x3fff ? 0x3fff : (uint32_t)x;
        }
        rpmh.send(res.address, 1u << 30 | 1u << 29 | vote << 14 | vote);
        native_usb_stats[9] = native_usb_stats[9] | 0x80000000u;
    }
    return true;
}
bool gdsc(uint32_t offset, unsigned statIndex) {
    volatile uint32_t *reg = gGcc.va + offset / 4;
    if (!sm8550_gcc_update32(reg, 1u, 1u << 11)) return false;   // SW_COLLAPSE off, RETAIN_FF_ENABLE on
    const bool ok = waitBits(reg, 0x80000000u, 0x80000000u, 100);
    native_usb_stats[statIndex] = *reg;
    return ok;
}
bool branch(uint32_t offset) {
    volatile uint32_t *reg = gGcc.va + offset / 4;
    if (!sm8550_gcc_update32(reg, 0, 1u)) return false;
    return waitBits(reg, 0x80000000u, 0, 100);
}
bool clocksAndResets() {
    // gcc-sm8450.c: USB30_PRIM_BCR 0x49000, QUSB2PHY_PRIM_BCR 0x22000; branches: MASTER, SLEEP, MOCK_UTMI, AGGRE_AXI, CFG_NOC_AXI, CLKREF_EN.
    volatile uint32_t *core = gGcc.va + 0x49000 / 4, *phy = gGcc.va + 0x22000 / 4;
    *core = *core | 1u; barrier(); IODelay(20);
    *core = *core & ~1u; barrier();
    const uint32_t clocks[] = {0x49018u, 0x49020u, 0x49024u, 0x49084u, 0x49088u, 0x9c00cu};
    for (uint32_t off : clocks) if (!branch(off)) return false;
    *phy = *phy | 1u; barrier(); IODelay(150);
    *phy = *phy & ~1u; barrier();
    return true;
}
uint32_t i2cRead(void *ctx, uint32_t reg) {return static_cast<volatile uint32_t *>(ctx)[reg / 4];}
void i2cWrite(void *ctx, uint32_t reg, uint32_t value) {static_cast<volatile uint32_t *>(ctx)[reg / 4] = value; barrier();}
bool i2cFinish(GeniI2c *bus, volatile uint32_t *se) {
    for (unsigned step = 0; step < 3; ++step) {
        for (unsigned i = 0; i < 2500; ++i) {
            const uint32_t status = se[GENI_M_IRQ_STATUS / 4];
            if (status) {
                if (status & GENI_M_TX_WATERMARK) se[GENI_TX_WATERMARK / 4] = 0;
                se[GENI_M_IRQ_CLEAR / 4] = status;
                const int result = geni_i2c_event(bus, status);
                if (result == GeniDone) return true;
                if (result == GeniFailed) return false;
            }
            IODelay(10);
        }
        const int result = geni_i2c_timeout(bus);
        if (result != GeniPending) return false;
    }
    return false;
}
// Xiaomi Pad 6 Pro (liuqin): i2c5@994000 (QUP0 SE5, GPIO 206/207) has the NXP eUSB2 repeater at 0x4f and the FSA4480 that switches the
// connector's side band pins at 0x42. The role thread asks for the one and the DisplayPort worker for the other, so each holds the lock from
// the set-up of the engine to its last transfer.
IOLock *gI2cLock;
IOLock *gQmpLock;    // the combo PHY: the role thread has its USB 3 half, the DisplayPort worker the other
class I2c5 {
    Region engine = {}, tlmm = {};
    GeniI2c bus = {};
    GeniIo io = {};
    bool usable = false;
    bool setUp(uint8_t address) {
        sm8550_gcc_update32(gGcc.va + 0x62008 / 4, 0, (1u << 6) | (1u << 7) | (1u << 15));
        const uint32_t qupClocks[] = {0x27004u, 0x27008u, 0x27610u};
        for (uint32_t off : qupClocks) {
            bool on = false;
            for (unsigned i = 0; i < 100 && !on; ++i) {
                const uint32_t v = gGcc.va[off / 4];
                if (!(v & (1u << 31)) || (v & 2u)) on = true;
                else IOSleep(1);
            }
            if (!on) return false;
        }
        if (!mapRegion(engine, 0x994000, 0x4000) || !mapRegion(tlmm, 0xf100000, 0xd0000)) return false;
        const unsigned pins[] = {206, 207};
        for (unsigned pin : pins) {
            const uint32_t off = pin * 0x1000u, old = tlmm.va[off / 4];
            uint32_t cfg = (old & ~0x3ffu) | 3u | (1u << 2);
            if (old & (1u << 11)) cfg |= 1u << 12;
            tlmm.va[off / 4] = cfg;
        }
        barrier();
        unsigned level = 8;
        for (unsigned i = 0; i < 8 && level == 8; ++i) {
            const uint32_t cfg = gGcc.va[(0x27618 + 0x1c + 4 * i) / 4];
            if (((cfg >> 8) & 7u) == 0 && ((cfg >> 12) & 3u) == 0 && (cfg & 31u) <= 1) level = i;
        }
        volatile uint32_t *se = engine.va;
        if (level == 8 || ((se[GENI_FW_REVISION / 4] >> 8) & 0xffu) != GENI_PROTO_I2C) return false;
        se[0x28 / 4] = se[0x28 / 4] | 0x7fu;
        se[0xe30 / 4] = se[0xe30 / 4] | 0xfu;
        se[0x24 / 4] = 0x7fu;
        se[0x20 / 4] = 1u;
        se[0xe18 / 4] = 0;
        se[0x7c / 4] = level;
        se[GENI_CLK_CFG / 4] = (7u << 4) | 1u;
        se[GENI_SCL_COUNTERS / 4] = (10u << 20) | (12u << 10) | 26u;
        barrier();
        io = {i2cRead, i2cWrite, const_cast<uint32_t *>(se)};
        uint32_t config = 0;
        return geni_i2c_prepare(&bus, &io, address, &config) == 0;
    }
public:
    explicit I2c5(uint8_t address) {
        IOLockLock(gI2cLock);
        usable = setUp(address);
    }
    ~I2c5() {
        if (engine.map) engine.map->release();
        if (tlmm.map) tlmm.map->release();
        IOLockUnlock(gI2cLock);
    }
    I2c5(const I2c5 &) = delete;
    I2c5 &operator=(const I2c5 &) = delete;
    bool ready() const {return usable;}
    bool read(uint8_t reg, uint8_t *value) {
        if (!usable || geni_i2c_start_read(&bus, reg) != 0 || !i2cFinish(&bus, engine.va)) return false;
        *value = bus.data;
        return true;
    }
    bool write(uint8_t reg, uint8_t value) {
        return usable && geni_i2c_start_write(&bus, reg, value) == 0 && i2cFinish(&bus, engine.va);
    }
};
bool repeater(bool init, bool host) {
    I2c5 bus(0x4f);
    if (!bus.ready()) return false;
    if (init) {
        uint8_t rev = 0, id0 = 0;
        const bool answered = bus.read(0x13, &rev) && bus.read(0x14, &id0);
        native_usb_stats[8] = (uint32_t)rev | ((uint32_t)id0 << 8);
        if (!answered) return false;
    }
    // liuqin-mainline.dts param-override-seq / param-override-seq-host for nxp,eusb2-repeater@4f.
    static const uint8_t devSeq[][2] = {{6, 0x40}, {7, 0x00}, {8, 0x63}, {10, 0x03}};
    static const uint8_t hostSeq[][2] = {{6, 0x40}, {7, 0x21}, {8, 0x64}, {10, 0x03}};
    const auto &seq = host ? hostSeq : devSeq;
    for (const auto &w : seq) if (!bus.write(w[0], w[1])) return false;
    return true;
}
void phyInit() {
    for (const auto &w : kQcomEusb2Init) {
        volatile uint32_t *reg = gPhy.va + w.offset / 4;
        *reg = (*reg & ~(uint32_t)w.mask) | w.value;
        barrier();
    }
}
// The repeater's settings differ between the roles, and the PHY starts anew behind it.
bool phyForRole(bool host) {
    const bool ok = repeater(false, host);
    volatile uint32_t *reset = gGcc.va + 0x22000 / 4;
    *reset = *reset | 1u; barrier(); IODelay(150);
    *reset = *reset & ~1u; barrier(); IODelay(100);
    phyInit();
    IOSleep(2);
    return ok;
}
// dwc3_qcom_select_utmi_clk: no PIPE clock until the QMP PHY runs.
void selectUtmiClock() {
    volatile uint32_t *cfg = gScratch.va + 0x8 / 4;
    *cfg = *cfg | 1u << 8; barrier(); IOSleep(1);
    *cfg = *cfg | 1u | 1u << 3; barrier(); IOSleep(1);
    *cfg = *cfg & ~(1u << 8); barrier();
}
void vbusOverride(bool on) {
    volatile uint32_t *ss = gScratch.va + 0x30 / 4, *hs = gScratch.va + 0x10 / 4;
    const uint32_t ssBits = 1u << 24, hsBits = 1u << 20 | 1u << 28;
    if (on) {*ss = *ss | ssBits; *hs = *hs | hsBits;} else {*ss = *ss & ~ssBits; *hs = *hs & ~hsBits;}
    barrier();
    native_usb_stats[10] = *hs;
}
// The way back, for USB 3: the core's pipe side runs on the clock the QMP PHY makes, which has to run.
void selectPipeClock() {
    volatile uint32_t *cfg = gScratch.va + 0x8 / 4;
    *cfg = *cfg | 1u << 8; barrier(); IOSleep(1);
    *cfg = *cfg & ~(1u | 1u << 3); barrier(); IOSleep(1);
    *cfg = *cfg & ~(1u << 8); barrier();
}
Region gSmmu;
// Apple's controller driver does no cache maintenance: Apple's fabric is coherent. Here coherence comes from the SMMU's output
// attributes, as in Linux (dma-coherent, IOMMU_CACHE page tables): a stage 1 context with an identity map of DRAM in 1 GiB blocks,
// Normal write-back inner shareable. The bypass bank keeps device attributes and leaves this master non-coherent. No IOMapper:
// IODMACommand hands the physical address to the core, which the identity map turns back into the same address.
IOBufferMemoryDescriptor *gSmmuTable;
unsigned gSmmuBank, gSmmuPages;
constexpr uint32_t kCbSctlr = 0x0, kCbTcr2 = 0x10, kCbTtbr0 = 0x20, kCbTtbr1 = 0x28, kCbTcr = 0x30, kCbMair0 = 0x38, kCbMair1 = 0x3c, kCbFsr = 0x58,
    kCbTlbiAsid = 0x610, kCbTlbSync = 0x7f0, kCbTlbStatus = 0x7f4;
bool smmuIdentity() {
    if (!mapRegion(gSmmu, kSmmu, 0xd0000)) return false;
    AppsSmmuLock guard;
    if (!guard.ready()) return false;
    const uint32_t idr0 = gSmmu.va[0x20 / 4], idr1 = gSmmu.va[0x24 / 4];
    unsigned groups = idr0 & 255;
    if (groups > 128) groups = 128;
    const unsigned banks = idr1 & 255, pages = 1u << (((idr1 >> 28) & 7) + 1);
    if ((idr1 >> 31) || !groups || banks < 2 || banks > 128 || pages > 128 || (pages + banks) * 4096u > 0xd0000u) return false;
    uint64_t used[2] = {};
    unsigned slot = 0xffffffffu, existingSlot = 0xffffffffu;
    for (unsigned i = 0; i < groups; ++i) {
        const uint32_t smr = gSmmu.va[(0x800 + 4 * i) / 4];
        if (!(smr & 0x80000000u)) {if (slot == 0xffffffffu) slot = i; continue;}
        const uint32_t s2cr = gSmmu.va[(0xc00 + 4 * i) / 4];
        if (((smr ^ kSid) & 0x7fffu & ~((smr >> 16) & 0x7fffu)) == 0) {existingSlot = i;}
        if (((s2cr >> 16) & 3) == 0) used[(s2cr & 127) / 64] |= 1ull << ((s2cr & 127) % 64);
    }
    if (existingSlot != 0xffffffffu) slot = existingSlot;
    if (slot == 0xffffffffu) return false;
    // The last bank is the shared bypass bank. Take the highest bank no stream uses and no firmware left enabled.
    unsigned bank = 0xffffffffu;
    for (unsigned b = banks - 1; b-- > 0;) {
        if ((used[b / 64] >> (b % 64)) & 1) continue;
        if (gSmmu.va[(pages + b) * 1024] & 1u) continue;
        bank = b;
        break;
    }
    if (bank == 0xffffffffu) return false;
    gSmmuTable = IOBufferMemoryDescriptor::withOptions((IOOptionBits)kIODirectionInOut | (IOOptionBits)kIOMemoryPhysicallyContiguous, 4096, 4096);
    if (!gSmmuTable || gSmmuTable->prepare() != kIOReturnSuccess) return false;
    uint64_t *table = static_cast<uint64_t *>(gSmmuTable->getBytesNoCopy());
    bzero(table, 4096);
    // T0SZ 28: 64 GiB, the walk starts at level 1. Blocks: AF, inner shareable, AP unprivileged read/write, attribute 0. Below 2 GiB
    // there is no DRAM, and a stray access should fault.
    for (uint64_t i = 2; i < 64; ++i) table[i] = i << 30 | 1ull << 10 | 3ull << 8 | 1ull << 6 | 1ull;
    for (uintptr_t at = reinterpret_cast<uintptr_t>(table); at < reinterpret_cast<uintptr_t>(table) + 4096; at += 64) __asm__ volatile("dc cvac, %0" :: "r"(at) : "memory");
    barrier();
    const uint64_t tablePa = gSmmuTable->getPhysicalSegment(0, nullptr, 0);
    volatile uint32_t *cb = gSmmu.va + (pages + bank) * 1024;
    gSmmu.va[(0x1800 + 4 * bank) / 4] = 1;                                      // CBA2R: AArch64
    gSmmu.va[(0x1000 + 4 * bank) / 4] = 1u << 16 | 0xfu << 12 | 3u << 8;        // CBAR: stage 1 with stage 2 bypass
    cb[kCbTcr2 / 4] = 2u | 7u << 15;                                            // 40-bit output, upstream sign extension
    cb[kCbTcr / 4] = 28u | 1u << 8 | 1u << 10 | 3u << 12 | 1u << 23;            // walks cacheable inner shareable, 4 KiB, no TTBR1
    cb[kCbTtbr0 / 4] = (uint32_t)tablePa; cb[kCbTtbr0 / 4 + 1] = (uint32_t)(tablePa >> 32);
    cb[kCbTtbr1 / 4] = 0; cb[kCbTtbr1 / 4 + 1] = 0;
    cb[kCbMair0 / 4] = 0xff; cb[kCbMair1 / 4] = 0;                              // attribute 0: Normal write-back
    barrier();
    cb[kCbTlbiAsid / 4] = 0;
    cb[kCbTlbSync / 4] = 0;
    barrier();
    for (unsigned i = 0; i < 1000 && (cb[kCbTlbStatus / 4] & 1u); ++i) IODelay(10);
    cb[kCbFsr / 4] = cb[kCbFsr / 4];
    cb[kCbSctlr / 4] = 1u | 1u << 1 | 1u << 2 | 1u << 5 | 1u << 12;             // M, TRE, AFE, CFRE, ASIDPNE
    barrier();
    gSmmu.va[(0xc00 + 4 * slot) / 4] = bank;                                    // S2CR translate to the bank, then the match
    barrier();
    gSmmu.va[(0x800 + 4 * slot) / 4] = 0x80000000u | kSid;
    barrier();
    native_usb_stats[7] = slot | bank << 16;
    gSmmuBank = bank; gSmmuPages = pages;
    const bool ok = (cb[kCbSctlr / 4] & 1u) && (gSmmu.va[(0xc00 + 4 * slot) / 4] & 255) == bank &&
                    gSmmu.va[(0x800 + 4 * slot) / 4] == (0x80000000u | kSid);
    if (!ok) IOLog("qcom-dwc3: SMMU context readback %x %x %x\n", cb[kCbSctlr / 4], gSmmu.va[(0xc00 + 4 * slot) / 4], gSmmu.va[(0x800 + 4 * slot) / 4]);
    return ok;
}
}  // namespace

// A controller's provider: a register window and the core interrupt, in the IOService terms IOFilterInterruptEventSource uses. Device and
// host have a nub each and share the one line: it goes to the nub of the role the core is in.
class QcomDwc3Nub;
static QcomDwc3Nub *volatile gActiveNub;
static bool gLineAttached;
class QcomDwc3Nub : public IOService {
    OSDeclareDefaultStructors(QcomDwc3Nub)
    IOInterruptAction action = nullptr;
    OSObject *target = nullptr;
    void *refcon = nullptr;
    bool enabled = false;
    static void primary(void *) {
        __atomic_fetch_add(&delivering, 1u, __ATOMIC_SEQ_CST);
        QcomDwc3Nub *self = gActiveNub;
        native_usb_stats[11] = native_usb_stats[11] + 1;
        const IOInterruptAction handler = self ? __atomic_load_n(&self->action, __ATOMIC_SEQ_CST) : nullptr;
        if (handler) handler(self->target, self->refcon, self, 0);
        else armcpu_spi_mask(kIrq, true);   // nobody would take the level line down
        __atomic_fetch_sub(&delivering, 1u, __ATOMIC_SEQ_CST);
    }
    static unsigned delivering;
    void unmask() {if (gActiveNub == this) armcpu_spi_mask(kIrq, !enabled);}
public:
    static void route(QcomDwc3Nub *nub) {
        armcpu_spi_mask(kIrq, true);
        gActiveNub = nub;
        __asm__ volatile("dmb ish" ::: "memory");
        if (nub) nub->unmask();
    }
    IOReturn getInterruptType(int source, int *type) override {
        if (source != 0 || !type) return kIOReturnNoInterrupt;
        *type = kIOInterruptTypeLevel;
        return kIOReturnSuccess;
    }
    IOReturn registerInterrupt(int source, OSObject *owner, IOInterruptAction handler, void *context) override {
        if (source != 0 || !handler) return kIOReturnNoInterrupt;
        if (action) return kIOReturnNoResources;
        target = owner; refcon = context; enabled = false;
        __atomic_store_n(&action, handler, __ATOMIC_SEQ_CST);
        if (!gLineAttached) {
            if (armcpu_spi_attach(kIrq, false, primary, nullptr, nullptr, nullptr) != kIOReturnSuccess) {action = nullptr; return kIOReturnNoResources;}
            gLineAttached = true;
        }
        unmask();
        return kIOReturnSuccess;
    }
    IOReturn unregisterInterrupt(int source) override {
        if (source != 0) return kIOReturnNoInterrupt;
        enabled = false;
        unmask();
        __atomic_store_n(&action, (IOInterruptAction)nullptr, __ATOMIC_SEQ_CST);
        // The owner goes away after this: a handler still running on another CPU has it.
        for (unsigned i = 0; i < 10000 && __atomic_load_n(&delivering, __ATOMIC_SEQ_CST); ++i) IODelay(10);
        target = nullptr; refcon = nullptr;
        return kIOReturnSuccess;
    }
    IOReturn enableInterrupt(int source) override {
        if (source != 0) return kIOReturnNoInterrupt;
        enabled = true;
        unmask();
        return kIOReturnSuccess;
    }
    IOReturn disableInterrupt(int source) override {
        if (source != 0) return kIOReturnNoInterrupt;
        enabled = false;
        unmask();
        return kIOReturnSuccess;
    }
};
OSDefineMetaClassAndStructors(QcomDwc3Nub, IOService)
unsigned QcomDwc3Nub::delivering;

// Whether the device stack may have the core: false while the core is in the host role or going there.
static volatile bool gDeviceStackAllowed = true;
class QcomDwc3Xdci : public AppleUSBXDCI {
    OSDeclareDefaultStructors(QcomDwc3Xdci)
    uint32_t read(uint32_t offset) {return (*reinterpret_cast<volatile uint32_t **>(reinterpret_cast<uint8_t *>(this) + 0x450))[offset / 4];}
    void write(uint32_t offset, uint32_t value) {(*reinterpret_cast<volatile uint32_t **>(reinterpret_cast<uint8_t *>(this) + 0x450))[offset / 4] = value; barrier();}
public:
    bool start(IOService *provider) override {
        uint8_t *self = reinterpret_cast<uint8_t *>(this);
        IOMemoryMap *map = provider->mapDeviceMemoryWithIndex(0, kIOMapInhibitCache);
        if (!map) return false;
        *reinterpret_cast<IOMemoryMap **>(self + 0x448) = map;
        *reinterpret_cast<uint64_t *>(self + 0x450) = map->getVirtualAddress();
        return AppleUSBXDCI::start(provider);
    }
    // True keeps the family's already selected configuration list (IOUSBDeviceController builds it when this is false): Apple's SoC
    // classes answer from their IOPort transport object, and this class has none. The USB 3 descriptors follow the speed instead.
    bool XDCI_KEEP_CONFIGURATIONS() override {return false;}
    bool XDCI_TRANSPORT_ACTIVE() override {return true;}
    // The power the family asks for at each change, including when configd's description starts the stack: off while the host role has the core.
    uint32_t XDCI_DESIRED_POWER() override {return gDeviceStackAllowed ? AppleUSBXDCI::XDCI_DESIRED_POWER() : 0;}
    IOReturn XDCI_POWER_ON() override {
        native_usb_stats[12] = native_usb_stats[12] + 1;
        vbusOverride(true);
        native_usb_stats[15] = read(0x70c);
        return kIOReturnSuccess;
    }
    IOReturn XDCI_POWER_OFF() override {
        native_usb_stats[13] = native_usb_stats[13] + 1;
        vbusOverride(false);
        return kIOReturnSuccess;
    }
    // One event buffer and interrupter; the Linux driver has one as well. The scale and the periodic count are read in the reset.
    void XDCI_PARAMETERS() override {
        uint32_t *fields = reinterpret_cast<uint32_t *>(reinterpret_cast<uint8_t *>(this) + 0x2628);
        fields[0] = 1; fields[1] = 0; fields[2] = 4; fields[3] = 4;
    }
    IOReturn XDCI_CONTROLLER_RESET() override {
        const IOReturn result = AppleUSBXDCI::XDCI_CONTROLLER_RESET();
        native_usb_stats[14] = (uint32_t)result;
        if (result != kIOReturnSuccess) return result;
        uint32_t *fields = reinterpret_cast<uint32_t *>(reinterpret_cast<uint8_t *>(this) + 0x2628);
        // dwc3_core_setup_global_control keeps the power down scale the hardware resets to when there is no suspend clock.
        const uint32_t gctl = read(0x110);
        fields[1] = gctl >> 19;
        write(0x110, (gctl & ~(3u << 12)) | 2u << 12);
        // dwc3_gadget_setup_nump: RAM2 bytes less 24 for the event overhead and 16 per setup, in 1 KiB packets, at most 16.
        const uint32_t hw0 = read(0x140), hw6 = read(0x158), hw7 = read(0x15c);
        const uint32_t mdwidth = ((hw0 >> 8) & 0xffu) | ((hw6 >> 8) & 3u) << 8;
        const uint32_t ram2 = hw7 >> 16;
        uint32_t nump = ram2 * mdwidth / 8 > 40 ? (ram2 * mdwidth / 8 - 40) / 1024 : 1;
        fields[2] = nump > 16 ? 16 : nump ? nump : 1;
        native_usb_stats[2] = hw0; native_usb_stats[3] = read(0x14c); native_usb_stats[4] = hw7;
        // snps,dis_u2_susphy_quirk, snps,dis_enblslpm_quirk: this board never suspends the eUSB2 PHY clock from the core.
        write(0x200, read(0x200) & ~(1u << 6 | 1u << 8));
        write(0x2c0, read(0x2c0) & ~(1u << 17));
        if (!gSuperSpeed) write(0x700, read(0x700) & ~7u);   // High speed
        native_usb_stats[16] = read(0x700); native_usb_stats[17] = read(0x110); native_usb_stats[18] = read(0x200);
        return result;
    }
    // Bandwidth accounting of Apple's fabric: nothing to vote for on this SoC, the SN2 vote covers the peak.
    // The family's power states: 4 starts the bus (the cable-connected path of Apple's SoC classes), 0 takes it off.
    IOReturn cable(bool connected) {return changePowerStateTo(connected ? 4 : 0);}
    uint32_t XDCI_PERIODIC_USAGE() override {return *reinterpret_cast<uint32_t *>(reinterpret_cast<uint8_t *>(this) + 0x58c) != 0;}
    void XDCI_PERIODIC_SET(uint32_t) override {}
};
OSDefineMetaClassAndStructors(QcomDwc3Xdci, AppleUSBXDCI)

Region gGlobals, gXhciRegs, gLinkRegs;
constexpr uint32_t kXhciBytes = 0x8000;   // DWC3_XHCI_REGS_END: the host registers below the global ones
static bool gHostRunning;                 // the core is in the host role and Apple's driver has it
static uint64_t gDoorbellAt;
// What the host role did, for kern.unixnu_usb_diag; each is written by one thread.
static struct {
    uint32_t polls, fastPolls, progress, doorbells, iman, starts, failed, stuck, cnrMs, curmod, powerWaitMs, repeaterErrors;
    uint32_t devices[8], deviceCount, fastest;
} gHostStats;

// Host mode: Apple's xHCI driver as it is on a PCI controller, with what Linux's dwc3 host glue requires of the core.
//
// This SoC wires interrupter 0 alone. Apple's driver sends the completions of control, bulk and interrupt transfers to interrupter 1 and
// up, isochronous ones to 2, and nobody would ever tell it of them. As in UniXNU/QcomDwc3 (6e01157, huanmeng), a timer on the
// controller's work loop looks at their event rings: every 100 us for 20 ms after a doorbell or an event, otherwise every 4 ms.
class QcomDwc3Xhci : public AppleUSBXHCI {
    OSDeclareDefaultStructors(QcomDwc3Xhci)
    IOTimerEventSource *rings = nullptr;
    IOFilterInterruptEventSource *isochronous = nullptr;   // no provider: Apple's isochronous filter signals it when requests are done
    uint64_t movedAt = 0, busyFor = 0;
    enum {kRings = 8};

    static bool isochronousFilter(OSObject *, IOFilterInterruptEventSource *) {return false;}
    static void isochronousDone(OSObject *owner, IOInterruptEventSource *source, int count) {
        QcomDwc3Xhci *host = OSDynamicCast(QcomDwc3Xhci, owner);
        if (host && host->serviced()) host->AppleUSBXHCI::isochronousInterrupt(source, count);
    }
    static void look(OSObject *owner, IOTimerEventSource *timer) {
        QcomDwc3Xhci *host = OSDynamicCast(QcomDwc3Xhci, owner);
        // Also while it terminates: the devices below are waiting for their last transfers then. stop() ends this.
        if (!host || !host->rings) return;
        ++gHostStats.polls;
        const bool moved = host->serviced() && host->service();
        const uint64_t now = mach_absolute_time(), rung = __atomic_load_n(&gDoorbellAt, __ATOMIC_RELAXED);
        if (moved) {host->movedAt = now; ++gHostStats.progress;}
        const uint64_t last = rung > host->movedAt ? rung : host->movedAt;
        if (now < last + host->busyFor) {++gHostStats.fastPolls; timer->setTimeoutUS(100);}
        else timer->setTimeoutMS(4);
    }
    bool serviced() {return __atomic_load_n(&gHostRunning, __ATOMIC_ACQUIRE) && gXhciRegs.va && getPowerState() == 3;}
    // Whether any ring but the primary's moved.
    bool service() {
        const volatile uint32_t *regs = gXhciRegs.va;
        const uint32_t runtime = regs[0x18 / 4] & ~31u;
        unsigned count = (regs[1] >> 8) & 0x7ffu;
        if (count > kRings) count = kRings;
        if (count < 2 || runtime < 0x20 || runtime > kXhciBytes - 0x20 * (kRings + 1)) return false;
        const auto ring = [&](unsigned i) {return regs + (runtime + 0x20 + 0x20 * i) / 4;};   // IMAN, IMOD, ERSTSZ, -, ERSTBA, ERDP
        if (!(ring(1)[2] & 0xffffu)) return false;                                             // not set up yet
        uint32_t before[kRings];
        for (unsigned i = 1; i < count; ++i) before[i] = ring(i)[6] & ~15u;
        gHostStats.iman = ring(1)[0];
        AppleUSBXHCI::ioInterrupt(nullptr, 0);   // without a source: every ring but 0 and 2, each until it is empty
        if (count > 2 && (ring(2)[2] & 0xffffu)) (void)AppleUSBXHCI::isochronousFilterInterrupt(isochronous);
        bool moved = false;
        for (unsigned i = 1; i < count; ++i) moved |= (ring(i)[6] & ~15u) != before[i];
        return moved;
    }
    void stopLooking() {
        if (rings) {
            rings->disable();
            rings->cancelTimeout();
            if (IOWorkLoop *loop = rings->getWorkLoop()) loop->removeEventSource(rings);
            OSSafeReleaseNULL(rings);
        }
        if (isochronous) {
            isochronous->disable();
            if (IOWorkLoop *loop = isochronous->getWorkLoop()) loop->removeEventSource(isochronous);
            OSSafeReleaseNULL(isochronous);
        }
    }
public:
    bool start(IOService *provider) override {
        if (!AppleUSBXHCI::start(provider)) return false;
        nanoseconds_to_absolutetime(20000000ull, &busyFor);
        movedAt = mach_absolute_time();
        IOWorkLoop *loop = getWorkLoop();
        isochronous = IOFilterInterruptEventSource::filterInterruptEventSource(this, isochronousDone, isochronousFilter, nullptr, 2);
        IOTimerEventSource *timer = IOTimerEventSource::timerEventSource(this, look);
        const bool ok = loop && isochronous && timer && loop->addEventSource(isochronous) == kIOReturnSuccess &&
                        loop->addEventSource(timer) == kIOReturnSuccess;
        rings = timer;
        if (!ok) {
            stopLooking();
            AppleUSBXHCI::stop(provider);
            return false;
        }
        isochronous->enable();
        timer->setTimeoutMS(1);
        return true;
    }
    void stop(IOService *provider) override {
        stopLooking();
        AppleUSBXHCI::stop(provider);
    }
    IOReturn ringDoorbell(uint32_t slot, uint32_t target) override {
        __asm__ volatile("dmb oshst" ::: "memory");   // the ring in memory before the register, for this master too
        const IOReturn result = AppleUSBXHCI::ringDoorbell(slot, target);
        if (slot && result == kIOReturnSuccess) {
            __atomic_store_n(&gDoorbellAt, mach_absolute_time(), __ATOMIC_RELAXED);
            __atomic_fetch_add(&gHostStats.doorbells, 1u, __ATOMIC_RELAXED);
        }
        return result;
    }
    // Once the ports exist the family leaves the controller's power to them, and an idle port lets it fall to off: a halted controller reports
    // no attach, and what wakes it on Apple's hardware is the Type-C transport's cable report, which this class does not have. The role follows
    // the port manager, so this controller exists only with a peripheral on the cable: kPowerStateOn for as long as it exists.
    uint32_t XHCI_DESIRED_POWER() override {return 3;}
    // The controller's saved state does not survive a system sleep (its event ring comes back with half an address): off, once, when there is
    // power again, and it starts afresh, as AppleUSBXHCIPCI does with a controller that cannot sleep. From Sm8750XhciHost in
    // yzddmr6/onepluspad-2pro-macos (Leo Zhang).
    unsigned long maxCapabilityForDomainState(IOPMPowerFlags domain) override {
        if ((domain & kIOPMPowerOn) && getPowerState() == 1) return 0;
        return AppleUSBXHCI::maxCapabilityForDomainState(domain);
    }
    // write-64-hi-lo-quirk: a 64-bit register is two 32-bit accesses, the high half written first.
    uint64_t XHCI_READ64(void *base, uint32_t offset) override {
        volatile uint32_t *at = reinterpret_cast<volatile uint32_t *>(static_cast<uint8_t *>(base) + offset);
        const uint64_t low = at[0];
        return low | (uint64_t)at[1] << 32;
    }
    void XHCI_WRITE64(void *base, uint32_t offset, uint64_t value) override {
        volatile uint32_t *at = reinterpret_cast<volatile uint32_t *>(static_cast<uint8_t *>(base) + offset);
        at[1] = (uint32_t)(value >> 32);
        barrier();
        at[0] = (uint32_t)value;
        barrier();
    }
};
OSDefineMetaClassAndStructors(QcomDwc3Xhci, AppleUSBXHCI)

namespace {
bool gBroughtUp;    // the register windows, the rails and the I2C lock are there for the DisplayPort side too
bool bringUp() {
    stage(1);
    if (!mapRegion(gGcc, kGcc, 0x1f0000) || !mapRegion(gPhy, kPhy, 0x1000) ||
        !mapRegion(gScratch, kQscratch & ~0xfffull, 0x1000)) {stage(-1); return false;}
    gScratch.va += (kQscratch & 0xfff) / 4;
    stage(2);
    if (!powerRails()) {stage(-2); return false;}
    stage(3);
    if (!gdsc(0x49004, 5)) {stage(-3); return false;}
    stage(4);
    if (!clocksAndResets()) {stage(-4); return false;}
    stage(5);
    if (!smmuIdentity()) {stage(-5); return false;}
    stage(6);
    gI2cLock = IOLockAlloc();
    gQmpLock = IOLockAlloc();
    if (!gI2cLock || !gQmpLock) {stage(-6); return false;}
    if (!repeater(true, false)) {stage(-6); return false;}
    stage(7);
    phyInit();
    IOSleep(2);
    selectUtmiClock();   // USB 3 comes with the host role and a cable that has the pairs for it
    stage(8);
    Region window = {};
    if (!mapRegion(window, kAppleWindow, 0x1000)) {stage(-8); return false;}
    const uint32_t id = window.va[0x120 / 4];
    native_usb_stats[1] = id;
    window.map->release();
    if ((id & 0xffff0000u) != 0x55330000u && (id & 0xffff0000u) != 0x33310000u && (id & 0xffff0000u) != 0x33320000u) {stage(-9); return false;}
    stage(9);
    __atomic_store_n(&gBroughtUp, true, __ATOMIC_RELEASE);
    return true;
}
}  // namespace
QcomDwc3Xdci *gController;
int gVbusOn = -1, gVbusApplied = -1;
QcomUcsi gUcsi;
// One role at a time, changed on one thread: the system's start and stop paths block, and the battery work loop reports the cable.
IOLock *gRoleLock;
QcomPortRoles gRoles;       // under gRoleLock
int gCoreRole = kRoleDevice;
bool gForceHost;
QcomDwc3Nub *gDeviceNub, *gHostNub;
QcomDwc3Xhci *gHost;
// A port of the board's own in the device role, in place of Apple's stack (usb=4): how it gives the controller up and takes it back.
struct OwnPort {int (*pause)(void), (*resume)(void); bool paused;} gOwnPort;
uint64_t nowMs() {
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return ns / 1000000;
}
void wantRole(int role) {
    if (!gRoleLock) return;
    IOLockLock(gRoleLock);
    gRoles.want(role, nowMs());
    IOLockWakeup(gRoleLock, &gRoles, false);
    IOLockUnlock(gRoleLock);
}
// What is known now: the port manager when it answered, which tells a USB host from a charger and a peripheral; the charger firmware's
// online value until then, or if UCSI does not come up.
void cableChanged() {
    const QcomPortCable cable = {gVbusOn > 0, gUcsi.status_valid != 0, gUcsi.status};
    wantRole(gForceHost ? kRoleHost : qcom_port_role(cable));
}
void forceHostThread(void *seconds, wait_result_t) {
    IOSleep((uint32_t)reinterpret_cast<uintptr_t>(seconds) * 1000);
    gForceHost = true;
    cableChanged();
    // usb-back=<seconds in the host role>: then what the cable says, for an unattended run of the way back.
    unsigned back = 0;
    if (PE_parse_boot_argn("usb-back", &back, sizeof back) && back) {
        IOSleep(back * 1000);
        gForceHost = false;
        cableChanged();
    }
    thread_terminate(current_thread());
}
QcomFastPairs gPairs;       // under gRoleLock
struct {uint32_t starts, failed, restarts, status, masterBefore, ports2[2], ports3[2], link[2]; int error;} gPairStats;   // [1]: the plug turned
// The display side needs the pairs USB 3 has, or has them now.
void claimPairs(bool claimed) {
    if (!gRoleLock) return;
    IOLockLock(gRoleLock);
    if (gPairs.claimed != claimed) {
        gPairs.claimed = claimed;
        IOLockWakeup(gRoleLock, &gRoles, false);
    }
    IOLockUnlock(gRoleLock);
}
static bool dpAllowed() {
    for (unsigned i = 0; i < 100 && !__atomic_load_n(&gBroughtUp, __ATOMIC_ACQUIRE); ++i) IOSleep(100);
    return __atomic_load_n(&gBroughtUp, __ATOMIC_ACQUIRE);
}
// The combo PHY's own rail (qmpphy vdda-phy, L1B; vdda-pll L10C is on for USB) and the display subsystem's voltage level: the boot loader's
// vote is for its own picture only, and the link and pixel clocks need nominal at the highest rate (dp_opp_table, HBR3). Asked for once
// and kept: taking the level back would take the boot loader's vote with it.
extern "C" int qcom_dp_phy_power(void) {
    static bool voted;
    if (voted) return 0;
    if (!dpAllowed()) return -19;
    Rpmh rpmh;
    QcomRpmhResource level;
    uint32_t index = 0;
    if (!rpmh.ready() || !rpmh.find("mmcx.lvl", &level) || qcom_rpmh_level_index(&level, 256, &index) || !rpmh.rail("ldob1", 912)) return -5;
    rpmh.send(level.address, index);
    voted = true;
    IOLog("qcom-dwc3: DisplayPort rail on, display level %u of %u\n", index, level.level_count);
    return 0;
}
// The combo PHY has one reset and one pair of lane settings for its two halves. Whoever comes first brings the common part up; the second
// joins if the settings agree, and the last one to go puts it back in reset. All under gQmpLock.
static struct {Region phy; bool on, four, turned, dp, usb;} gQmp;
static void qmpSet(uint32_t off, uint32_t clear, uint32_t bits) {
    gQmp.phy.va[off / 4] = (gQmp.phy.va[off / 4] & ~clear) | bits;
    barrier();
}
static void qmpReset(bool held) {
    volatile uint32_t *const both = gGcc.va + 0x60008 / 4, *const usb3 = gGcc.va + 0x60000 / 4;
    if (held) {*both = *both | 1u; *usb3 = *usb3 | 1u;} else {*both = *both & ~1u; *usb3 = *usb3 & ~1u;}
    barrier(); IODelay(150);
}
// phy-qcom-qmp-combo.c qmp_combo_com_init and com_exit as yzddmr6/linux-sm8450-liuqin has them, down to the reset override that leaves both
// halves out of reset (the stock driver's 0x0a). Off, the PHY is held in reset with its 19.2 MHz clock on, so its registers stay safe to touch.
static int qmpCommon(bool fourLane, bool reverse) {
    if (!gQmp.phy.va && !mapRegion(gQmp.phy, 0x088e8000, 0x3000)) return -12;
    gQmp.on = false;
    qmpReset(true);
    qmpReset(false);
    volatile uint32_t *const rcg = gGcc.va + 0x4906c / 4;       // GCC_USB3_PRIM_PHY_AUX_CLK_SRC: the crystal, not divided
    rcg[1] = 0; barrier();
    rcg[0] = rcg[0] | 1u; barrier();
    if (!waitBits(rcg, 1u, 0, 10)) return -110;
    const uint32_t clocks[] = {0x9c010u, 0x4905cu, 0x49060u};   // USB3_0_CLKREF_EN, PHY_AUX, PHY_COM_AUX
    for (uint32_t off : clocks) if (!branch(off)) return -110;
    qmpSet(0x08, 0, 1u);                                   // DP_COM_POWER_DOWN_CTRL: powered
    qmpSet(0x1c, 0, 0xfu);                                 // RESET_OVRD_CTRL: both halves in reset by software
    qmpSet(0x10, ~0u, 1u << 1 | (reverse ? 1u : 0u));      // TYPEC_CTRL: the way the plug is in, from software
    qmpSet(0x00, ~0u, fourLane ? 2u : 3u);                 // PHY_MODE_CTRL: DisplayPort alone, or with USB 3
    qmpSet(0x1c, 0xfu, 0xau);                              // RESET_OVRD_CTRL: out of reset by software
    qmpSet(0x0c, 3u, 0);                                   // SWI_CTRL
    qmpSet(0x04, 1u, 0);                                   // SW_RESET
    qmpSet(kQmpPowerDown, 0, 1u);                          // USB 3 PCS POWER_DOWN_CONTROL, which the init of the two halves shares
    gQmp.on = true; gQmp.four = fourLane; gQmp.turned = reverse;
    return 0;
}
extern "C" int qcom_qmp_set_dp_mode(bool active, bool fourLane, bool reverse) {
    if (!dpAllowed()) return -19;
    IOLockLock(gQmpLock);
    if (active && gQmp.usb && (fourLane || reverse != gQmp.turned)) {
        // USB 3 is on pairs the display needs: the role thread starts the host role again without it. Longer than the host driver's stop.
        IOLockUnlock(gQmpLock);
        claimPairs(true);
        for (unsigned i = 0; i < 800 && __atomic_load_n(&gQmp.usb, __ATOMIC_ACQUIRE); ++i) IOSleep(10);
        IOLockLock(gQmpLock);
    }
    int result = 0;
    if (!active) {
        gQmp.dp = false;
        if (!gQmp.usb) {qmpReset(true); gQmp.on = false;}
    } else if (gQmp.on && gQmp.four == fourLane && gQmp.turned == reverse) gQmp.dp = true;
    else if (gQmp.usb) result = -16;
    else {
        result = qmpCommon(fourLane, reverse);
        gQmp.dp = !result;
    }
    IOLockUnlock(gQmpLock);
    claimPairs(false);
    return result;
}
// qmp_combo_usb_power_on, on the common part above.
static int superSpeedStart(bool reverse) {
    static bool rail;
    if (!rail) {
        Rpmh rpmh;
        if (!rpmh.ready() || !rpmh.rail("ldob1", 912)) return -5;
        rail = true;
    }
    // GCC_USB30_PRIM_MASTER_CLK_SRC at 200 MHz from GPLL0, as Linux assigns it: what the boot loader left may be enough for USB 2 only.
    volatile uint32_t *const master = gGcc.va + 0x49028 / 4, *const vote = gGcc.va + 0x62018 / 4;
    sm8550_gcc_update32(vote, 0, 1u);
    gPairStats.masterBefore = master[1];
    master[1] = (master[1] & 1u << 20) | 1u << 8 | 5u; barrier();
    master[0] = master[0] | 1u; barrier();
    if (!waitBits(master, 1u, 0, 10)) return -110;
    IOLockLock(gQmpLock);
    int result = 0;
    if (!gQmp.on) result = qmpCommon(false, reverse);
    else if (gQmp.four || gQmp.turned != reverse) result = -16;
    if (!result) {
        gGcc.va[0x49068 / 4] = gGcc.va[0x49068 / 4] & ~3u; barrier();             // PHY_PIPE_CLK_SRC: the PHY
        sm8550_gcc_update32(gGcc.va + 0x49064 / 4, 0, 1u);                        // PHY_PIPE_CLK, which runs once the PHY does
        qmpSet(kQmpPowerDown, 0, 1u);
        for (const auto &w : kLiuqinQmpUsb3Init) {gQmp.phy.va[w.offset / 4] = w.value; barrier();}
        IODelay(20);
        qmpSet(kQmpReset, 1u, 0);
        qmpSet(kQmpStart, 0, 3u);
        if (!waitBits(gQmp.phy.va + kQmpStatus / 4, 1u << 6, 0, 20)) result = -110;
        gPairStats.status = gQmp.phy.va[kQmpStatus / 4];
        __atomic_store_n(&gQmp.usb, true, __ATOMIC_RELEASE);
    }
    IOLockUnlock(gQmpLock);
    return result;
}
// The core must not run on the PHY's clock any more.
static void superSpeedStop() {
    IOLockLock(gQmpLock);
    if (gQmp.usb) {
        qmpSet(kQmpReset, 0, 1u);
        qmpSet(kQmpStart, 3u, 0);
        gGcc.va[0x49068 / 4] = (gGcc.va[0x49068 / 4] & ~3u) | 2u; barrier();      // the crystal, while there is no PHY behind the branch
        if (!gQmp.dp) {qmpReset(true); gQmp.on = false;}
        __atomic_store_n(&gQmp.usb, false, __ATOMIC_RELEASE);
    }
    IOLockUnlock(gQmpLock);
}
// A removed PCI controller's path: the family stops its devices and the controller, with interrupts still delivered, because it takes the
// devices down with commands. It gets a few seconds; a driver that hangs must not keep the port.
uint32_t gHostGone = 1;
constexpr unsigned kHostStopMs = 5000;
void terminateHost(void *argument, wait_result_t) {
    QcomDwc3Nub *nub = static_cast<QcomDwc3Nub *>(argument);
    nub->terminate(kIOServiceSynchronous);
    nub->PMstop();
    nub->release();
    __atomic_store_n(&gHostGone, 1u, __ATOMIC_RELEASE);
    thread_terminate(current_thread());
}
// The controller forgets the rings, whose memory goes away, before the core leaves the host role.
void haltHost() {
    __atomic_store_n(&gHostRunning, false, __ATOMIC_RELEASE);
    QcomDwc3Nub::route(nullptr);
    volatile uint32_t *op = gXhciRegs.va + (gXhciRegs.va[0] & 0xffu) / 4;
    op[0] = op[0] & ~(1u | 1u << 2);
    barrier();
    const bool halted = waitBits(op + 1, 1u, 1u, 100);
    op[0] = 1u << 1;
    barrier();
    IODelay(1000);
    if (!halted || !waitBits(op, 1u << 1, 0, 100)) IOLog("[usb host] the controller did not halt: command %x status %x\n", op[0], op[1]);
}
void leaveHost() {
    if (!gHostNub) return;
    QcomDwc3Nub *nub = gHostNub;
    gHostNub = nullptr; gHost = nullptr;
    __atomic_store_n(&gHostGone, 0u, __ATOMIC_RELEASE);
    thread_t thread = nullptr;
    unsigned waited = 0;
    if (kernel_thread_start(terminateHost, nub, &thread) == KERN_SUCCESS) {
        thread_deallocate(thread);
        for (; waited < kHostStopMs && !__atomic_load_n(&gHostGone, __ATOMIC_ACQUIRE); waited += 10) IOSleep(10);
    }
    const bool gone = __atomic_load_n(&gHostGone, __ATOMIC_ACQUIRE);
    if (!gone) ++gHostStats.stuck;
    IOLog("[usb host] Apple's driver %s after %u ms\n", gone ? "stopped" : "did not stop", waited);
    haltHost();
    if (gSuperSpeed) {
        selectUtmiClock();
        gSuperSpeed = false;
        superSpeedStop();
    }
}
void leaveRole(int role) {
    if (role == kRoleHost) leaveHost();
    else if (role == kRoleDevice && gController) {
        IOService::getResourceService()->removeProperty("AppleUSBCableType");
        // The family stops the bus through XDCI_POWER_OFF; with no description from configd yet the bus was never on and it does not come.
        const uint32_t before = native_usb_stats[13];
        native_usb_stats[20] = (uint32_t)gController->cable(false);
        for (unsigned i = 0; i < 200 && native_usb_stats[13] == before; ++i) IOSleep(10);
    }
}
// What the host role changes in the core's global registers: settings of Apple's xHCI driver on this controller as UniXNU/QcomDwc3 has them
// by default (applyDwc3HostQuirks, mask 0x0e). Clock gating off; the L1 threshold, no park mode, and Linux's inter-packet gap for a
// DWC_usb31 of 1.70a and later; sparse control transfers. usb-host-quirks=<mask> leaves out what is not in it (1, 2, 4).
struct GlobalWord {uint32_t offset, bits, field; bool saved; uint32_t before;};
GlobalWord gHostWords[] = {{0x110, 1u, 0, false, 0}, {0x11c, 1u << 8 | 1u << 16 | 1u << 17, 0, false, 0}, {0x12c, 1u << 17, 0, false, 0}};
void hostWords(bool host) {
    unsigned mask = 7;
    PE_parse_boot_argn("usb-host-quirks", &mask, sizeof mask);
    const uint32_t release = gGlobals.va[0x1a0 / 4];
    if ((gGlobals.va[0x120 / 4] >> 16) == 0x3331u && release >= 0x3137302au && release != 0xffffffffu) {
        gHostWords[1].field = 7u << 21; gHostWords[1].bits |= 1u << 21;
    }
    for (unsigned i = 0; i < sizeof gHostWords / sizeof gHostWords[0]; ++i) {
        GlobalWord &w = gHostWords[i];
        volatile uint32_t *at = gGlobals.va + w.offset / 4;
        const uint32_t all = w.bits | w.field;
        if (host && (mask >> i & 1u)) {
            if (!w.saved) w.before = *at & all;   // the host role may start again
            w.saved = true;
            *at = (*at & ~w.field) | w.bits;
        } else if (!host && w.saved) {
            *at = (*at & ~all) | w.before; w.saved = false;
        }
        barrier();
    }
}
// usb3=0: USB 2 only. 2: as fast as both ends can; without it 5 Gbit/s, what Xiaomi gives for this port (USB 3.2 Gen 1).
unsigned usb3Level() {
    unsigned level = 1;
    PE_parse_boot_argn("usb3", &level, sizeof level);
    return level;
}
// Whether the partner answers on the SuperSpeed port, with the core freshly in the host role and nobody else on it. The plug the wrong way
// round shows no receiver there. A device that gave up on USB 3 before the PHY ran tries it again after a reset on the USB 2 pair (USB 3.2,
// 7.5.4). The controller has to run for its ports, so it gets an event ring of its own for the while, and a reset after it.
bool partnerLinks(unsigned way) {
    volatile uint32_t *const cap = gXhciRegs.va, *const op = cap + (cap[0] & 0xffu) / 4, *const usb2 = op + 0x400 / 4, *const usb3 = op + 0x410 / 4;
    const uint32_t runtime = cap[0x18 / 4] & ~31u, sizes = cap[0x08 / 4], pads = (sizes >> 27 & 31u) | (sizes >> 21 & 31u) << 5;
    if ((cap[1] >> 24) < 2 || runtime > kXhciBytes - 0x40 || pads > 64 || !(op[2] & 1u)) return false;
    op[0] = 1u << 1; barrier();
    if (!waitBits(op, 1u << 1, 0, 100) || !waitBits(op + 1, 1u << 11, 0, 100)) return false;
    // Page 0: the device context array, the list of scratch pages at 0x400, the ring's segment table at 0x800 and the ring at 0xc00.
    IOBufferMemoryDescriptor *memory = IOBufferMemoryDescriptor::withOptions(
        (IOOptionBits)kIODirectionInOut | (IOOptionBits)kIOMemoryPhysicallyContiguous, 4096 * (1 + pads), 4096);
    if (!memory) return false;
    if (memory->prepare() != kIOReturnSuccess) {memory->release(); return false;}
    uint64_t *const page = static_cast<uint64_t *>(memory->getBytesNoCopy());
    const uint64_t pa = memory->getPhysicalSegment(0, nullptr, 0);
    bzero(page, 4096 * (1 + pads));
    if (pads) page[0] = pa + 0x400;
    for (uint32_t i = 0; i < pads; ++i) page[0x400 / 8 + i] = pa + 4096ull * (1 + i);
    page[0x800 / 8] = pa + 0xc00;
    page[0x800 / 8 + 1] = 64;
    barrier();
    const auto set64 = [](volatile uint32_t *at, uint64_t value) {at[1] = (uint32_t)(value >> 32); barrier(); at[0] = (uint32_t)value; barrier();};
    volatile uint32_t *const ring = cap + (runtime + 0x20) / 4;
    op[0x38 / 4] = 0;
    set64(op + 0x30 / 4, pa);
    ring[2] = 1; barrier();
    set64(ring + 6, pa + 0xc00);
    set64(ring + 4, pa + 0x800);
    op[0] = 1u; barrier();
    const auto linked = [&](unsigned ms) {
        for (unsigned i = 0; i < ms; i += 5) {
            if ((usb3[0] & 3u) == 3u) return true;   // connected and enabled: trained
            IOSleep(5);
        }
        return (usb3[0] & 3u) == 3u;
    };
    bool ok = linked(200);
    if (!ok && (usb2[0] & 1u)) {
        usb2[0] = (usb2[0] & ~(0xfe0000u | 2u)) | 1u << 4; barrier();
        for (unsigned i = 0; i < 100 && (usb2[0] & 1u << 4); i += 5) IOSleep(5);
        ok = linked(400);
    }
    gPairStats.ports2[way] = usb2[0];
    gPairStats.ports3[way] = usb3[0];
    gPairStats.link[way] = gGlobals.va[0x164 / 4];
    op[0] = 0; barrier();
    const bool halted = waitBits(op + 1, 1u, 1u, 100);
    op[0] = 1u << 1; barrier();
    IODelay(1000);
    const bool clean = waitBits(op, 1u << 1, 0, 100) && waitBits(op + 1, 1u << 11, 0, 100);
    // A controller that still runs may write to the pages: they stay.
    if (halted || clean) {memory->complete(); memory->release();}
    return ok && clean;
}
// __dwc3_set_mode: a core soft reset between the roles, then the port capability. The PHY's own reset is held during it, in the order
// UniXNU/QcomDwc3 uses.
void resetCore(bool host, bool superSpeed) {
    volatile uint32_t *gctl = gGlobals.va + 0x110 / 4, *phy = gGlobals.va + 0x200 / 4;
    if (superSpeed) selectPipeClock(); else selectUtmiClock();
    *gctl = *gctl | 1u << 11;
    *phy = *phy | 1u << 31;
    barrier();
    IOSleep(50);
    *phy = *phy & ~(1u << 31);
    barrier();
    IOSleep(50);
    *gctl = *gctl & ~(1u << 11);
    barrier();
    // snps,dis_u2_susphy_quirk, snps,dis_enblslpm_quirk, as in the device reset.
    *phy = *phy & ~(1u << 6 | 1u << 8);
    gGlobals.va[0x2c0 / 4] = gGlobals.va[0x2c0 / 4] & ~(1u << 17);
    barrier();
    // dwc3_core_init for a port of 5 Gbit/s on a controller for 10: DWC3_LLUCTL_FORCE_GEN1.
    if (superSpeed && usb3Level() == 1 && (gGlobals.va[0x120 / 4] >> 16) == 0x3331u && (gLinkRegs.va || mapRegion(gLinkRegs, kCore + 0xd000, 0x1000))) {
        gLinkRegs.va[0x24 / 4] = gLinkRegs.va[0x24 / 4] | 1u << 10;
        barrier();
    }
    *gctl = (*gctl & ~(3u << 12)) | (host ? 1u : 2u) << 12;
    barrier();
    if (!host) return;
    IOSleep(20);
    // USBSTS.CNR: the controller's registers are not to be written before it is clear.
    const volatile uint32_t *status = gXhciRegs.va + (gXhciRegs.va[0] & 0xffu) / 4 + 1;
    unsigned ms = 0;
    while (ms < 1000 && (*status & 1u << 11)) {IOSleep(5); ms += 5;}
    gHostStats.cnrMs = ms;
    gHostStats.curmod = gGlobals.va[0x118 / 4] & 3u;   // GSTS: 1 is host
}
// The core in the host role with USB 3, if the cable has the pairs for it. True when it is there; else the caller resets the core for USB 2.
bool superSpeedHost() {
    IOLockLock(gRoleLock);
    const bool usable = gPairs.usable() && usb3Level(), said = gPairs.pairs == QcomFastPairs::kFree;
    bool reverse = said && gPairs.reverse;
    IOLockUnlock(gRoleLock);
    bool up = false;
    int error = 0;
    for (unsigned i = 0; usable && !up && !error && i < (said ? 1u : 2u); ++i) {
        if (i) reverse = !reverse;
        ++gPairStats.starts;
        error = superSpeedStart(reverse);
        if (!error) {
            resetCore(true, true);
            up = said || partnerLinks(reverse);
            if (!up) selectUtmiClock();
        }
        if (!up) superSpeedStop();
        IOLog("[usb host] USB 3 PHY, plug %s%s: %d, status %x, ports %x %x, link %x, %s\n", reverse ? "turned" : "straight", said ? "" : " (tried)", error,
              gPairStats.status, gPairStats.ports2[reverse], gPairStats.ports3[reverse], gPairStats.link[reverse], up ? "used" : "left");
    }
    if (error) ++gPairStats.failed;
    gPairStats.error = error;
    IOLockLock(gRoleLock);
    gPairs.used = up;
    gPairs.usedReverse = reverse;
    gPairs.startedAt = nowMs();
    if (error) gPairs.failed = true;
    IOLockUnlock(gRoleLock);
    return up;
}
// The PHY and its repeater start anew for the role before the core does.
void setCoreRole(int role) {
    const bool host = role == kRoleHost;
    if (gCoreRole == role && !host) return;   // the host role starts again to change its pairs
    QcomDwc3Nub::route(nullptr);
    vbusOverride(false);
    if (!phyForRole(host)) ++gHostStats.repeaterErrors;
    gSuperSpeed = host && superSpeedHost();
    if (!gSuperSpeed) resetCore(host, false);
    hostWords(host);
    gCoreRole = role;
    gDeviceStackAllowed = role == kRoleDevice;
}
// Drivers for a keyboard's or mouse's interface that nothing of the system takes. The kernel's own drivers have one personality, for a boot
// keyboard; macOS serves the rest with driver extensions, whose score is above 0. Only below this driver's nub. The set is
// Sm8750UsbHostStackA2.json's in yzddmr6/onepluspad-2pro-macos (Leo Zhang).
void addInputFallbacks() {
    static const char text[] =
        "<array>"
        "<dict><key>CFBundleIdentifier</key><string>com.apple.driver.usb.IOUSBHostHIDDevice</string>"
        "<key>IOClass</key><string>IOUSBHostHIDDevice</string><key>IOProviderClass</key><string>IOUSBHostInterface</string>"
        "<key>IOParentMatch</key><dict><key>IOProviderClass</key><string>QcomDwc3Nub</string></dict>"
        "<key>bInterfaceClass</key><integer>3</integer><key>bInterfaceSubClass</key><integer>0</integer>"
        "<key>IOProbeScore</key><integer>0</integer><key>HIDDefaultBehavior</key><string></string></dict>"
        "<dict><key>CFBundleIdentifier</key><string>com.apple.driver.usb.IOUSBHostHIDDevice</string>"
        "<key>IOClass</key><string>IOUSBHostHIDDevice</string><key>IOProviderClass</key><string>IOUSBHostInterface</string>"
        "<key>IOParentMatch</key><dict><key>IOProviderClass</key><string>QcomDwc3Nub</string></dict>"
        "<key>bInterfaceClass</key><integer>3</integer><key>bInterfaceSubClass</key><integer>1</integer>"
        "<key>IOProbeScore</key><integer>0</integer><key>HIDDefaultBehavior</key><string></string></dict>"
        "<dict><key>CFBundleIdentifier</key><string>com.apple.iokit.IOHIDFamily</string>"
        "<key>IOClass</key><string>IOHIDEventDriver</string><key>IOProviderClass</key><string>IOHIDInterface</string>"
        "<key>IOParentMatch</key><dict><key>IOProviderClass</key><string>QcomDwc3Nub</string></dict>"
        "<key>IOPropertyMatch</key><dict><key>Transport</key><string>USB</string></dict>"
        "<key>DeviceUsagePairs</key><array>"
        "<dict><key>DeviceUsagePage</key><integer>1</integer><key>DeviceUsage</key><integer>1</integer></dict>"
        "<dict><key>DeviceUsagePage</key><integer>1</integer><key>DeviceUsage</key><integer>2</integer></dict>"
        "<dict><key>DeviceUsagePage</key><integer>1</integer><key>DeviceUsage</key><integer>6</integer></dict>"
        "<dict><key>DeviceUsagePage</key><integer>1</integer><key>DeviceUsage</key><integer>7</integer></dict>"
        "<dict><key>DeviceUsagePage</key><integer>12</integer><key>DeviceUsage</key><integer>1</integer></dict>"
        "</array><key>IOProbeScore</key><integer>0</integer></dict>"
        "</array>";
    OSString *error = nullptr;
    OSObject *object = OSUnserializeXML(text, &error);
    OSArray *drivers = OSDynamicCast(OSArray, object);
    // Those the catalogue has already are not added again: the kernel's extension daemon rebuilds it once at the start.
    if (!drivers || !gIOCatalogue || !gIOCatalogue->addDrivers(drivers, true))
        IOLog("[usb host] no fallback drivers: %s\n", error ? error->getCStringNoCopy() : "refused");
    OSSafeReleaseNULL(object); OSSafeReleaseNULL(error);
}
// The nub is the controller's power parent (ArmDTPlatform's PMRegisterDevice). It asks nothing of the root domain: the chip keeps its power
// in a system sleep on this board, and the controller its state.
void nubPower(QcomDwc3Nub *nub) {
    static IOPMPowerState states[2] = {{1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                       {1, kIOPMDeviceUsable, kIOPMPowerOn, 0, 0, 0, 0, 0, 0, 0, 0, 0}};
    nub->PMinit();
    IOService::getPlatform()->joinPMtree(nub);
    if (nub->registerPowerDriver(nub, states, 2) != kIOReturnSuccess) return;
    nub->makeUsable();
    nub->changePowerStateTo(1);
    nub->changePowerStateToPriv(1);
}
bool enterHost() {
    ++gHostStats.starts;
    addInputFallbacks();
    __atomic_store_n(&gHostRunning, true, __ATOMIC_RELEASE);
    QcomDwc3Nub *nub = OSTypeAlloc(QcomDwc3Nub);
    IODeviceMemory *range = IODeviceMemory::withRange(kCore, kXhciBytes);
    OSArray *ranges = range ? OSArray::withObjects((const OSObject **)&range, 1) : nullptr;
    OSData *zero = OSData::withBytes("\0\0\0\0", 4);
    bool done = false, attached = false;
    if (nub && nub->init() && ranges && zero) {
        nub->setDeviceMemory(ranges);
        nub->setName("usb-host0");
        nub->setProperty("bus-number", zero);
        nub->setProperty("kUSBWakeExtraCurrentLimit", 1000ull, 32);
        // USB 2.0 hardware link power management dropped devices on this controller in yzddmr6/onepluspad-2pro-macos.
        nub->setProperty("UsbHostControllerUSB2LPMPolicy", 0ull, 32);
        nub->setProperty("UsbHostControllerUSB3LPMPolicy", 0ull, 32);
        attached = nub->attach(IOService::getPlatform());
        if (attached) {
            nubPower(nub);
            nub->registerService();
            QcomDwc3Nub::route(nub);
            QcomDwc3Xhci *host = OSTypeAlloc(QcomDwc3Xhci);
            if (host && host->init() && host->attach(nub)) {
                done = host->start(nub);
                if (!done) host->detach(nub);
                else gHost = host;
            }
            OSSafeReleaseNULL(host);
        }
    }
    OSSafeReleaseNULL(ranges); OSSafeReleaseNULL(range); OSSafeReleaseNULL(zero);
    native_usb_stats[46] = (native_usb_stats[46] & 0xffff0000u) | (done ? 1u : 2u);
    if (done) {
        gHostNub = nub;
        gHost->makeUsable();
        gHost->changePowerStateTo(3);
        gHost->changePowerStateToPriv(3);
        unsigned ms = 0;
        for (; ms < 1000 && gHost->getPowerState() != 3; ms += 10) IOSleep(10);
        gHostStats.powerWaitMs = ms;
        const volatile uint32_t *op = gXhciRegs.va + (gXhciRegs.va[0] & 0xffu) / 4;
        IOLog("[usb host] controller %08x release %08x mode %u: Apple's driver runs, power %u after %u ms, command %x status %x ports %x %x\n",
              gGlobals.va[0x120 / 4], gGlobals.va[0x1a0 / 4], gHostStats.curmod, (unsigned)gHost->getPowerState(), ms, op[0], op[1],
              op[0x400 / 4], op[0x410 / 4]);
        return true;
    }
    ++gHostStats.failed;
    IOLog("[usb host] Apple's driver did not start on controller %08x, mode %u\n", gGlobals.va[0x120 / 4], gHostStats.curmod);
    if (attached) {nub->terminate(kIOServiceSynchronous); nub->PMstop();}
    OSSafeReleaseNULL(nub);
    haltHost();
    return false;
}
// False when the role did not come about.
bool enterRole(int role) {
    if (role == kRoleNone) return true;
    if (gOwnPort.pause) {
        if (role == kRoleHost) {
            if (!gOwnPort.paused && gOwnPort.pause()) return false;
            gOwnPort.paused = true;
            setCoreRole(role);
            return enterHost();
        }
        if (!gOwnPort.paused) return true;
        setCoreRole(role);
        vbusOverride(true);
        gOwnPort.paused = false;
        const int error = gOwnPort.resume();
        IOLog("[usb host] back to the log port: %d\n", error);
        return true;
    }
    setCoreRole(role);
    if (role == kRoleHost) return enterHost();
    QcomDwc3Nub::route(gDeviceNub);
    // A USB host on the cable: lockdownd's launch event, then the family goes on the bus when configd's description arrives.
    IOService::getResourceService()->setProperty("AppleUSBCableType", "USBHost");
    native_usb_stats[20] = (uint32_t)gController->cable(true);
    return true;
}
// While the host role lasts, every second: the controller's state, and what the system's stack enumerated.
void hostStats() {
    const uint32_t cap = gXhciRegs.va[0];
    const volatile uint32_t *op = gXhciRegs.va + (cap & 0xffu) / 4;
    native_usb_stats[47] = op[0]; native_usb_stats[48] = op[1];
    native_usb_stats[49] = op[0x400 / 4]; native_usb_stats[50] = op[0x410 / 4];
    native_usb_stats[51] = gXhciRegs.va[1];
    if (gHost) native_usb_stats[46] = (native_usb_stats[46] & 0xffff00ffu) | (uint32_t)gHost->getPowerState() << 8;
    OSDictionary *match = IOService::serviceMatching("IOUSBHostDevice");
    OSIterator *devices = match ? IOService::getMatchingServices(match) : nullptr;
    uint32_t found[sizeof gHostStats.devices / sizeof gHostStats.devices[0]] = {}, count = 0, fastest = 0;
    while (OSObject *object = devices ? devices->getNextObject() : nullptr) {
        IORegistryEntry *entry = OSDynamicCast(IORegistryEntry, object);
        OSNumber *vendor = entry ? OSDynamicCast(OSNumber, entry->getProperty("idVendor")) : nullptr;
        OSNumber *product = entry ? OSDynamicCast(OSNumber, entry->getProperty("idProduct")) : nullptr;
        const uint32_t id = vendor && product ? vendor->unsigned32BitValue() << 16 | (product->unsigned32BitValue() & 0xffffu) : 0;
        if (count < sizeof found / sizeof found[0]) found[count] = id;
        OSNumber *speed = entry ? OSDynamicCast(OSNumber, entry->getProperty("Device Speed")) : nullptr;
        if (speed && speed->unsigned32BitValue() > fastest) fastest = speed->unsigned32BitValue();
        if (id) native_usb_stats[53] = id;   // the last one, kept after it leaves
        ++count;
    }
    OSSafeReleaseNULL(devices); OSSafeReleaseNULL(match);
    if (count != gHostStats.deviceCount || memcmp(found, gHostStats.devices, sizeof found)) {
        memcpy(gHostStats.devices, found, sizeof found);
        gHostStats.deviceCount = count;
        IOLog("[usb host] %u devices: %08x %08x %08x %08x %08x %08x %08x %08x\n", count, found[0], found[1], found[2], found[3], found[4],
              found[5], found[6], found[7]);
        if (count) addInputFallbacks();
    }
    gHostStats.fastest = fastest;
    native_usb_stats[52] = count;
}
void roleThread(void *, wait_result_t) {
    thread_set_thread_name(current_thread(), "qcom_dwc3_role");
    for (;;) {
        IOLockLock(gRoleLock);
        int role;
        for (;;) {
            uint64_t wait = 0;
            role = gRoles.next(nowMs(), &wait);
            // One host session at a time: the last one's driver may still hold its devices.
            if (role == kRoleHost && gRoles.applied != kRoleHost && !__atomic_load_n(&gHostGone, __ATOMIC_ACQUIRE)) {role = gRoles.applied; wait = 1000;}
            if (role != gRoles.applied) break;
            if (role == kRoleHost) {
                uint64_t settle = 0;
                if (gPairs.restart(nowMs(), &settle)) break;
                wait = settle && settle < 1000 ? settle : 1000;
            }
            if (!wait) IOLockSleep(gRoleLock, &gRoles, THREAD_UNINT);
            else {
                uint64_t deadline;
                clock_interval_to_deadline((uint32_t)wait, kMillisecondScale, &deadline);
                IOLockSleepDeadline(gRoleLock, &gRoles, deadline, THREAD_UNINT);
            }
            if (gRoles.applied == kRoleHost) {
                IOLockUnlock(gRoleLock);
                hostStats();
                IOLockLock(gRoleLock);
            }
        }
        const int from = gRoles.applied;
        if (role == from) {
            // The same role with other pairs: out of it here, and the next turn of the loop goes in again.
            ++gPairStats.restarts;
            IOLog("[usb host] starting again: the fast pairs are %s\n", gPairs.usable() ? "free for USB 3" : "the display's");
            IOLockUnlock(gRoleLock);
            leaveRole(role);
            IOLockLock(gRoleLock);
            gRoles.applied = kRoleNone;
            gPairs.used = false;
            IOLockUnlock(gRoleLock);
            continue;
        }
        if (role != kRoleHost) gPairs.failed = gPairs.used = false;
        IOLockUnlock(gRoleLock);
        IOLog("[usb host] port role %d to %d, connector status %08x\n", from, role, gUcsi.status);
        if (role == kRoleHost) gDeviceStackAllowed = false;
        leaveRole(from);
        const bool done = enterRole(role);
        IOLockLock(gRoleLock);
        gRoles.applied = done ? role : kRoleNone;
        if (!done) gRoles.barred = true;
        native_usb_stats[44] = (uint32_t)gRoles.applied | (uint32_t)gRoles.wanted << 8 | (uint32_t)gCoreRole << 16;
        IOLockUnlock(gRoleLock);
        native_usb_stats[45] = native_usb_stats[45] + 1;
        native_usb_stats[35] = ((native_usb_stats[35] & 0xffffu) + 1) | (uint32_t)(role == kRoleDevice) << 16;
    }
}
extern "C" void qcom_dwc3_vbus(int online) {
    gVbusOn = online != 0;
    cableChanged();
}
// What the DisplayPort notification says of the cable's fast pairs; from the battery service's thread.
extern "C" void qcom_usb_fast_pairs(int pairs, bool reverse) {
    IOLock *lock = __atomic_load_n(&gRoleLock, __ATOMIC_ACQUIRE);
    if (!lock) {   // before the roles start, on the one thread that calls this
        (void)gPairs.say(pairs, reverse, nowMs());
        return;
    }
    IOLockLock(lock);
    if (gPairs.say(pairs, reverse, nowMs())) IOLockWakeup(lock, &gRoles, false);
    IOLockUnlock(lock);
}
extern "C" void qcom_dwc3_host_load(int result) {native_usb_stats[46] = (uint32_t)result << 16;}
// For the DisplayPort side of the connector (package/ShengDp.cpp), from its one thread, like qcom_dp_phy_power and qcom_qmp_set_dp_mode above.
// Each returns 0 or a negative error.
extern "C" int qcom_i2c5_xfer(uint8_t address, uint8_t reg, uint8_t *value, int isWrite) {
    if (!value || address != 0x42 || !dpAllowed()) return -19;
    I2c5 bus(address);
    return (isWrite ? bus.write(reg, *value) : bus.read(reg, value)) ? 0 : -5;
}
// The USB-C owner on the PMIC channel; the board's battery service owns the channel and its work loop, and calls these there.
extern "C" uint32_t qcom_ucsi_start(uint8_t *out) {return ucsi_start(&gUcsi, out);}
static void ucsiStats() {
    native_usb_stats[40] = (uint32_t)gUcsi.state | gUcsi.version << 16;
    native_usb_stats[41] = gUcsi.status;
    native_usb_stats[42] = gUcsi.cci;
    native_usb_stats[43] = gUcsi.changes | gUcsi.errors << 16;
    native_ucsi_role_stats[0] = gUcsi.connection_generation;
    native_ucsi_role_stats[1] = gUcsi.role_asked;
    native_ucsi_role_stats[2] = gUcsi.role_busy;
    native_ucsi_role_stats[3] = gUcsi.role_why;
}
extern "C" uint32_t qcom_ucsi_receive(const uint8_t *data, uint32_t length, uint8_t *out) {
    const uint32_t n = ucsi_receive(&gUcsi, data, length, out);
    ucsiStats();
    if (gUcsi.state == kUcsiReady && !n) cableChanged();
    return n;
}
extern "C" uint32_t qcom_ucsi_tick(uint8_t *out) {
    const uint32_t n = ucsi_tick(&gUcsi, out);
    ucsiStats();
    return n;
}
extern "C" bool qcom_ucsi_polling(void) {return gUcsi.polling != 0;}
extern "C" uint32_t qcom_ucsi_request_data_host(uint8_t *out) {
    const uint32_t bytes = ucsi_request_data_host(&gUcsi, out);
    ucsiStats();
    return bytes;
}
extern "C" int qcom_ucsi_data_host(void) {return ucsi_data_host(&gUcsi);}
extern "C" void qcom_ucsi_data_host_again(void) {ucsi_data_host_again(&gUcsi);}
extern "C" bool qcom_ucsi_connection(uint32_t *generation, uint32_t *status) {
    if (!gUcsi.status_valid || !gUcsi.ready || gUcsi.state == kUcsiFailed) return false;
    *generation = gUcsi.connection_generation;
    *status = gUcsi.status;
    return true;
}
// The hardware, before the classes exist: a failure leaves the system running with USB off.
extern "C" bool qcom_dwc3_bring_up(void) {return bringUp();}
// For a port of the board's own in place of Apple's class (usb=4, after a bring-up that worked): the PHYs kept awake and the cable's
// voltage reported, as QcomDwc3Xdci does in its reset and power-on. The core's registers from kCore, or nullptr.
extern "C" volatile uint32_t *qcom_dwc3_registers(void) {
    Region core = {};
    if (!mapRegion(core, kCore, 0x10000)) return nullptr;
    core.va[0xc200 / 4] = core.va[0xc200 / 4] & ~(1u << 6 | 1u << 8);
    core.va[0xc2c0 / 4] = core.va[0xc2c0 / 4] & ~(1u << 17);
    barrier();
    vbusOverride(true);
    return core.va;
}
// After the module's metaclasses are registered: publish the provider and start the controller.
// For bring-up (usb=2): what the core and the SMMU see while the system stack runs, sampled about every 5 ms for the link state.
// cycle (usb=3) also takes the controller off the bus and back once, the path a cable removal runs, for an unattended host check.
extern "C" void qcom_dwc3_diag(bool cycle) {
    Region window = {};
    if (!mapRegion(window, kAppleWindow, 0x1000) || !gSmmu.va) return;
    const uint32_t pages = gSmmuPages, bank = gSmmuBank;
    for (uint32_t tick = 0;; ++tick) {
        const uint32_t ltssm = window.va[0x164 / 4];
        native_usb_stats[36] = native_usb_stats[36] | 1u << ((ltssm >> 22) & 15u);
        native_usb_stats[37] = ltssm;
        if (!(tick % 400)) {
            native_usb_stats[22] = window.va[0x100 / 4]; native_usb_stats[23] = window.va[0x104 / 4]; native_usb_stats[24] = window.va[0x11c / 4];
            native_usb_stats[25] = gSmmu.va[0x48 / 4];
            native_usb_stats[26] = window.va[0x70c / 4]; native_usb_stats[27] = window.va[0x720 / 4]; native_usb_stats[28] = window.va[0x40c / 4];
            native_usb_stats[29] = window.va[0x80c / 4]; native_usb_stats[30] = gSmmu.va[(pages + bank) * 1024 + 0x58 / 4]; native_usb_stats[31] = window.va[0x408 / 4];
            native_usb_stats[38] = window.va[0x2c0 / 4];
        }
        if (cycle && tick == 16000) {wantRole(kRoleNone); native_usb_stats[39] = 1;}
        if (cycle && tick == 18000) {wantRole(kRoleDevice); native_usb_stats[39] = 2;}
        IOSleep(5);
    }
}
static bool startRoles() {
    IOLock *lock = IOLockAlloc();
    thread_t thread = nullptr;
    if (!lock || !mapRegion(gGlobals, kAppleWindow, 0x1000) || !mapRegion(gXhciRegs, kCore, kXhciBytes)) return false;
    __atomic_store_n(&gRoleLock, lock, __ATOMIC_RELEASE);
    if (kernel_thread_start(roleThread, nullptr, &thread) != KERN_SUCCESS) return false;
    thread_deallocate(thread);
    // usb-host=<seconds>: the host role that long after this point, whatever is on the cable, to bring the controller up with nothing
    // plugged in and to run the change of role.
    unsigned forced = 0;
    PE_parse_boot_argn("usb-host", &forced, sizeof forced);
    if (forced && kernel_thread_start(forceHostThread, reinterpret_cast<void *>((uintptr_t)forced), &thread) == KERN_SUCCESS) thread_deallocate(thread);
    return true;
}
// After the module's metaclasses are registered, with a port of the board's own in the device role (usb=4) and running: the host role for
// what is plugged in, the board's port whenever nothing is.
extern "C" bool qcom_dwc3_publish_beside(int (*pause)(void), int (*resume)(void)) {
    gOwnPort = {pause, resume, false};
    gRoles.rest = gRoles.wanted = gRoles.applied = kRoleDevice;
    if (!startRoles()) return false;
    cableChanged();
    return true;
}
extern "C" void qcom_dwc3_publish(void) {
    do {
        OSData *zero = OSData::withBytes("\0\0\0\0", 1);
        QcomDwc3Nub *nub = OSTypeAlloc(QcomDwc3Nub);
        IOService *platform = IOService::getPlatform();
        IODeviceMemory *range = IODeviceMemory::withRange(kAppleWindow, 0x1000);
        OSArray *ranges = range ? OSArray::withObjects((const OSObject **)&range, 1) : nullptr;
        if (!nub || !nub->init() || !ranges || !zero) {stage(-12); break;}
        nub->setDeviceMemory(ranges);
        nub->setName("usb-drd0");
        nub->setProperty("bus-number", zero);
        nub->setProperty("configuration-string", (void *)"standardMuxOnly", 16);
        // snps,dis-u1-entry-quirk, snps,dis-u2-entry-quirk.
        nub->setProperty("u1-init-disable", true);
        nub->setProperty("u2-init-disable", true);
        if (!nub->attach(platform)) {stage(-13); break;}
        nub->registerService();
        OSSafeReleaseNULL(ranges); OSSafeReleaseNULL(range); OSSafeReleaseNULL(zero);
        stage(10);
        QcomDwc3Xdci *controller = OSTypeAlloc(QcomDwc3Xdci);
        if (!controller || !controller->init()) {stage(-14); break;}
        if (!controller->attach(nub)) {stage(-15); break;}
        const bool started = controller->start(nub);
        native_usb_stats[19] = started;
        if (!started) {stage(-16); break;}
        stage(11);
        gController = controller;
        gDeviceNub = nub;
        gActiveNub = nub;
        // The core stays in the device role until a role asks otherwise: the controller's reset set it.
        if (!startRoles()) {stage(-17); break;}
        // The cable as the charger firmware reports it; it may have answered before the controller existed. With neither yet, the device
        // role: a host needs no action from this end to be seen.
        if (gVbusOn < 0 && !gUcsi.status_valid) gVbusOn = 1;
        cableChanged();
        stage(12);
    } while (false);
}
// kern.unixnu_usb_diag. What the threads above read last; no register is touched here.
extern "C" size_t qcom_dwc3_format_diag(char *out, size_t capacity) {
    static const char *const roles[] = {"none", "device", "host"};
    const auto &h = gHostStats;
    const volatile uint32_t *s = native_usb_stats;
    const auto name = [](int role) {return role >= 0 && role <= kRoleHost ? roles[role] : "?";};
    const int n = snprintf(out, capacity,
        "port: role=%s wanted=%s core=%s changes=%u barred=%u stage=%d kexts=%x/%x\n"
        "cable: ucsi=%x connector=%08x connected=%d usb=%d partner=%d vbus=%d\n"
        "host: starts=%u failed=%u stuck=%u mode=%u cnr_ms=%u power=%u power_ms=%u repeater_errors=%u\n"
        "xhci: command=%x status=%x ports=%08x/%08x params=%08x interrupts=%u\n"
        "usb3: pairs=%d turned=%d used=%d clock=%d starts=%u failed=%u error=%d restarts=%u phy=%x master=%x fastest=%u\n"
        "tries: straight=%x/%x/%x turned=%x/%x/%x\n"
        "rings: looks=%u fast=%u moved=%u doorbells=%u iman1=%x\n"
        "devices: %u: %08x %08x %08x %08x %08x %08x %08x %08x last=%08x\n",
        name(gRoles.applied), name(gRoles.wanted), name(gCoreRole), s[45], gRoles.barred ? 1u : 0u, (int)s[0], s[21], s[46] >> 16,
        s[40], gUcsi.status, gUcsi.connected, gUcsi.usb, gUcsi.partner, gVbusOn,
        h.starts, h.failed, h.stuck, h.curmod, h.cnrMs, s[46] >> 8 & 255u, h.powerWaitMs, h.repeaterErrors,
        s[47], s[48], s[49], s[50], s[51], s[11],
        gPairs.pairs, gPairs.used ? gPairs.usedReverse : gPairs.reverse, gPairs.used, gSuperSpeed, gPairStats.starts, gPairStats.failed, gPairStats.error, gPairStats.restarts,
        gPairStats.status, gPairStats.masterBefore, h.fastest,
        gPairStats.ports2[0], gPairStats.ports3[0], gPairStats.link[0], gPairStats.ports2[1], gPairStats.ports3[1], gPairStats.link[1],
        h.polls, h.fastPolls, h.progress, h.doorbells, h.iman,
        h.deviceCount, h.devices[0], h.devices[1], h.devices[2], h.devices[3], h.devices[4], h.devices[5], h.devices[6], h.devices[7], s[53]);
    return n <= 0 ? 0 : (size_t)n < capacity ? (size_t)n + 1 : capacity;
}
