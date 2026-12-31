// SPDX-License-Identifier: BSD-2-Clause-Patent
// SM8475 (liuqin) camera bring-up:
//   stage A: camera clock/GDSC/RPMh probe and rear S5KJN1 chip-ID read over CCI0;
//   stage B: CSIPHY3 -> CSID0 -> IFE0 (CSID/VFE 680) RAW10 capture into a
//            three-slot CPU ring and the onepluspad-style UserClient ABI 2.
// Hardware facts: yzddmr6/linux-sm8450-liuqin ed0dad5d (sm8475-xiaomi-liuqin.dts,
// camcc-sm8450.c, camss-csid-680.c, camss-vfe-680.c, camss-csiphy-3ph-1-0.c,
// drivers/media/i2c/s5kjn1.c).
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOService.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOUserClient.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <kern/clock.h>
#include <kern/task.h>
#include <kern/thread.h>
#include <mach/kmod.h>
#include <pexpert/pexpert.h>
extern "C" kmod_info_t g_kernel_kmod_info;
#include <stdint.h>
#include <string.h>
#include "AppsSmmuLock.h"
#include "QcomRpmh.h"
#include "QcomCamera.h"
#include "S5kjn1Tables.h"
#include "CsiphySm8450.h"
#include "Sm8475CameraABI.h"
#include "QcomCameraSmmu.h"

extern "C" void sm8475_camera_static_init(void) __asm__("__GLOBAL__sub_I_QcomCamera.cpp");

extern "C" volatile uint32_t native_camera_stats[24];
extern uint8_t *volatile boot_log_prev;
extern volatile uint32_t boot_log_prev_bytes;

namespace {

// ---------------------------------------------------------------------------------------------------- diagnostics
enum CameraStat : unsigned {
    CamStage = 0,
    CamFlags = 1,
    CamId = 2,
    CamError = 3,
    CamCciVersion = 4,
    CamCciStatus = 5,
    CamCciTransfers = 6,
    CamCciFailures = 7,
    CamGdsc = 8,
    CamGdscCfg = 9,
    CamGccAhb = 10,
    CamGccXo = 11,
    CamMclkBranch = 12,
    CamCciBranch = 13,
    CamLdoc1 = 14,
    CamVotes = 15,
    CamElapsedMs = 16,
    CamPinState = 17,
    CamMmcxLevel = 18,
    CamMxcLevel = 19,
    CamIdTries = 20,
    CamCciTiming = 21,
    CamState = 22,
    CamReserved = 23,
};

enum : uint32_t {
    kFlagMode = 1u << 0,
    kFlagVotes = 1u << 1,
    kFlagGcc = 1u << 2,
    kFlagGdscClk = 1u << 3,
    kFlagTitan = 1u << 4,
    kFlagClocks = 1u << 5,
    kFlagRails = 1u << 6,
    kFlagMclk = 1u << 7,
    kFlagResetHigh = 1u << 8,
    kFlagCci = 1u << 9,
    kFlagIdOk = 1u << 10,
    kFlagRestored = 1u << 11,
    kFlagStreamClocks = 1u << 12,
    kFlagDma = 1u << 13,
    kFlagStreaming = 1u << 14,
};

// -------------------------------------------------------------------------------------------- SM8475 hardware map
constexpr uint64_t kGcc = 0x00100000ull, kGccBytes = 0x40000;
constexpr uint64_t kCamCc = 0x0ade0000ull, kCamCcBytes = 0x20000;
constexpr uint64_t kCci0 = 0x0ac15000ull, kCci0Bytes = 0x1000;
constexpr uint64_t kCsiphy3 = 0x0acea000ull, kCsiphyBytes = 0x2000;
constexpr uint64_t kCsid0 = 0x0acb7000ull, kCsidBytes = 0xf00;
constexpr uint64_t kCsidWrapper = 0x0acb6000ull, kCsidWrapperBytes = 0x1000;
constexpr uint64_t kVfe0 = 0x0ac62000ull, kVfeBytes = 0xf000;
constexpr uint64_t kTlmm = 0x0f100000ull, kTlmmBytes = 0x80000;
constexpr uint64_t kCmdDb = 0x80860000ull, kCmdDbBytes = 0x20000;
constexpr uint64_t kRsc = 0x17a20000ull, kRscBytes = 0x10000;
constexpr uint64_t kAppsSmmu = 0x15000000ull, kAppsSmmuBytes = 0xd0000;
constexpr uint16_t kCameraSmmuStream = 0x0800;   // VFE0 write master stream (DT iommus = <&apps_smmu 0x800 0x460>)
constexpr uint16_t kCameraSmmuMask = 0x0460;     // DT stream-match mask: bits 0x460 of the VFE SID are don't-care
constexpr uint32_t kRscTcsBlock = 0xd00;

// GCC (gcc-sm8450.c).
constexpr uint32_t kGccCameraAhb = 0x36004, kGccCameraXo = 0x36020, kGccCameraHfAxi = 0x36010;

// CAMCC (camcc-sm8450.c, SM8475 / Cape).
constexpr uint32_t kGdscTitanTop = 0x131dc, kGdscIfe0 = 0x11004, kGdscCfg = 4;
constexpr uint32_t kCcGdscClk = 0x1320c, kCcCoreAhb = 0x131f0;
constexpr uint32_t kCcSlowAhbRcg = 0x10034, kCcFastAhbRcg = 0x10018;
constexpr uint32_t kCcCpasAhb = 0x13164, kCcCpasFastAhb = 0x1316c, kCcCpasIfe0 = 0x11038;
constexpr uint32_t kCcCamnocAxiRcg = 0x13194, kCcCamnocAxi = 0x131ac;
constexpr uint32_t kCcCci0Rcg = 0x1312c, kCcCci0 = 0x13144;
constexpr uint32_t kCcCsidRcg = 0x13174, kCcCsid = 0x1318c;
constexpr uint32_t kCcCphyRxRcg = 0x1104c, kCcCsidRx = 0x15100;
constexpr uint32_t kCcCsi3TimerRcg = 0x1514c, kCcCsi3Timer = 0x15164, kCcCsiphy3 = 0x15168;
constexpr uint32_t kCcIfe0Rcg = 0x11018, kCcIfe0 = 0x11030, kCcIfe0FastAhb = 0x11048;
constexpr uint32_t kCcMclk2Rcg = 0x15038, kCcMclk2 = 0x15050;
constexpr uint32_t kRcgCfg = 4, kRcgM = 8, kRcgN = 0xc, kRcgD = 0x10;
constexpr uint32_t kRcgRootOff = 1u << 31, kRcgRootEn = 1u << 1, kRcgUpdate = 1u << 0;
constexpr uint32_t kRcgCfgMask = 0x1fu | 7u << 8 | 3u << 12 | 1u << 20;
constexpr uint32_t kRcgHwCtrl = 1u << 20;

// GDSCR: PWR_ON=31, wait fields 23:12, RETAIN_FF=11, SW_OVERRIDE=2, HW_CONTROL=1, SW_COLLAPSE=0.
constexpr uint32_t kGdscPwrOn = 1u << 31, kGdscRetainFf = 1u << 11, kGdscCollapse = 1u << 0;
constexpr uint32_t kGdscWaitMask = 0xfffu << 12, kGdscWaitValues = 2u << 20 | 2u << 16 | 0xfu << 12;

// TLMM: CFG at 0x1000*n, IO at +4.
constexpr uint32_t kTlmmStride = 0x1000;
constexpr uint32_t kPinPullMask = 3u, kPinFuncShift = 2, kPinFuncMask = 0xfu << 2, kPinDrvShift = 6,
                   kPinDrvMask = 7u << 6, kPinOe = 1u << 9, kPinEgpioPresent = 1u << 11, kPinEgpioEnable = 1u << 12;
constexpr uint32_t kPinOut = 1u << 1;
// TLMM mux values are per-pin function-table indices, not the global sm8450_functions enum:
// gpio102's first alternate function is cam_mclk, and gpio110..113's is cci_i2c (both mux value 1).
constexpr unsigned kFuncGpio = 0, kFuncCamMclk = 1, kFuncCciI2c = 1;
constexpr unsigned kPinAvdd = 52, kPinDvdd = 85, kPinMclk = 102, kPinReset = 126;
constexpr unsigned kPinCciSda[2] = {110, 112}, kPinCciScl[2] = {111, 113};

// CCI v2 (i2c-qcom-cci.c); CCI0 runs from XO 19.2 MHz with the 400 kHz v1/v2 timing set.
constexpr uint32_t kCciHwVersion = 0x000, kCciResetCmd = 0x004, kCciQueueStart = 0x008;
constexpr uint32_t kCciResetAll = 0x0f73f3f7;
constexpr uint32_t cciSclCtl(unsigned m) {return 0x100u + 0x100u * m;}
constexpr uint32_t cciSdaCtl0(unsigned m) {return 0x104u + 0x100u * m;}
constexpr uint32_t cciSdaCtl1(unsigned m) {return 0x108u + 0x100u * m;}
constexpr uint32_t cciSdaCtl2(unsigned m) {return 0x10cu + 0x100u * m;}
constexpr uint32_t cciMiscCtl(unsigned m) {return 0x110u + 0x100u * m;}
constexpr uint32_t cciReadData(unsigned m) {return 0x118u + 0x100u * m;}
constexpr uint32_t cciReadLevel(unsigned m) {return 0x11cu + 0x100u * m;}
constexpr uint32_t cciExecCount(unsigned m, unsigned q) {return 0x300u + 0x200u * m + 0x100u * q;}
constexpr uint32_t cciCurCount(unsigned m, unsigned q) {return 0x304u + 0x200u * m + 0x100u * q;}
constexpr uint32_t cciCurCmd(unsigned m, unsigned q) {return 0x308u + 0x200u * m + 0x100u * q;}
constexpr uint32_t cciLoad(unsigned m, unsigned q) {return 0x310u + 0x200u * m + 0x100u * q;}
constexpr uint32_t kCciIrqGlobalClear = 0xc00, kCciIrqMask = 0xc04, kCciIrqClear = 0xc08, kCciIrqStatus = 0xc0c;
constexpr uint32_t cciRdDone(unsigned m) {return 1u << (12 * m);}
constexpr uint32_t cciQReport(unsigned m, unsigned q) {return 1u << (12 * m + 4 + 4 * q);}
constexpr uint32_t cciErrors(unsigned m) {return m ? 0x60ee6000u : 0x18000ee6u;}
constexpr uint32_t kCciRstDone = 1u << 24;
constexpr uint32_t kCciSetParam = 1, kCciReport = 8, kCciWrite = 9, kCciRead = 10, kCciReportIrq = 1u << 8;
constexpr unsigned kCciMaster = 1;
constexpr unsigned kCcioTimeoutUs = 100000;
constexpr uint16_t kCciThigh = 20, kCciTlow = 28, kCciTsuSto = 21, kCciTsuSta = 21, kCciThdDat = 13,
                   kCciThdSta = 18, kCciTbuf = 32, kCciTrdhld = 6, kCciTsp = 3;

// CSID0 / IFE0 (CSID/VFE 680, full blocks).
constexpr uint32_t kCsidTopStatus = 0x7c, kCsidTopMask = 0x80, kCsidTopClear = 0x84;
constexpr uint32_t kCsidBufStatus = 0x8c, kCsidBufMask = 0x90, kCsidBufClear = 0x94;
constexpr uint32_t kCsidRxStatus = 0x9c, kCsidRxMask = 0xa0;
constexpr uint32_t kCsidRdiStatus = 0xec, kCsidRdiMask = 0xf0, kCsidRdiClear = 0xf4;
constexpr uint32_t kCsidResetCfg = 0x0c, kCsidResetCmd = 0x10, kCsidIrqCmd = 0x14, kCsidRegUpdate = 0x18;
constexpr uint32_t kCsidRxCfg0 = 0x200, kCsidRxCfg1 = 0x204;
constexpr uint32_t kCsidRdiCfg0 = 0x500, kCsidRdiCtrl = 0x504, kCsidRdiCfg1 = 0x510;
constexpr uint32_t kCsidRdiDropPat = 0x540, kCsidRdiDropPer = 0x544, kCsidRdiSubPat = 0x548, kCsidSubPer = 0x54c;
constexpr uint32_t kCsidRxPkts = 0x240, kCsidRxEcc = 0x244, kCsidRxCrc = 0x248;
constexpr uint32_t kCsidRstDone = 1u << 0, kCsidBufRdi0 = 1u << 14;
constexpr uint32_t kCsidRstCfgValue = (1u << 0) | (1u << 4);
constexpr uint32_t kCsidRstCmdValue = (1u << 0) | (1u << 1);
constexpr uint32_t kCsidRegUpdateValue = (1u << 4) | (1u << 20);
constexpr uint32_t kCsidRupDone = 1u << 23;
constexpr uint32_t kCsidDtRaw10 = 0x2b, kCsidDecodePayloadOnly = 0xf;

// VFE680 full IFE0: write master 24 (RDI0), bus registers start at 0xc00.
constexpr uint32_t kVfeWmRdi0 = 24;
constexpr uint32_t vfeWmReg(uint32_t off) {return 0xe00u + kVfeWmRdi0 * 0x100u + off;}
constexpr uint32_t kVfeCfg = 0x00, kVfeImageAddr = 0x04, kVfeFrameIncr = 0x08, kVfeCfg0 = 0x0c, kVfeCfg1 = 0x10,
                   kVfeCfg2 = 0x14, kVfePacker = 0x18, kVfeIrqPeriod = 0x30, kVfeIrqPattern = 0x34,
                   kVfeDropPeriod = 0x38, kVfeDropPattern = 0x3c, kVfePrefetch = 0x60, kVfePrefetchMax = 0x64,
                   kVfeAddrStatus0 = 0x70;
constexpr uint64_t kVfeMaxPa = 0x100000000ull;   // Linux sets a 32-bit DMA mask for camss

constexpr uint32_t kCsiphyCmnOff = 0x1000;
constexpr uint32_t csiphyCtrl(unsigned n) {return kCsiphyCmnOff + 4u * n;}
constexpr uint64_t kCameraLinkHz = 700000000ull, kCsiphyTimerHz = 400000000ull;
extern volatile uint32_t gCamLastCsid[4];
extern volatile uint32_t gCamTopOr, gCamBufOr, gCamRxOr, gCamRdiOr;
extern uint32_t gCamExposureOverride, gCamGainOverride;
extern unsigned gCamTestPat;
extern uint32_t gCamCurrentExp, gCamCurrentGain, gCamLastMean;
extern bool gCamAeEnabled;

constexpr uint32_t kRpmhTcs = 2;
constexpr uint32_t kVoteLowSvs = 0x40;

struct Window {
    IOMemoryMap *map;
    volatile uint8_t *va;
};

struct CameraState {
    Window gcc, camcc, tlmm, cci, rsc, csiphy, csid, csidWrapper, vfe, smmu;
    uint8_t *cmdDb;
    QcomRscLayout layout;
    bool rscReady;
    uint32_t gccAhbOrig, gccXoOrig, gccHfOrig;
    bool gccAhbEnabled, gccXoEnabled, gccHfEnabled;
    uint32_t gdscOrig, gdscCfgOrig;
    bool titanOn, ifeOn;
    uint32_t gdscClkOrig, cpasOrig, camnocOrig, cci0Orig, mclkOrig; bool gdscClkEnabled, cpasEnabled, camnocEnabled, cci0Enabled, mclkEnabled;
    bool ldoc1Enabled;
    bool lensVddEnabled, lensUp;
    bool mxcVoted, mmcxVoted;
    uint32_t mxcLevel, mmcxLevel;
    uint32_t pinAvddCfg, pinDvddCfg, pinResetCfg, pinMclkCfg;
    uint32_t pinAvddIo, pinDvddIo, pinResetIo, pinMclkIo;
    uint32_t pinSdaCfg[2], pinSclCfg[2], pinSdaIo[2], pinSclIo[2];
    bool pinsSaved;
    bool cciReady, hwUp, streamClocks, sensorUp;
    uint64_t startTicks;
};

CameraState gCamera;
IORecursiveLock *gCciLock;

// Capture DMA: two 32-bit physical ping-pong buffers (Linux camss uses a 32-bit DMA mask on SM8475).
struct DmaBuffer {
    IOBufferMemoryDescriptor *desc;
    IOMemoryMap *map;
    uint8_t *va;
    uint64_t pa;
    uint32_t iova;
    uint32_t bytes;
    bool ready;
};
DmaBuffer gDma[2];
IOBufferMemoryDescriptor *gDmaTableDesc;
void *gDmaTableVa;
liuqin_camera_smmu::iova::Window gDmaWindow;
liuqin_camera_smmu::iova::Plan gSmmuPlan;

inline uint32_t rd32(volatile uint8_t *base, uint32_t off) {return *reinterpret_cast<volatile uint32_t *>(base + off);}
inline void wr32(volatile uint8_t *base, uint32_t off, uint32_t value)
{
    *reinterpret_cast<volatile uint32_t *>(base + off) = value;
    __asm__ volatile("dsb sy" ::: "memory");
}
inline void dsbSy() {__asm__ volatile("dsb sy" ::: "memory");}
inline void dcacheCleanInv(void *addr, uint64_t bytes)
{
    if (!addr || !bytes) return;
    uint64_t ctr = 0;
    __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
    const uint64_t line = 4ull << ((ctr >> 16) & 15u);
    uintptr_t p = reinterpret_cast<uintptr_t>(addr) & ~(line - 1ull), end = reinterpret_cast<uintptr_t>(addr) + bytes;
    for (; p < end; p += line) __asm__ volatile("dc civac, %0" ::"r"(p) : "memory");
    dsbSy();
}
inline void dcacheInval(void *addr, uint64_t bytes)
{
    if (!addr || !bytes) return;
    uint64_t ctr = 0;
    __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
    const uint64_t line = 4ull << ((ctr >> 16) & 15u);
    uintptr_t p = reinterpret_cast<uintptr_t>(addr) & ~(line - 1ull), end = reinterpret_cast<uintptr_t>(addr) + bytes;
    for (; p < end; p += line) __asm__ volatile("dc ivac, %0" ::"r"(p) : "memory");
    dsbSy();
}

bool mapWindow(Window &w, uint64_t base, uint64_t bytes)
{
    w.map = nullptr; w.va = nullptr;
    IODeviceMemory *m = IODeviceMemory::withRange(base, bytes);
    if (!m) return false;
    w.map = m->map(kIOMapAnywhere | kIOMapInhibitCache);
    m->release();
    if (!w.map) return false;
    w.va = reinterpret_cast<volatile uint8_t *>(w.map->getVirtualAddress());
    return w.va != nullptr;
}

void setStage(int32_t stage) {native_camera_stats[CamStage] = (uint32_t)stage;}
void setFlag(uint32_t bit) {native_camera_stats[CamFlags] |= bit;}
void clearFlag(uint32_t bit) {native_camera_stats[CamFlags] &= ~bit;}
void setError(uint32_t error) {native_camera_stats[CamError] = error;}

// Diagnostic: print the previous run's stored kernel log (uFS BootLog window) camera/panic lines and tail to the
// live USB log after a reset. The copy is made by BootLog before this run's writer starts; layout: 4096-byte prefix,
// then block 0 (header) and blocks 1..32 (128 KiB message area as a linear buffer or stream ring).

struct PrevLogHeader {
    char magic[8];
    uint32_t version, header_bytes;
    uint64_t boot_id, first_lba;
    uint32_t window_blocks, msg_first, msg_blocks, msg_bytes, slot_first, slot_blocks, slot_count, slots_written;
    uint32_t uptime_s, rounds, write_errors, gpt_open, gpt_last, state;
    char tag[32];
    uint32_t export_first, export_blocks, export_bytes, export_generation;
    uint32_t export_below;
    uint32_t diag_first, diag_bytes;
    uint32_t msg_mode, msg_resyncs, msg_head_lo, msg_head_hi;
};

extern int gCamTest;

bool lineHas(const char *line, const char *needle)
{
    const size_t n = strlen(needle);
    if (!n) return true;
    for (const char *p = line; *p; ++p)
        if (!strncmp(p, needle, n)) return true;
    return false;
}

bool prevLineInteresting(const char *line)
{
    if (gCamTest) {
        static const char *const keys[] = {
            "liuqin camera", "SMMU", "fault", "Fault", "panic", "Panic", "Exception", "watchdog",
            "backtrace", "Backtrace", "Fatal", "fatal",
        };
        for (const char *k : keys) if (lineHas(line, k)) return true;
        return false;
    }
    static const char *const keys[] = {
        "liuqin camera", "[cam", "panic", "Panic", "SMMU", "smmu", "fault", "Fault", "watchdog",
        "csid", "CSID", "vfe", "VFE", "camcc", "CAMCC", "cci", "CCI", "mclk", "MCLK", "ARM64",
        "Exception", "ESR", "FAR", "PC=", "kernel", "Kernel", "backtrace", "Backtrace", "Fatal", "fatal",
    };
    for (const char *k : keys) if (lineHas(line, k)) return true;
    return false;
}

void dumpPreviousLog()
{
    for (unsigned i = 0; i < 100 && !boot_log_prev; ++i) IOSleep(10);
    uint8_t *blob = __atomic_load_n(&boot_log_prev, __ATOMIC_ACQUIRE);
    const uint32_t total = boot_log_prev_bytes;
    if (!blob || total < 8192u + 4096u) return;
    if (memcmp(blob, "SHPREV01", 8)) return;
    const PrevLogHeader *h = reinterpret_cast<const PrevLogHeader *>(blob + 4096);
    if (memcmp(h->magic, "SHLOG001", 8)) return;
    constexpr uint32_t kCap = 32u * 4096u;
    const uint8_t *ring = blob + 8192;
    uint32_t length = 0, start = 0;
    if (h->msg_mode == 0) {
        length = h->msg_bytes;
        if (length > kCap) length = kCap;
    } else {
        const uint64_t head = (uint64_t(h->msg_head_hi) << 32) | h->msg_head_lo;
        if (head < kCap) {length = uint32_t(head); start = 0;}
        else {length = kCap; start = uint32_t(head % kCap);}
    }
    if (!length) return;
    IOLog("liuqin camera: prev log version=%u state=%u mode=%u bytes=%u\n", h->version, h->state, h->msg_mode, length);
    auto at = [&](uint32_t i) -> char {
        uint32_t pos = start + i;
        if (pos >= kCap) pos -= kCap;
        return char(ring[pos]);
    };
    char line[512];
    uint32_t n = 0, lineStart = 0;
    auto emit = [&](const char *text, uint32_t len, bool interesting, bool tail) {
        if (!(interesting || tail) || !len) return;
        if (len > 500) len = 500;
        IOLog("[cam prev] %.*s\n", int(len), text);
    };
    for (uint32_t i = 0; i < length; ++i) {
        const char c = at(i);
        if (c == '\n' || c == '\r') {
            if (n) {
                line[n] = 0;
                const bool tail = !gCamTest && lineStart + 24576u >= length;
                emit(line, n, prevLineInteresting(line), tail);
            }
            n = 0;
            lineStart = i + 1;
        } else if (n < sizeof(line) - 1) {
            line[n++] = c;
        } else {
            line[n] = 0;
            const bool tail = !gCamTest && lineStart + 24576u >= length;
            emit(line, n, prevLineInteresting(line), tail);
            n = 0;
            lineStart = i + 1;
        }
    }
    if (n) {line[n] = 0; emit(line, n, prevLineInteresting(line), !gCamTest);}
}

bool waitBits(volatile uint8_t *base, uint32_t off, uint32_t mask, uint32_t wanted, unsigned timeoutUs, unsigned stepUs = 10)
{
    for (unsigned waited = 0;; waited += stepUs) {
        if ((rd32(base, off) & mask) == wanted) return true;
        if (waited >= timeoutUs) return false;
        IODelay(stepUs);
    }
}

uint64_t elapsedMs()
{
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time() - gCamera.startTicks, &ns);
    return ns / 1000000ull;
}

// --------------------------------------------------------------------------------------------------------- RPMh votes
bool rpmhMap()
{
    CameraState &s = gCamera;
    if (s.rscReady) return true;
    if (!s.cmdDb) s.cmdDb = static_cast<uint8_t *>(IOMallocData(kCmdDbBytes));
    if (!s.cmdDb) return false;
    Window db = {};
    if (!mapWindow(db, kCmdDb, kCmdDbBytes) || !mapWindow(s.rsc, kRsc, kRscBytes)) {
        if (db.map) db.map->release();
        return false;
    }
    for (uint32_t i = 0; i < kCmdDbBytes; i += 4) {
        const uint32_t w = rd32(db.va, i);
        memcpy(s.cmdDb + i, &w, 4);
    }
    db.map->release();
    s.layout = qcom_rsc_layout(rd32(s.rsc.va, 0));
    s.rscReady = true;
    return true;
}

bool rpmhSend(const uint32_t *addresses, const uint32_t *values, unsigned count, unsigned *status)
{
    CameraState &s = gCamera;
    if (!s.rscReady || !count || count > 4) return false;
    QcomRpmhWrite writes[20];
    AppsSmmuLock owner;
    if (!owner.ready()) return false;
    const unsigned n = qcom_rpmh_active_request(&s.layout, kRpmhTcs, addresses, values, count, writes, 20);
    if (!n) return false;
    for (unsigned i = 0; i < n; ++i) wr32(s.rsc.va, kRscTcsBlock + writes[i].offset, writes[i].value);
    uint32_t st = 0;
    for (unsigned i = 0; i < 400; ++i) {
        st = rd32(s.rsc.va, kRscTcsBlock + s.layout.tcs_stride * kRpmhTcs + s.layout.status);
        if (st & 1u) break;
        IODelay(50);
    }
    if (status) *status = st;
    const unsigned m = qcom_rpmh_finish(&s.layout, kRpmhTcs, writes, 20);
    for (unsigned i = 0; i < m; ++i) wr32(s.rsc.va, kRscTcsBlock + writes[i].offset, writes[i].value);
    return (st & 1u) != 0;
}

int arcLevel(const QcomRpmhResource &r, uint32_t vlvl)
{
    if (!vlvl) return 0;
    for (unsigned i = 0; i < r.level_count; ++i)
        if (r.levels[i] >= vlvl) return (int)i;
    return -1;
}

bool voteArc(const char *name, uint32_t vlvl, uint32_t *sentLevel)
{
    CameraState &s = gCamera;
    if (!s.cmdDb || !s.rscReady) return false;
    QcomRpmhResource r = {};
    if (qcom_cmd_db_find(s.cmdDb, kCmdDbBytes, name, &r) != QcomRpmhOk) {setError(0x1001); return false;}
    const int level = arcLevel(r, vlvl);
    if (level < 0) {setError(0x1002); return false;}
    const uint32_t data = (uint32_t)level;
    unsigned status = 0;
    if (!rpmhSend(&r.address, &data, 1, &status)) {setError(0x1003); return false;}
    if (sentLevel) *sentLevel = data;
    return true;
}

bool voteLdoc1(bool on)
{
    CameraState &s = gCamera;
    if (!s.cmdDb || !s.rscReady) return false;
    QcomRpmhResource r = {};
    if (qcom_cmd_db_find(s.cmdDb, kCmdDbBytes, "ldoc1", &r) != QcomRpmhOk) {setError(0x1010); return false;}
    unsigned status = 0;
    if (on) {
        const uint32_t addresses[3] = {r.address + 8, r.address, r.address + 4};
        const uint32_t values[3] = {7, 1800, 1};
        if (!rpmhSend(addresses, values, 3, &status)) {setError(0x1011); return false;}
        s.ldoc1Enabled = true;
        native_camera_stats[CamLdoc1] = 0x1800u | 1u;
        native_camera_stats[CamVotes] |= 4u;
        return true;
    }
    const uint32_t address = r.address + 4, value = 0;
    (void)rpmhSend(&address, &value, 1, &status);
    s.ldoc1Enabled = false;
    native_camera_stats[CamLdoc1] = 0;
    native_camera_stats[CamVotes] &= ~4u;
    return true;
}

// PM8350C LDO7 (ldoc7) powers the S5KJN1 module's GT9764 VCM actuator at 3.1 V, as Linux's qtech,liuqin-gt9764 node does.
bool voteLensVdd(bool on)
{
    CameraState &s = gCamera;
    if (!s.cmdDb || !s.rscReady) return false;
    QcomRpmhResource r = {};
    if (qcom_cmd_db_find(s.cmdDb, kCmdDbBytes, "ldoc7", &r) != QcomRpmhOk) {setError(0x1020); return false;}
    unsigned status = 0;
    if (on) {
        const uint32_t addresses[3] = {r.address + 8, r.address, r.address + 4};
        const uint32_t values[3] = {7, 3100, 1};
        if (!rpmhSend(addresses, values, 3, &status)) {setError(0x1021); return false;}
        s.lensVddEnabled = true;
        native_camera_stats[CamVotes] |= 8u;
        return true;
    }
    const uint32_t address = r.address + 4, value = 0;
    (void)rpmhSend(&address, &value, 1, &status);
    s.lensVddEnabled = false;
    native_camera_stats[CamVotes] &= ~8u;
    return true;
}

// ------------------------------------------------------------------------------------------------------------ GCC/CAMCC
bool gccBranchOn(uint32_t off, bool &ours, uint32_t &orig)
{
    Window &gcc = gCamera.gcc;
    orig = rd32(gcc.va, off);
    if ((orig & 1u) && !(orig & kGdscPwrOn)) {ours = false; return true;}
    if (orig & 1u) {ours = false; return true;}
    ours = true;
    wr32(gcc.va, off, orig | 1u);
    if (orig & 2u) return true;   // hardware-gated: idle reads CLK_OFF
    return waitBits(gcc.va, off, kGdscPwrOn, 0, 500, 10);
}

bool camccBranchOn(uint32_t off, uint32_t *origOut = nullptr, bool *oursOut = nullptr)
{
    Window &cc = gCamera.camcc;
    const uint32_t orig = rd32(cc.va, off);
    const bool on = (orig & 1u) && !(orig & kGdscPwrOn);
    if (origOut) *origOut = orig;
    if (oursOut) *oursOut = false;
    if (on) return true;
    wr32(cc.va, off, orig | 1u);
    if (!waitBits(cc.va, off, kGdscPwrOn, 0, 500, 10)) return false;
    if (oursOut) *oursOut = true;
    return true;
}

void camccBranchOff(uint32_t off, uint32_t orig, bool ours)
{
    if (!ours) return;
    Window &cc = gCamera.camcc;
    unsigned waited = 0;
    wr32(cc.va, off, rd32(cc.va, off) & ~1u);
    while (waited < 500 && (rd32(cc.va, off) & kGdscPwrOn)) {IODelay(10); waited += 10;}
    (void)orig;
}

bool rcgSet(uint32_t rcg, uint32_t cfg)
{
    volatile uint8_t *b = gCamera.camcc.va;
    const uint32_t cmd = rd32(b, rcg);
    wr32(b, rcg, cmd | kRcgRootEn);
    if (!waitBits(b, rcg, kRcgRootOff, 0, 500, 1)) return false;
    wr32(b, rcg + kRcgM, 0);
    wr32(b, rcg + kRcgN, 0);
    wr32(b, rcg + kRcgD, 0);
    const uint32_t oldCfg = rd32(b, rcg + kRcgCfg);
    wr32(b, rcg + kRcgCfg, (oldCfg & ~kRcgCfgMask) | cfg);
    wr32(b, rcg, rd32(b, rcg) | kRcgUpdate);
    const bool ok = waitBits(b, rcg, kRcgUpdate, 0, 500, 1);
    wr32(b, rcg, rd32(b, rcg) & ~kRcgRootEn);
    return ok;
}

bool gdscOn(uint32_t gdsc, uint32_t waitValues, bool preserveWaitBits)
{
    volatile uint8_t *b = gCamera.camcc.va;
    const uint32_t v = rd32(b, gdsc);
    if ((v & kGdscPwrOn) && !(v & kGdscCollapse)) return true;
    // Match gdsc.c gdsc_enable: only clear SW_COLLAPSE; keep the firmware's
    // SW_OVERRIDE/HW_CONTROL and transition delay fields.
    uint32_t init = v & ~kGdscCollapse;
    if (!preserveWaitBits) init = (init & ~kGdscWaitMask) | waitValues;
    wr32(b, gdsc, init);
    if (!waitBits(b, gdsc, kGdscPwrOn, kGdscPwrOn, 20000, 50)) return false;
    IODelay(1);
    wr32(b, gdsc, rd32(b, gdsc) | kGdscRetainFf);
    return true;
}

bool titanTopOn()
{
    CameraState &s = gCamera;
    volatile uint8_t *b = s.camcc.va;
    s.gdscOrig = rd32(b, kGdscTitanTop);
    s.gdscCfgOrig = rd32(b, kGdscTitanTop + kGdscCfg);
    const bool already = (s.gdscOrig & kGdscPwrOn) && !(s.gdscOrig & kGdscCollapse);
    if (!gdscOn(kGdscTitanTop, kGdscWaitValues, false)) {setError(0x1020); return false;}
    s.titanOn = !already;
    native_camera_stats[CamGdsc] = rd32(b, kGdscTitanTop);
    native_camera_stats[CamGdscCfg] = rd32(b, kGdscTitanTop + kGdscCfg);
    return true;
}

bool ifeTopOn()
{
    CameraState &s = gCamera;
    if (s.ifeOn) return true;
    IOLog("liuqin camera: ife gdsc enter\n");
    IOSleep(40);
    const uint32_t before = rd32(s.camcc.va, kGdscIfe0), beforeCfg = rd32(s.camcc.va, kGdscIfe0 + kGdscCfg);
    IOLog("liuqin camera: ife gdsc before=%x cfg=%x\n", before, beforeCfg);
    IOSleep(40);
    if (!gdscOn(kGdscIfe0, 0, true)) {setError(0x1021); return false;}
    const uint32_t after = rd32(s.camcc.va, kGdscIfe0), afterCfg = rd32(s.camcc.va, kGdscIfe0 + kGdscCfg);
    IOLog("liuqin camera: ife gdsc after=%x cfg=%x\n", after, afterCfg);
    IOSleep(20);
    s.ifeOn = true;
    return true;
}

bool pllOn(uint32_t base, uint32_t lVal, uint32_t alpha, uint32_t userCtl)
{
    volatile uint8_t *b = gCamera.camcc.va;
    const uint32_t mode = rd32(b, base + 0x00);
    const uint32_t opmode = rd32(b, base + 0x04);
    IOLog("liuqin camera: pll %x begin mode=%x opmode=%x l=%x a=%x u=%x\n", base, mode, opmode, lVal, alpha, userCtl);
    IOSleep(40);
    if ((mode & (1u << 31)) && (mode & 1u) && (opmode & 1u)) {
        IOLog("liuqin camera: pll %x already running\n", base);
        IOSleep(30);
        return true;
    }
    // Linux clk_lucid_ole_pll_configure / alpha_pll_lucid_evo_enable order.
    wr32(b, base + 0x04, 0u);
    if (mode & (4u | 1u)) wr32(b, base + 0x00, mode & ~(4u | 1u));
    IOLog("liuqin camera: pll %x reset asserted\n", base);
    IOSleep(20);
    wr32(b, base + 0x10, lVal | (0x44u << 16) | (0x44u << 24));
    wr32(b, base + 0x14, alpha);
    wr32(b, base + 0x20, 0x20485699u);
    wr32(b, base + 0x24, 0x00182261u);
    wr32(b, base + 0x28, 0x82aa299cu);
    wr32(b, base + 0x18, userCtl);
    wr32(b, base + 0x1c, 0x00000005u);
    wr32(b, base + 0x30, 0x00000003u);
    wr32(b, base + 0x34, 0x00009000u);
    wr32(b, base + 0x38, 0x00000034u);
    IOLog("liuqin camera: pll %x config written\n", base);
    IOSleep(20);
    wr32(b, base + 0x04, 0u);
    wr32(b, base + 0x00, rd32(b, base + 0x00) | 4u);
    IOLog("liuqin camera: pll %x reset released\n", base);
    IOSleep(20);
    wr32(b, base + 0x04, 1u);
    IOLog("liuqin camera: pll %x run set\n", base);
    IOSleep(20);
    if (!waitBits(b, base + 0x00, 1u << 31, 1u << 31, 1500, 1)) {
        IOLog("liuqin camera: pll %x lock timeout mode=%x opmode=%x\n", base, rd32(b, base), rd32(b, base + 0x04));
        IOSleep(30);
        return false;
    }
    IOLog("liuqin camera: pll %x locked mode=%x\n", base, rd32(b, base));
    IOSleep(30);
    wr32(b, base + 0x18, rd32(b, base + 0x18) | 7u);
    IOLog("liuqin camera: pll %x outmask set user=%x\n", base, rd32(b, base + 0x18));
    IOSleep(30);
    wr32(b, base + 0x00, rd32(b, base + 0x00) | 1u);
    IOLog("liuqin camera: pll %x outctrl set mode=%x\n", base, rd32(b, base));
    IOSleep(40);
    return true;
}

// --------------------------------------------------------------------------------------------------------------- TLMM
uint32_t pinCfgAddr(unsigned gpio) {return kTlmmStride * gpio;}
uint32_t pinIoAddr(unsigned gpio) {return kTlmmStride * gpio + 4;}

void savePin(unsigned gpio, uint32_t &cfg, uint32_t &io)
{
    cfg = rd32(gCamera.tlmm.va, pinCfgAddr(gpio));
    io = rd32(gCamera.tlmm.va, pinIoAddr(gpio));
}

uint32_t pinCfgBase(uint32_t found, unsigned function, unsigned driveMa, unsigned pull, bool output)
{
    uint32_t cfg = found & ~(kPinPullMask | kPinFuncMask | kPinDrvMask | kPinOe | kPinEgpioEnable);
    cfg |= (uint32_t(function) << kPinFuncShift) | (((driveMa / 2u) - 1u) << kPinDrvShift) | (pull & kPinPullMask);
    if (found & kPinEgpioPresent) cfg |= kPinEgpioEnable;
    if (output) cfg |= kPinOe;
    return cfg;
}

void pinOutput(unsigned gpio, uint32_t found, bool high, unsigned driveMa)
{
    wr32(gCamera.tlmm.va, pinIoAddr(gpio), high ? kPinOut : 0);
    wr32(gCamera.tlmm.va, pinCfgAddr(gpio), pinCfgBase(found, kFuncGpio, driveMa, 0, true));
}

void pinFunction(unsigned gpio, uint32_t found, unsigned function, unsigned driveMa, unsigned pull)
{
    wr32(gCamera.tlmm.va, pinCfgAddr(gpio), pinCfgBase(found, function, driveMa, pull, false));
}

void savePins()
{
    CameraState &s = gCamera;
    savePin(kPinAvdd, s.pinAvddCfg, s.pinAvddIo);
    savePin(kPinDvdd, s.pinDvddCfg, s.pinDvddIo);
    savePin(kPinReset, s.pinResetCfg, s.pinResetIo);
    savePin(kPinMclk, s.pinMclkCfg, s.pinMclkIo);
    for (unsigned i = 0; i < 2; ++i) {
        savePin(kPinCciSda[i], s.pinSdaCfg[i], s.pinSdaIo[i]);
        savePin(kPinCciScl[i], s.pinSclCfg[i], s.pinSclIo[i]);
    }
    s.pinsSaved = true;
}

void restorePins()
{
    CameraState &s = gCamera;
    if (!s.pinsSaved || !s.tlmm.va) return;
    wr32(s.tlmm.va, pinIoAddr(kPinMclk), s.pinMclkIo);
    wr32(s.tlmm.va, pinCfgAddr(kPinMclk), s.pinMclkCfg);
    for (unsigned i = 0; i < 2; ++i) {
        wr32(s.tlmm.va, pinIoAddr(kPinCciSda[i]), s.pinSdaIo[i]);
        wr32(s.tlmm.va, pinCfgAddr(kPinCciSda[i]), s.pinSdaCfg[i]);
        wr32(s.tlmm.va, pinIoAddr(kPinCciScl[i]), s.pinSclIo[i]);
        wr32(s.tlmm.va, pinCfgAddr(kPinCciScl[i]), s.pinSclCfg[i]);
    }
    wr32(s.tlmm.va, pinIoAddr(kPinAvdd), s.pinAvddIo);
    wr32(s.tlmm.va, pinCfgAddr(kPinAvdd), s.pinAvddCfg);
    wr32(s.tlmm.va, pinIoAddr(kPinDvdd), s.pinDvddIo);
    wr32(s.tlmm.va, pinCfgAddr(kPinDvdd), s.pinDvddCfg);
    wr32(s.tlmm.va, pinIoAddr(kPinReset), s.pinResetIo);
    wr32(s.tlmm.va, pinCfgAddr(kPinReset), s.pinResetCfg);
}

// ---------------------------------------------------------------------------------------------------------------- CCI
void cciClearIrq(Window &cci, uint32_t bits)
{
    wr32(cci.va, kCciIrqClear, bits);
    wr32(cci.va, kCciIrqGlobalClear, 1);
}

bool cciWaitDone(Window &cci, uint32_t doneBit)
{
    for (unsigned waited = 0;; waited += 10) {
        const uint32_t status = rd32(cci.va, kCciIrqStatus);
        native_camera_stats[CamCciStatus] = status;
        if (status & (doneBit | cciErrors(kCciMaster))) {
            const bool ok = (status & doneBit) && !(status & cciErrors(kCciMaster));
            cciClearIrq(cci, status);
            return ok;
        }
        if (waited >= kCcioTimeoutUs) return false;
        IODelay(10);
    }
}

bool cciRun(Window &cci, unsigned q, uint32_t doneBit)
{
    const uint32_t count = rd32(cci.va, cciCurCount(kCciMaster, q));
    if (!count) {setError(q ? 0x4035u : 0x4031u); return false;}
    wr32(cci.va, cciExecCount(kCciMaster, q), count);
    wr32(cci.va, kCciQueueStart, 1u << (2 * kCciMaster + q));
    if (!cciWaitDone(cci, doneBit)) {
        setError(native_camera_stats[CamCciStatus] ? (q ? 0x4036u : 0x4032u) : (q ? 0x4037u : 0x4033u));
        return false;
    }
    return true;
}

bool cciInit()
{
    Window &cci = gCamera.cci;
    IOLog("liuqin camera: cci init enter\n");
    native_camera_stats[CamCciVersion] = rd32(cci.va, kCciHwVersion);
    IOLog("liuqin camera: cci init ver=%x\n", native_camera_stats[CamCciVersion]);
    cciClearIrq(cci, 0xffffffffu);
    IOLog("liuqin camera: cci init irq cleared\n");
    wr32(cci.va, kCciResetCmd, kCciResetAll);
    IOLog("liuqin camera: cci init reset cmd\n");
    if (!waitBits(cci.va, kCciIrqStatus, kCciRstDone, kCciRstDone, kCcioTimeoutUs, 10)) {
        IOLog("liuqin camera: cci init reset timeout status=%x\n", rd32(cci.va, kCciIrqStatus));
        setError(0x1030);
        gCamera.cciReady = false;
        return false;
    }
    IOLog("liuqin camera: cci init reset done\n");
    cciClearIrq(cci, rd32(cci.va, kCciIrqStatus));
    // The controller reset clears CCI_IRQ_MASK_0, so arm the master-1 completion/error bits only afterwards.
    const uint32_t mask = cciRdDone(kCciMaster) | cciQReport(kCciMaster, 0) | cciQReport(kCciMaster, 1) |
                          kCciRstDone | (1u << (25 + kCciMaster)) | cciErrors(kCciMaster);
    wr32(cci.va, kCciIrqMask, mask);
    wr32(cci.va, cciSclCtl(kCciMaster), uint32_t(kCciThigh) << 16 | kCciTlow);
    wr32(cci.va, cciSdaCtl0(kCciMaster), uint32_t(kCciTsuSto) << 16 | kCciTsuSta);
    wr32(cci.va, cciSdaCtl1(kCciMaster), uint32_t(kCciThdDat) << 16 | kCciThdSta);
    wr32(cci.va, cciSdaCtl2(kCciMaster), kCciTbuf);
    wr32(cci.va, cciMiscCtl(kCciMaster), uint32_t(kCciTrdhld) << 4 | kCciTsp);
    gCamera.cciReady = true;
    IOLog("liuqin camera: cci init done\n");
    return true;
}

void cciStatTransfers() {native_camera_stats[CamCciTransfers] = native_camera_stats[CamCciTransfers] + 1;}
void cciStatFailure() {native_camera_stats[CamCciFailures] = native_camera_stats[CamCciFailures] + 1;}

bool cciWriteBytesUnlocked(uint8_t address, const uint8_t *bytes, unsigned count)
{
    if (!gCamera.cciReady || !bytes || !count || count > 4) {cciStatFailure(); return false;}
    Window &cci = gCamera.cci;
    cciStatTransfers();
    if (rd32(cci.va, cciCurCount(kCciMaster, 0))) {setError(0x4030u); cciStatFailure(); return false;}
    wr32(cci.va, cciLoad(kCciMaster, 0), kCciSetParam | uint32_t(address & 0x7f) << 4);
    uint8_t buf[6] = {};
    buf[0] = uint8_t(kCciWrite | (count << 4));
    for (unsigned i = 0; i < count; ++i) buf[1 + i] = bytes[i];
    for (unsigned i = 0; i < 1 + count; i += 4) {
        uint32_t word = 0;
        for (unsigned k = 0; k < 4 && i + k < 1 + count; ++k) word |= uint32_t(buf[i + k]) << (8 * k);
        wr32(cci.va, cciLoad(kCciMaster, 0), word);
    }
    wr32(cci.va, cciLoad(kCciMaster, 0), kCciReport | kCciReportIrq);
    if (!cciRun(cci, 0, cciQReport(kCciMaster, 0))) {cciStatFailure(); return false;}
    return true;
}

bool cciWriteBytes(uint8_t address, const uint8_t *bytes, unsigned count)
{
    if (gCciLock) IORecursiveLockLock(gCciLock);
    const bool ok = cciWriteBytesUnlocked(address, bytes, count);
    if (gCciLock) IORecursiveLockUnlock(gCciLock);
    return ok;
}

bool cciWriteReg(uint16_t reg, uint16_t value, unsigned nbytes)
{
    uint8_t bytes[4];
    bytes[0] = uint8_t(reg >> 8); bytes[1] = uint8_t(reg & 0xff);
    if (nbytes == 1) {bytes[2] = uint8_t(value & 0xff); return cciWriteBytes(kCameraSensorAddress, bytes, 3);}
    if (nbytes == 2) {bytes[2] = uint8_t(value >> 8); bytes[3] = uint8_t(value & 0xff); return cciWriteBytes(kCameraSensorAddress, bytes, 4);}
    cciStatFailure();
    return false;
}

// The GT9764 on CCI0 master 1 uses 8-bit register addresses (register 0x03 takes the 16-bit DAC value, MSB first).
bool cciWriteReg8(uint8_t address, uint8_t reg, uint16_t value, unsigned nbytes)
{
    uint8_t bytes[4];
    bytes[0] = reg;
    if (nbytes == 1) {bytes[1] = uint8_t(value & 0xff); return cciWriteBytes(address, bytes, 2);}
    if (nbytes == 2) {bytes[1] = uint8_t(value >> 8); bytes[2] = uint8_t(value & 0xff); return cciWriteBytes(address, bytes, 3);}
    cciStatFailure();
    return false;
}

bool cciReadReg8BytesUnlocked(uint8_t address, uint8_t reg, uint8_t *out, unsigned count)
{
    Window &cci = gCamera.cci;
    if (!gCamera.cciReady || !out || !count || count > 2) return false;
    if (!cciWriteBytesUnlocked(address, &reg, 1)) return false;
    cciStatTransfers();
    if (rd32(cci.va, cciCurCount(kCciMaster, 1))) {setError(0x4044u); cciStatFailure(); return false;}
    wr32(cci.va, cciLoad(kCciMaster, 1), kCciSetParam | uint32_t(address & 0x7f) << 4);
    wr32(cci.va, cciLoad(kCciMaster, 1), kCciRead | (count << 4));
    if (!cciRun(cci, 1, cciRdDone(kCciMaster))) {cciStatFailure(); return false;}
    const uint32_t words = rd32(cci.va, cciReadLevel(kCciMaster));
    if (words != 1) {
        for (uint32_t i = 0; i < words && i < 8; ++i) (void)rd32(cci.va, cciReadData(kCciMaster));
        cciStatFailure();
        setError(0x1031);
        return false;
    }
    const uint32_t value = rd32(cci.va, cciReadData(kCciMaster));
    out[0] = uint8_t(value >> 8);
    if (count > 1) out[1] = uint8_t(value >> 16);
    return true;
}

bool cciReadReg8Bytes(uint8_t address, uint8_t reg, uint8_t *out, unsigned count)
{
    if (gCciLock) IORecursiveLockLock(gCciLock);
    const bool ok = cciReadReg8BytesUnlocked(address, reg, out, count);
    if (gCciLock) IORecursiveLockUnlock(gCciLock);
    return ok;
}

bool cciReadRegUnlocked(uint16_t reg, uint16_t *out)
{
    Window &cci = gCamera.cci;
    if (!gCamera.cciReady || !out) return false;
    uint8_t rb[2] = {uint8_t(reg >> 8), uint8_t(reg & 0xff)};
    if (!cciWriteBytes(kCameraSensorAddress, rb, 2)) return false;
    cciStatTransfers();
    if (rd32(cci.va, cciCurCount(kCciMaster, 1))) {setError(0x4034u); cciStatFailure(); return false;}
    wr32(cci.va, cciLoad(kCciMaster, 1), kCciSetParam | uint32_t(kCameraSensorAddress & 0x7f) << 4);
    wr32(cci.va, cciLoad(kCciMaster, 1), kCciRead | (2u << 4));
    if (!cciRun(cci, 1, cciRdDone(kCciMaster))) {cciStatFailure(); return false;}
    const uint32_t words = rd32(cci.va, cciReadLevel(kCciMaster));
    if (words != 1) {
        for (uint32_t i = 0; i < words && i < 8; ++i) (void)rd32(cci.va, cciReadData(kCciMaster));
        cciStatFailure();
        setError(0x1031);
        return false;
    }
    const uint32_t value = rd32(cci.va, cciReadData(kCciMaster));
    const uint8_t hi = uint8_t(value >> 8), lo = uint8_t(value >> 16);
    *out = uint16_t((uint16_t(hi) << 8) | lo);
    return true;
}

bool cciReadReg(uint16_t reg, uint16_t *out)
{
    if (gCciLock) IORecursiveLockLock(gCciLock);
    const bool ok = cciReadRegUnlocked(reg, out);
    if (gCciLock) IORecursiveLockUnlock(gCciLock);
    return ok;
}

bool cciWriteTable(const CameraSensorReg *table, unsigned count, unsigned *written)
{
    for (unsigned i = 0; i < count; ++i) {
        if (!cciWriteReg(table[i].reg, table[i].val, table[i].nbytes)) return false;
        if (written) ++*written;
    }
    return true;
}

// --------------------------------------------------------------------------------------------------------- sensor power
bool sensorPowerOn()
{
    CameraState &s = gCamera;
    if (s.sensorUp) return true;
    if (!s.tlmm.va || !s.pinsSaved) {setError(0x3001); return false;}
    IOLog("liuqin camera: sensor power begin\n");
    IOSleep(30);
    setStage(20);
    pinOutput(kPinReset, s.pinResetCfg, false, 4);
    pinOutput(kPinAvdd, s.pinAvddCfg, false, 2);
    pinOutput(kPinDvdd, s.pinDvddCfg, false, 2);
    pinFunction(kPinMclk, s.pinMclkCfg, kFuncCamMclk, 4, 0);
    setStage(21);
    pinOutput(kPinDvdd, s.pinDvddCfg, true, 2);
    IOSleep(2);
    pinOutput(kPinAvdd, s.pinAvddCfg, true, 2);
    IOSleep(1);
    IOLog("liuqin camera: sensor power rails on, ldoc1\n");
    IOSleep(20);
    if (!voteLdoc1(true)) {setError(0x3011); IOLog("liuqin camera: sensor power ldoc1 failed\n"); IOSleep(20); return false;}
    setFlag(kFlagRails);
    IOSleep(1);
    s.mclkOrig = rd32(s.camcc.va, kCcMclk2);
    s.mclkEnabled = false;
    if (!camccBranchOn(kCcMclk2, nullptr, &s.mclkEnabled)) {setError(0x3010); IOLog("liuqin camera: sensor power mclk failed\n"); IOSleep(20); return false;}
    native_camera_stats[CamMclkBranch] = rd32(s.camcc.va, kCcMclk2);
    setFlag(kFlagMclk);
    IOSleep(1);
    IOLog("liuqin camera: sensor power mclk on br=%x\n", rd32(s.camcc.va, kCcMclk2));
    IOSleep(20);
    setStage(22);
    pinOutput(kPinReset, s.pinResetCfg, true, 4);
    setFlag(kFlagResetHigh);
    native_camera_stats[CamPinState] = (rd32(s.tlmm.va, pinIoAddr(kPinReset)) & kPinOut) ? 1u : 0u;
    for (unsigned i = 0; i < 2; ++i) {
        pinFunction(kPinCciSda[i], s.pinSdaCfg[i], kFuncCciI2c, 2, 3);
        pinFunction(kPinCciScl[i], s.pinSclCfg[i], kFuncCciI2c, 2, 3);
    }
    IOSleep(12);
    s.sensorUp = true;
    IOLog("liuqin camera: sensor power done\n");
    IOSleep(20);
    return true;
}

void sensorPowerOff()
{
    CameraState &s = gCamera;
    if (s.tlmm.va) {
        pinOutput(kPinReset, s.pinResetCfg, false, 4);
        clearFlag(kFlagResetHigh);
    }
    if (s.camcc.va && s.mclkEnabled) {
        camccBranchOff(kCcMclk2, s.mclkOrig, s.mclkEnabled);
        s.mclkEnabled = false;
        clearFlag(kFlagMclk);
    }
    if (s.tlmm.va) {
        pinOutput(kPinAvdd, s.pinAvddCfg, false, 2);
        pinOutput(kPinDvdd, s.pinDvddCfg, false, 2);
    }
    if (s.ldoc1Enabled && s.rscReady) (void)voteLdoc1(false);
    clearFlag(kFlagRails);
    restorePins();
    setFlag(kFlagRestored);
    s.sensorUp = false;
}

// ---------------------------------------------------------------------------------------------------------- clock bring-up
bool mapCameraWindows()
{
    CameraState &s = gCamera;
    return mapWindow(s.gcc, kGcc, kGccBytes) && mapWindow(s.camcc, kCamCc, kCamCcBytes) &&
           mapWindow(s.tlmm, kTlmm, kTlmmBytes) && mapWindow(s.cci, kCci0, kCci0Bytes) &&
           mapWindow(s.csiphy, kCsiphy3, kCsiphyBytes) && mapWindow(s.csid, kCsid0, kCsidBytes) &&
           mapWindow(s.csidWrapper, kCsidWrapper, kCsidWrapperBytes) && mapWindow(s.vfe, kVfe0, kVfeBytes);
}

bool bringUpClocksAndGcc()
{
    CameraState &s = gCamera;
    setStage(10);
    IOLog("liuqin camera: probe clocks begin\n");
    IOSleep(30);
    if (!mapCameraWindows()) {setError(0x2001); IOLog("liuqin camera: probe clocks map failed\n"); IOSleep(20); return false;}
    IOLog("liuqin camera: probe clocks mapped\n");
    IOSleep(20);
    savePins();
    setStage(11);
    if (!rpmhMap()) {setError(0x2002); IOLog("liuqin camera: probe rpmh map failed\n"); IOSleep(20); return false;}
    IOLog("liuqin camera: probe rpmh mapped\n");
    IOSleep(20);
    if (!voteArc("mxc.lvl", kVoteLowSvs, &s.mxcLevel)) {IOLog("liuqin camera: probe vote mxc failed err=0x%x\n", native_camera_stats[CamError]); IOSleep(20); return false;}
    s.mxcVoted = true;
    if (!voteArc("mmcx.lvl", kVoteLowSvs, &s.mmcxLevel)) {IOLog("liuqin camera: probe vote mmcx failed err=0x%x\n", native_camera_stats[CamError]); IOSleep(20); return false;}
    s.mmcxVoted = true;
    IOLog("liuqin camera: probe votes ok\n");
    IOSleep(20);
    native_camera_stats[CamMxcLevel] = s.mxcLevel;
    native_camera_stats[CamMmcxLevel] = s.mmcxLevel;
    native_camera_stats[CamVotes] = 0x3;
    setFlag(kFlagVotes);
    setStage(12);
    if (!gccBranchOn(kGccCameraAhb, s.gccAhbEnabled, s.gccAhbOrig)) {setError(0x2010); return false;}
    if (!gccBranchOn(kGccCameraXo, s.gccXoEnabled, s.gccXoOrig)) {setError(0x2011); return false;}
    native_camera_stats[CamGccAhb] = rd32(s.gcc.va, kGccCameraAhb);
    native_camera_stats[CamGccXo] = rd32(s.gcc.va, kGccCameraXo);
    setFlag(kFlagGcc);
    IOLog("liuqin camera: probe gcc ok ahb=%x xo=%x\n", rd32(s.gcc.va, kGccCameraAhb), rd32(s.gcc.va, kGccCameraXo));
    IOSleep(20);
    setStage(13);
    if (!camccBranchOn(kCcGdscClk, &s.gdscClkOrig, &s.gdscClkEnabled)) {setError(0x2020); IOLog("liuqin camera: probe gdsc clk branch failed\n"); IOSleep(20); return false;}
    if (!camccBranchOn(kCcCoreAhb)) {setError(0x2021); IOLog("liuqin camera: probe core ahb branch failed\n"); IOSleep(20); return false;}
    setFlag(kFlagGdscClk);
    IOLog("liuqin camera: probe camcc branches ok\n");
    IOSleep(20);
    setStage(14);
    if (!titanTopOn()) {setError(0x1020); IOLog("liuqin camera: probe titan gdsc failed gdsc=%x\n", rd32(s.camcc.va, kGdscTitanTop)); IOSleep(20); return false;}
    IOLog("liuqin camera: probe titan gdsc ok gdsc=%x\n", rd32(s.camcc.va, kGdscTitanTop));
    IOSleep(20);
    setFlag(kFlagTitan);
    setStage(15);
    if (!rcgSet(kCcSlowAhbRcg, 1u) ||
        !rcgSet(kCcCamnocAxiRcg, kRcgHwCtrl | 1u) ||
        !rcgSet(kCcCci0Rcg, kRcgHwCtrl | 1u) ||
        !rcgSet(kCcMclk2Rcg, kRcgHwCtrl | 1u)) {setError(0x2030); IOLog("liuqin camera: probe rcg failed\n"); IOSleep(20); return false;}
    IOLog("liuqin camera: probe rcgs ok\n");
    IOSleep(20);
    if (!camccBranchOn(kCcCpasAhb, &s.cpasOrig, &s.cpasEnabled)) {setError(0x2031); IOLog("liuqin camera: probe cpas ahb branch failed\n"); IOSleep(20); return false;}
    if (!camccBranchOn(kCcCamnocAxi, &s.camnocOrig, &s.camnocEnabled)) {setError(0x2032); IOLog("liuqin camera: probe camnoc branch failed\n"); IOSleep(20); return false;}
    if (!camccBranchOn(kCcCci0, &s.cci0Orig, &s.cci0Enabled)) {setError(0x2033); IOLog("liuqin camera: probe cci0 branch failed\n"); IOSleep(20); return false;}
    IOLog("liuqin camera: probe clocks done cci=%x\n", rd32(s.camcc.va, kCcCci0));
    IOSleep(20);
    native_camera_stats[CamCciBranch] = rd32(s.camcc.va, kCcCci0);
    setFlag(kFlagClocks);
    s.hwUp = true;
    return true;
}

bool ensureStreamingClocks()
{
    CameraState &s = gCamera;
    if (!s.hwUp) {setError(0x2100); return false;}
    if (s.streamClocks) return true;
    setStage(50);
    IOLog("liuqin camera: stream clocks begin\n");
    IOSleep(40);
    // Linux camss enables the IFE0 power domain before the camera clocks.
    if (!ifeTopOn()) {setError(0x2104); IOLog("liuqin camera: stream clocks ife gdsc failed err=0x2104\n"); IOSleep(30); return false;}
    IOLog("liuqin camera: stream clocks ife gdsc ok gdsc=%x\n", rd32(s.camcc.va, kGdscIfe0));
    IOSleep(40);
    if (!gccBranchOn(kGccCameraHfAxi, s.gccHfEnabled, s.gccHfOrig)) {setError(0x2101); IOLog("liuqin camera: stream clocks hf_axi failed err=0x2101\n"); IOSleep(30); return false;}
    IOLog("liuqin camera: stream clocks hf_axi ok\n");
    IOSleep(40);
    if (!pllOn(0x0000, 0x3e, 0x8000, 0x8400)) {setError(0x2102); IOLog("liuqin camera: stream clocks pll0 failed err=0x2102 mode=%x opmode=%x\n", rd32(s.camcc.va, 0), rd32(s.camcc.va, 4)); IOSleep(30); return false;}
    IOLog("liuqin camera: stream clocks pll0 ok mode=%x\n", rd32(s.camcc.va, 0));
    IOSleep(20);
    if (!pllOn(0x3000, 0x2d, 0x0000, 0x0400)) {setError(0x2103); IOLog("liuqin camera: stream clocks pll3 failed err=0x2103 mode=%x opmode=%x\n", rd32(s.camcc.va, 0x3000), rd32(s.camcc.va, 0x3004)); IOSleep(30); return false;}
    IOLog("liuqin camera: stream clocks pll3 ok mode=%x\n", rd32(s.camcc.va, 0x3000));
    IOSleep(20);
    if (!rcgSet(kCcFastAhbRcg, kRcgHwCtrl | (1u << 8) | 7u) ||
        !rcgSet(kCcCamnocAxiRcg, kRcgHwCtrl | (2u << 8) | 3u) ||
        !rcgSet(kCcCphyRxRcg, kRcgHwCtrl | (1u << 8) | 5u) ||
        !rcgSet(kCcCsidRcg, kRcgHwCtrl | (1u << 8) | 5u) ||
        !rcgSet(kCcCsi3TimerRcg, kRcgHwCtrl | (3u << 8) | 1u) ||
        !rcgSet(kCcIfe0Rcg, kRcgHwCtrl | (6u << 8) | 1u)) {
        setError(0x2105);
        IOLog("liuqin camera: stream clocks rcg failed fast=%x/%x camnoc=%x/%x cphy=%x/%x csid=%x/%x timer=%x/%x ife=%x/%x\n",
              rd32(s.camcc.va, kCcFastAhbRcg), rd32(s.camcc.va, kCcFastAhbRcg + kRcgCfg),
              rd32(s.camcc.va, kCcCamnocAxiRcg), rd32(s.camcc.va, kCcCamnocAxiRcg + kRcgCfg),
              rd32(s.camcc.va, kCcCphyRxRcg), rd32(s.camcc.va, kCcCphyRxRcg + kRcgCfg),
              rd32(s.camcc.va, kCcCsidRcg), rd32(s.camcc.va, kCcCsidRcg + kRcgCfg),
              rd32(s.camcc.va, kCcCsi3TimerRcg), rd32(s.camcc.va, kCcCsi3TimerRcg + kRcgCfg),
              rd32(s.camcc.va, kCcIfe0Rcg), rd32(s.camcc.va, kCcIfe0Rcg + kRcgCfg));
        return false;
    }
    IOLog("liuqin camera: stream clocks rcg ok\n");
    IOSleep(40);
    if (!camccBranchOn(kCcCpasFastAhb) || !camccBranchOn(kCcCpasIfe0) ||
        !camccBranchOn(kCcCsid) || !camccBranchOn(kCcCsidRx) ||
        !camccBranchOn(kCcCsiphy3) || !camccBranchOn(kCcCsi3Timer) ||
        !camccBranchOn(kCcIfe0) || !camccBranchOn(kCcIfe0FastAhb)) {
        setError(0x2106);
        IOLog("liuqin camera: stream clocks branch failed cpasfast=%x cpasife=%x csid=%x rx=%x phy=%x timer=%x ife0=%x ifefast=%x\n",
              rd32(s.camcc.va, kCcCpasFastAhb), rd32(s.camcc.va, kCcCpasIfe0),
              rd32(s.camcc.va, kCcCsid), rd32(s.camcc.va, kCcCsidRx),
              rd32(s.camcc.va, kCcCsiphy3), rd32(s.camcc.va, kCcCsi3Timer),
              rd32(s.camcc.va, kCcIfe0), rd32(s.camcc.va, kCcIfe0FastAhb));
        return false;
    }
    IOLog("liuqin camera: stream clocks branches ok titan=%x ife=%x\n", rd32(s.camcc.va, kGdscTitanTop), rd32(s.camcc.va, kGdscIfe0));
    IOSleep(40);
    native_camera_stats[CamGdsc] = rd32(s.camcc.va, kGdscTitanTop);
    native_camera_stats[CamGdscCfg] = rd32(s.camcc.va, kGdscIfe0);
    setFlag(kFlagStreamClocks);
    s.streamClocks = true;
    return true;
}

// --------------------------------------------------------------------------------------------------- capture hardware
bool csiphyReset()
{
    Window &p = gCamera.csiphy;
    wr32(p.va, csiphyCtrl(0), 1u);
    IODelay(6000);
    wr32(p.va, csiphyCtrl(0), 0u);
    return true;
}

void csiphyEnable()
{
    Window &p = gCamera.csiphy;
    IOLog("liuqin camera: csiphy enable begin ctrl0=%x\n", rd32(p.va, 0x1000));
    IOSleep(30);
    const uint64_t uiPs = (1000000000000ull / kCameraLinkHz) / 2ull;
    const uint64_t settlePs = 85000ull + 6ull * uiPs;
    const uint64_t periodPs = 1000000000000ull / kCsiphyTimerHz;
    const uint32_t raw = uint32_t(settlePs / periodPs);
    const uint8_t settle = raw > 6u ? uint8_t(raw - 6u) : 0u;
    const uint32_t lanes = 0x80u | (1u << 0) | (1u << 2) | (1u << 4) | (1u << 6);   // clock + lanes 0..3
    wr32(p.va, csiphyCtrl(5), lanes);
    wr32(p.va, csiphyCtrl(6), 1u);
    wr32(p.va, csiphyCtrl(7), 2u);
    wr32(p.va, csiphyCtrl(0), 0u);
    for (const CsiphyReg &r : kCsiphySm8450Regs) {
        if (r.type == CSIPHY_PARAM_DNP || r.type == CSIPHY_PARAM_SKEW_CAL) continue;
        const uint32_t val = r.type == CSIPHY_PARAM_SETTLE_CNT_LOWER ? settle : r.val;
        wr32(p.va, r.addr, val);
        if (r.delay_us) IODelay(r.delay_us);
    }
    for (unsigned i = 11; i <= 21; ++i) wr32(p.va, csiphyCtrl(i), 0u);
    IOLog("liuqin camera: csiphy enable done ctrl0=%x ctrl5=%x ctrl6=%x\n", rd32(p.va, 0x1000), rd32(p.va, 0x1014), rd32(p.va, 0x1018));
    IOSleep(30);
}

void csiphyDisable()
{
    Window &p = gCamera.csiphy;
    wr32(p.va, csiphyCtrl(5), 0u);
    wr32(p.va, csiphyCtrl(6), 0u);
}

bool csidReset()
{
    Window &c = gCamera.csid;
    IOLog("liuqin camera: csid reset begin top=%x\n", rd32(c.va, kCsidTopStatus));
    IOSleep(30);
    wr32(c.va, kCsidIrqCmd, 1u);
    wr32(c.va, kCsidResetCfg, kCsidRstCfgValue);
    wr32(c.va, kCsidResetCmd, kCsidRstCmdValue);
    bool done = false;
    for (unsigned waited = 0; waited <= 500; ++waited) {
        if (rd32(c.va, kCsidTopStatus) & kCsidRstDone) {done = true; break;}
        IOSleep(1);
    }
    if (!done) {setError(0x2201); return false;}
    wr32(c.va, kCsidTopClear, kCsidRstDone);
    wr32(c.va, kCsidIrqCmd, 1u);
    wr32(c.va, kCsidBufMask, 0xffffffffu);
    wr32(c.va, kCsidTopMask, 0xffffffffu);
    wr32(c.va, kCsidRdiMask, kCsidRupDone);
    IOLog("liuqin camera: csid reset done top=%x\n", rd32(c.va, kCsidTopStatus));
    IOSleep(30);
    return true;
}

void csidConfigure()
{
    Window &c = gCamera.csid;
    IOLog("liuqin camera: csid configure begin\n");
    IOSleep(30);
    wr32(gCamera.csidWrapper.va, 0u, (1u << 8) | 1u);   // OUTPUT_IFE_EN | INTERNAL_CSID
    const uint32_t cfg0 = (kCsidDecodePayloadOnly << 12) | (kCsidDtRaw10 << 16) | (0u << 22) | (0u << 27);
    const uint32_t cfg1 = (1u << 0) | (1u << 2) | (1u << 4) | (1u << 5) | (1u << 6) | (1u << 7) | (1u << 8) | (1u << 15);
    wr32(c.va, kCsidRdiDropPat, 0u);
    wr32(c.va, kCsidRdiDropPer, 0u);
    wr32(c.va, kCsidRdiCfg0, cfg0);
    wr32(c.va, kCsidRdiCfg1, cfg1);
    wr32(c.va, kCsidRdiSubPat, 1u);
    wr32(c.va, kCsidSubPer, 0u);
    wr32(c.va, kCsidRdiCtrl, 0u);
    wr32(c.va, kCsidRdiCfg0, cfg0 | (1u << 31));
    const uint32_t laneAssign = 0x3210u;
    wr32(c.va, kCsidRxCfg0, (3u << 0) | (laneAssign << 4) | ((3u + 1u) << 20));
    wr32(c.va, kCsidRxCfg1, 1u);
    wr32(c.va, kCsidTopMask, 0u);
    wr32(c.va, kCsidBufMask, 0u);
    wr32(c.va, kCsidRdiMask, 0u);
    wr32(c.va, kCsidRxMask, 0u);
    IOLog("liuqin camera: csid configure done top=%x rxcfg0=%x rdi=%x\n", rd32(c.va, kCsidTopStatus), rd32(c.va, kCsidRxCfg0), rd32(c.va, kCsidRdiCfg0));
    IOSleep(30);
}

void csidRegUpdate() {wr32(gCamera.csid.va, kCsidRegUpdate, kCsidRegUpdateValue);}

void csidStop()
{
    Window &c = gCamera.csid;
    wr32(c.va, kCsidRdiCtrl, 0u);
    wr32(c.va, kCsidRdiCfg0, 0u);
    wr32(c.va, kCsidBufMask, 0u);
    wr32(c.va, kCsidTopMask, 0u);
    wr32(c.va, kCsidRdiMask, 0u);
    wr32(c.va, kCsidRxMask, 0u);
}

bool csidPoll(bool *bufDone)
{
    Window &c = gCamera.csid;
    const uint32_t top = rd32(c.va, kCsidTopStatus), buf = rd32(c.va, kCsidBufStatus),
                   rx = rd32(c.va, kCsidRxStatus), rdi = rd32(c.va, kCsidRdiStatus);
    *bufDone = false;
    if (top | rx | rdi) {
        if (top) gCamLastCsid[0] = top;
        if (rx) gCamLastCsid[2] = rx;
        if (rdi) gCamLastCsid[3] = rdi;
        gCamTopOr |= top; gCamRxOr |= rx; gCamRdiOr |= rdi;
    }
    bool didClear = false;
    if (top) {wr32(c.va, kCsidTopClear, top); didClear = true;}
    if (buf) {
        gCamLastCsid[1] = buf; gCamBufOr |= buf;
        wr32(c.va, kCsidBufClear, buf);
        didClear = true;
        *bufDone = (buf & kCsidBufRdi0) != 0;
    }
    const uint32_t rup = rdi & kCsidRupDone;
    if (rup) {
        wr32(c.va, kCsidRdiClear, rup);
        wr32(c.va, kCsidRegUpdate, 0u);
        didClear = true;
    }
    // Leave line/level informational bits latched: clearing CSID at 1 kHz was unnecessary and
    // may interfere with an active RDI frame. Only frame completion and update completion matter.
    if (didClear) wr32(c.va, kCsidIrqCmd, 1u);
    return *bufDone || didClear;
}

void vfeDisableIrqs()
{
    Window &v = gCamera.vfe;
    for (unsigned n = 0; n < 2; ++n) {
        wr32(v.va, 0xc18u + 4u * n, 0u);
        wr32(v.va, 0x34u + 4u * n, 0u);
    }
}

bool vfeStart(uint64_t addr)
{
    Window &v = gCamera.vfe;
    if (addr == 0 || (addr & 0xffu) || addr + kCameraFrameBytes > kVfeMaxPa) {setError(0x2301); return false;}
    IOLog("liuqin camera: vfe hw read begin\n");
    IOSleep(20);
    const uint32_t hw = rd32(v.va, 0u);
    IOLog("liuqin camera: vfe hw=%x\n", hw);
    IOSleep(20);
    IOLog("liuqin camera: vfe start begin addr=%llx\n", (unsigned long long)addr);
    IOSleep(20);
    vfeDisableIrqs();
    IOLog("liuqin camera: vfe start irqs off\n");
    IOSleep(20);
    // Linux order: the image address is in place before the write master or prefetch runs.
    wr32(v.va, vfeWmReg(kVfeImageAddr), uint32_t(addr));
    IOLog("liuqin camera: vfe start image addr=%x\n", rd32(v.va, vfeWmReg(kVfeImageAddr)));
    IOSleep(20);
    wr32(v.va, vfeWmReg(kVfeCfg0), ((uint32_t)kCameraHeight << 16) | ((uint32_t)kCameraStride >> 4));
    wr32(v.va, vfeWmReg(kVfeCfg1), 0u);
    wr32(v.va, vfeWmReg(kVfeCfg2), kCameraStride);
    wr32(v.va, vfeWmReg(kVfePacker), 0u);
    wr32(v.va, vfeWmReg(kVfeFrameIncr), kCameraStride * kCameraHeight);
    IOLog("liuqin camera: vfe start geometry wrote\n");
    IOSleep(20);
    wr32(v.va, vfeWmReg(kVfePrefetch), 1u);
    wr32(v.va, vfeWmReg(kVfePrefetchMax), 0xffffffffu);
    wr32(v.va, vfeWmReg(kVfeDropPattern), 1u);
    wr32(v.va, vfeWmReg(kVfeDropPeriod), 0u);
    wr32(v.va, vfeWmReg(kVfeIrqPattern), 1u);
    wr32(v.va, vfeWmReg(kVfeIrqPeriod), 0u);
    IOLog("liuqin camera: vfe start prefetch wrote\n");
    IOSleep(20);
    wr32(v.va, vfeWmReg(kVfeCfg), 1u);
    IOLog("liuqin camera: vfe start done cfg=%x addrreg=%x\n", rd32(v.va, vfeWmReg(kVfeCfg)), rd32(v.va, vfeWmReg(kVfeImageAddr)));
    IOSleep(20);
    return true;
}

void vfeUpdate(uint64_t addr)
{
    if (addr == 0 || addr >= kVfeMaxPa) return;
    wr32(gCamera.vfe.va, vfeWmReg(kVfeImageAddr), uint32_t(addr));
}

void vfeStop()
{
    Window &v = gCamera.vfe;
    wr32(v.va, vfeWmReg(kVfeCfg), 0u);
    vfeDisableIrqs();
}

// ------------------------------------------------------------------------------------------------------------ sensor
bool sensorConfigureStream()
{
    if (!gCamera.sensorUp) return false;
    IOLog("liuqin camera: sensor config cci init begin\n");
    IOSleep(20);
    if (!cciInit()) {IOLog("liuqin camera: sensor config cci init failed err=0x%x\n", native_camera_stats[CamError]); IOSleep(20); return false;}
    IOLog("liuqin camera: sensor config cci init ok\n");
    IOSleep(20);
    uint16_t id = 0;
    if (!cciReadReg(0x0000, &id) || id != kCameraSensorId) {setError(0x4010); IOLog("liuqin camera: sensor config id=%x err=0x4010\n", id); IOSleep(20); return false;}
    IOLog("liuqin camera: sensor config id=%x, mode writes begin\n", id);
    IOSleep(20);
    if (!cciWriteReg(0x6028, 0x4000, 2) || !cciWriteReg(0x0000, 0x0001, 2) ||
        !cciWriteReg(0x0000, kCameraSensorId, 2) || !cciWriteReg(0x001e, 0x0007, 2) ||
        !cciWriteReg(0x6028, 0x4000, 2) || !cciWriteReg(0x6010, 0x0001, 2)) {setError(0x4020); return false;}
    IOLog("liuqin camera: sensor config pre-writes done\n");
    IOSleep(20);
    if (!cciWriteReg(0x6226, 0x0001, 2)) {setError(0x4021); return false;}
    IOLog("liuqin camera: sensor config group hold set\n");
    IOSleep(20);
    unsigned written = 0;
    IOLog("liuqin camera: sensor config writing init table\n");
    IOSleep(20);
    if (!cciWriteTable(kS5kjn1InitRegs, sizeof(kS5kjn1InitRegs) / sizeof(kS5kjn1InitRegs[0]), &written)) {setError(0x4022); return false;}
    IOLog("liuqin camera: sensor config init table done written=%u\n", written);
    IOSleep(20);
    if (!cciWriteTable(kS5kjn1LiqqinInitTail, sizeof(kS5kjn1LiqqinInitTail) / sizeof(kS5kjn1LiqqinInitTail[0]), &written)) {setError(0x4022); return false;}
    IOLog("liuqin camera: sensor config liuqin tail done written=%u\n", written);
    IOSleep(20);
    if (!cciWriteTable(kS5kjn1Mode4080x3060Regs, sizeof(kS5kjn1Mode4080x3060Regs) / sizeof(kS5kjn1Mode4080x3060Regs[0]), &written)) {setError(0x4022); return false;}
    IOLog("liuqin camera: sensor config mode table done written=%u\n", written);
    IOSleep(20);
    const uint16_t exp = uint16_t(gCamCurrentExp);
    const uint16_t gain = uint16_t(gCamCurrentGain);
    const uint16_t pat = uint16_t(gCamTestPat);
    if (!cciWriteReg(0x0202, exp, 2) || !cciWriteReg(0x0204, gain, 2) ||
        !cciWriteReg(0x0101, 0x0000, 1) || !cciWriteReg(0x0600, pat, 2)) {setError(0x4022); return false;}
    IOLog("liuqin camera: sensor config exposure gain done exp=%x gain=%x pat=%x\n", exp, gain, pat);
    IOSleep(20);
    if (!cciWriteReg(0x0100, 0x0001, 1)) {setError(0x4022); return false;}
    IOLog("liuqin camera: sensor config stream on write done\n");
    IOSleep(20);
    uint16_t rbId = 0, rbMode = 0, rbExp = 0, rbGain = 0, rbVts = 0, rbHts = 0, rbPat = 0;
    const bool rb = cciReadReg(0x0000, &rbId) && cciReadReg(0x0100, &rbMode) &&
                    cciReadReg(0x0202, &rbExp) && cciReadReg(0x0204, &rbGain) &&
                    cciReadReg(0x0340, &rbVts) && cciReadReg(0x0342, &rbHts) &&
                    cciReadReg(0x0600, &rbPat);
    IOLog("liuqin camera: sensor config readback ok=%d id=%x mode0100=%x exp=%x gain=%x vts=%x hts=%x pat=%x\n",
          rb ? 1 : 0, rbId, rbMode, rbExp, rbGain, rbVts, rbHts, rbPat);
    return true;
}

void sensorStopStream()
{
    (void)cciWriteReg(0x0100, 0x0000, 1);
}

bool sensorProbeId()
{
    setStage(30);
    IOLog("liuqin camera: sensor probe begin\n");
    IOSleep(30);
    if (!sensorPowerOn()) {IOLog("liuqin camera: sensor probe power failed err=0x%x\n", native_camera_stats[CamError]); IOSleep(20); return false;}
    IOLog("liuqin camera: sensor probe power ok\n");
    IOSleep(20);
    if (!cciInit()) {IOLog("liuqin camera: sensor probe cci init failed err=0x%x\n", native_camera_stats[CamError]); IOSleep(20); return false;}
    IOLog("liuqin camera: sensor probe cci init ok\n");
    IOSleep(20);
    setFlag(kFlagCci);
    setStage(31);
    for (unsigned attempt = 1; attempt <= 3; ++attempt) {
        native_camera_stats[CamIdTries] = attempt;
        uint16_t id = 0;
        if (cciReadReg(0x0000, &id)) {
            native_camera_stats[CamId] = id;
            if (id == kCameraSensorId) {
                setFlag(kFlagIdOk);
                setStage(32);
                IOLog("liuqin camera: sensor probe id ok id=%x\n", id);
                IOSleep(20);
                return true;
            }
            setError(0x4010);
        } else if (!native_camera_stats[CamError]) {
            setError(0x4011);
        }
        IOSleep(5);
    }
    const volatile uint8_t *c = gCamera.cci.va;
    const volatile uint8_t *cc = gCamera.camcc.va;
    const volatile uint8_t *tl = gCamera.tlmm.va;
    if (c && cc && tl) {
        IOLog("liuqin camera: cci diag hw=%x irq=%x mask=%x cur0=%x cur1=%x cmd0=%x load0=%x scl=%x sda0=%x sda1=%x sda2=%x misc=%x\n",
              rd32(gCamera.cci.va, kCciHwVersion), rd32(gCamera.cci.va, kCciIrqStatus),
              rd32(gCamera.cci.va, kCciIrqMask), rd32(gCamera.cci.va, cciCurCount(kCciMaster, 0)),
              rd32(gCamera.cci.va, cciCurCount(kCciMaster, 1)), rd32(gCamera.cci.va, cciCurCmd(kCciMaster, 0)),
              rd32(gCamera.cci.va, cciLoad(kCciMaster, 0)), rd32(gCamera.cci.va, cciSclCtl(kCciMaster)),
              rd32(gCamera.cci.va, cciSdaCtl0(kCciMaster)), rd32(gCamera.cci.va, cciSdaCtl1(kCciMaster)),
              rd32(gCamera.cci.va, cciSdaCtl2(kCciMaster)), rd32(gCamera.cci.va, cciMiscCtl(kCciMaster)));
        IOLog("liuqin camera: cci diag cci_rcg=%x/%x cci_br=%x mclk_rcg=%x/%x mclk_br=%x p112=%x/%x p113=%x/%x p102=%x/%x p126=%x/%x p52=%x/%x p85=%x/%x rstage=%x\n",
              rd32(gCamera.camcc.va, kCcCci0Rcg), rd32(gCamera.camcc.va, kCcCci0Rcg + kRcgCfg),
              rd32(gCamera.camcc.va, kCcCci0), rd32(gCamera.camcc.va, kCcMclk2Rcg),
              rd32(gCamera.camcc.va, kCcMclk2Rcg + kRcgCfg), rd32(gCamera.camcc.va, kCcMclk2),
              rd32(gCamera.tlmm.va, pinCfgAddr(kPinCciSda[1])), rd32(gCamera.tlmm.va, pinIoAddr(kPinCciSda[1])),
              rd32(gCamera.tlmm.va, pinCfgAddr(kPinCciScl[1])), rd32(gCamera.tlmm.va, pinIoAddr(kPinCciScl[1])),
              rd32(gCamera.tlmm.va, pinCfgAddr(kPinMclk)), rd32(gCamera.tlmm.va, pinIoAddr(kPinMclk)),
              rd32(gCamera.tlmm.va, pinCfgAddr(kPinReset)), rd32(gCamera.tlmm.va, pinIoAddr(kPinReset)),
              rd32(gCamera.tlmm.va, pinCfgAddr(kPinAvdd)), rd32(gCamera.tlmm.va, pinIoAddr(kPinAvdd)),
              rd32(gCamera.tlmm.va, pinCfgAddr(kPinDvdd)), rd32(gCamera.tlmm.va, pinIoAddr(kPinDvdd)),
              rd32(gCamera.cci.va, kCciResetCmd));
    }
    return false;
}

// --------------------------------------------------------------------------------------------------------------- DMA
// Non-contiguous 32-bit pages, mapped into one contiguous 32-bit IOVA window by the apps SMMU stage-1 bank
// for VFE0 stream 0x800. A physically contiguous 16 MiB low-memory allocation fails on the 8 GB tablet.
bool gatherPages(IOBufferMemoryDescriptor *desc, uint64_t *out, uint32_t pages)
{
    if (!desc || !out || !pages) return false;
    const uint64_t bytes = uint64_t(pages) * liuqin_camera_smmu::kIovaPageBytes;
    if (desc->getLength() < bytes) return false;
    uint32_t index = 0;
    uint64_t off = 0;
    while (off < bytes) {
        IOByteCount len = 0;
        const uint64_t pa = desc->getPhysicalSegment(off, &len, kIOMemoryMapperNone);
        if (!pa || (pa & 0xfff) || len < 4096u) return false;
        if (len > bytes - off) len = bytes - off;
        len &= ~uint64_t(0xfff);
        for (uint64_t k = 0; k < len; k += 4096u) {
            if (index >= pages) return false;
            out[index++] = pa + k;
        }
        off += len;
    }
    return index == pages;
}

bool allocDma(DmaBuffer &d)
{
    if (d.ready) return true;
    memset(&d, 0, sizeof d);
    d.desc = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task, IOOptionBits(kIODirectionInOut),
                                                              kCameraDmaBytes, 0xffffffffull);
    if (!d.desc) {setError(0x2401); return false;}
    if (d.desc->prepare() != kIOReturnSuccess) {d.desc->release(); d.desc = nullptr; setError(0x2402); return false;}
    d.map = d.desc->createMappingInTask(kernel_task, 0, kIOMapAnywhere);
    if (!d.map) {d.desc->complete(); d.desc->release(); d.desc = nullptr; setError(0x2404); return false;}
    d.va = reinterpret_cast<uint8_t *>(d.map->getVirtualAddress());
    if (!d.va) {d.map->release(); d.map = nullptr; d.desc->complete(); d.desc->release(); d.desc = nullptr; setError(0x2405); return false;}
    d.bytes = kCameraDmaBytes;
    memset(d.va, 0, d.bytes);
    dcacheCleanInv(d.va, d.bytes);
    d.ready = true;
    return true;
}

void freeDma(DmaBuffer &d)
{
    if (d.map) d.map->release();
    if (d.desc) {d.desc->complete(); d.desc->release();}
    memset(&d, 0, sizeof d);
}

bool ensureDma()
{
    if (gDma[0].ready && gDma[1].ready) return true;
    CameraState &s = gCamera;
    const uint32_t pagesPer = kCameraDmaBytes / liuqin_camera_smmu::kIovaPageBytes;
    if (!pagesPer || (kCameraDmaBytes % liuqin_camera_smmu::kIovaPageBytes)) {setError(0x2406); return false;}
    const uint32_t totalPages = 2u * pagesPer;
    const uint64_t totalBytes = uint64_t(totalPages) * liuqin_camera_smmu::kIovaPageBytes;
    if (totalBytes > liuqin_camera_smmu::kMaxCameraArenaBytes) {setError(0x2407); return false;}
    const uint32_t tablePages = liuqin_camera_smmu::iova::tablePagesForRange(liuqin_camera_smmu::kIovaWindowBase, uint32_t(totalBytes));
    if (!tablePages || tablePages > liuqin_camera_smmu::iova::kMaxTablePages) {setError(0x2408); return false;}
    const size_t pageListBytes = size_t(totalPages) * sizeof(uint64_t);
    uint64_t *pagePas = static_cast<uint64_t *>(IOMallocData(pageListBytes));
    if (!pagePas) {setError(0x2409); return false;}
    auto cleanup = [&]() {
        if (pagePas) {IOFreeData(pagePas, pageListBytes); pagePas = nullptr;}
        if (gDmaTableDesc) {
            if (gDmaTableVa) {gDmaTableVa = nullptr;}
            gDmaTableDesc->complete(); gDmaTableDesc->release(); gDmaTableDesc = nullptr;
        }
        freeDma(gDma[0]); freeDma(gDma[1]);
    };
    if (!allocDma(gDma[0]) || !allocDma(gDma[1])) {cleanup(); return false;}
    if (!gatherPages(gDma[0].desc, pagePas, pagesPer) || !gatherPages(gDma[1].desc, pagePas + pagesPer, pagesPer)) {
        setError(0x240a); cleanup(); return false;
    }
    const IOByteCount tableBytes = IOByteCount(tablePages) * 4096u;
    gDmaTableDesc = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task, IOOptionBits(kIODirectionInOut),
                                                                    tableBytes, 0xffffffffull);
    if (!gDmaTableDesc || gDmaTableDesc->prepare() != kIOReturnSuccess) {
        if (gDmaTableDesc) {gDmaTableDesc->release(); gDmaTableDesc = nullptr;}
        setError(0x240b); cleanup(); return false;
    }
    gDmaTableVa = gDmaTableDesc->getBytesNoCopy();
    if (!gDmaTableVa) {setError(0x240c); cleanup(); return false;}
    uint64_t tablePas[liuqin_camera_smmu::iova::kMaxTablePages] = {};
    if (!gatherPages(gDmaTableDesc, tablePas, tablePages)) {setError(0x240d); cleanup(); return false;}
    if (!liuqin_camera_smmu::iova::buildPageWindow(gDmaWindow, static_cast<uint64_t *>(gDmaTableVa), tablePas, tablePages,
                                                   pagePas, totalPages, liuqin_camera_smmu::kIovaWindowBase)) {
        setError(0x240e); cleanup(); return false;
    }
    if (liuqin_camera_smmu::iova::translate(gDmaWindow, liuqin_camera_smmu::kIovaWindowBase) != pagePas[0] ||
        liuqin_camera_smmu::iova::translate(gDmaWindow, liuqin_camera_smmu::kIovaWindowBase + uint32_t(totalBytes) - 1u) !=
            pagePas[totalPages - 1u] + 0xfffu) {
        setError(0x240f); cleanup(); return false;
    }
    IOFreeData(pagePas, pageListBytes);
    pagePas = nullptr;
    dcacheCleanInv(gDmaTableVa, tableBytes);
    if (!s.smmu.va && !mapWindow(s.smmu, kAppsSmmu, kAppsSmmuBytes)) {setError(0x2410); cleanup(); return false;}
    AppsSmmuLock owner;
    if (!owner.ready()) {setError(0x2411); cleanup(); return false;}
    auto rd = [&](uint32_t off) { return rd32(s.smmu.va, off); };
    gSmmuPlan = liuqin_camera_smmu::iova::plan(kCameraSmmuStream, kAppsSmmuBytes, rd);
    if (gSmmuPlan.error) {
        IOLog("liuqin camera: smmu plan failed: %s (idr0=%x idr1=%x idr2=%x)\n", gSmmuPlan.error,
              rd(0x20), rd(0x24), rd(0x28));
        setError(0x2412); cleanup(); return false;
    }
    unsigned spins = 0;
    const char *err = liuqin_camera_smmu::iova::apply(gSmmuPlan, kCameraSmmuStream, kCameraSmmuMask, gDmaWindow.tablePa, rd,
        [&](uint32_t off, uint32_t value) {wr32(s.smmu.va, off, value);},
        [&]() { IODelay(1); return ++spins > 10000; });
    if (err) {
        IOLog("liuqin camera: smmu apply failed: %s (slot=%u bank=%u table=%llx)\n", err,
              gSmmuPlan.slot, gSmmuPlan.bank, (unsigned long long)gDmaWindow.tablePa);
        setError(0x2413); cleanup(); return false;
    }
    gDma[0].iova = liuqin_camera_smmu::kIovaWindowBase;
    gDma[1].iova = liuqin_camera_smmu::kIovaWindowBase + kCameraDmaBytes;
    setFlag(kFlagDma);
    IOLog("liuqin camera: dma ready iova=%x/%x slot=%u bank=%u reuse=%u smr=%x mask=%x final_smr=%x s2cr=%x table=%llx pa=%llx/%llx\n",
          gDma[0].iova, gDma[1].iova, gSmmuPlan.slot, gSmmuPlan.bank, gSmmuPlan.reuse ? 1u : 0u,
          gSmmuPlan.smr, kCameraSmmuMask, rd(liuqin_camera_smmu::iova::smrOffset(gSmmuPlan.slot)),
          rd(liuqin_camera_smmu::iova::s2crOffset(gSmmuPlan.slot)), (unsigned long long)gDmaWindow.tablePa,
          (unsigned long long)gDma[0].pa, (unsigned long long)gDma[1].pa);
    return true;
}

// ------------------------------------------------------------------------------------------ ABI 2 live frames / service
enum SlotState : uint8_t {slotFree, slotWriting, slotReady, slotHeld};
SlotState gSlotState[kSm8475CameraSlots];
Sm8475CameraLiveFrame gSlots[kSm8475CameraSlots];
Sm8475CameraLiveStatus gLiveStatus;
Sm8475CameraLiveLensState gLens;
IOBufferMemoryDescriptor *gLiveMemory;
IOLock *gServeLock;
IOLock *gSequenceLock;
bool gLiveActive, gLiveStop, gLiveServing, gHardwareReady, gSuspended;
int gCamTest;
int gCamPrev;
volatile bool gCamTestDone;
volatile uint32_t gCamLastCsid[4];
volatile uint32_t gCamLastWord[4];
volatile uint32_t gCamLastSum;
volatile uint32_t gCamTopOr, gCamBufOr, gCamRxOr, gCamRdiOr;
uint32_t gCamExposureOverride, gCamGainOverride;
unsigned gCamTestPat;
uint32_t gCamCurrentExp = kCameraExposureDefault, gCamCurrentGain = kCameraGainDefault, gCamLastMean;
bool gCamAeEnabled;
uint32_t gLiveSensor, gLiveAntiBandingHz;
uint64_t gLiveToken, gFrameSequence;
uint32_t gLiveProduced, gLiveDropped, gLivePaced;

void cancelLiveLocked()
{
    gLiveStop = true;
    if (gServeLock) IOLockWakeup(gServeLock, &gLiveStatus, false);
}

void describeLiveFrame(Sm8475CameraLiveFrame &f, uint32_t slot, uint64_t sequence, uint64_t drops)
{
    memset(&f, 0, sizeof f);
    f.version = kSm8475CameraLiveVersion;
    f.sensor = gLiveSensor;
    f.slot = slot;
    f.width = kCameraWidth;
    f.height = kCameraHeight;
    f.stride = kCameraStride;
    f.bayer = kSm8475CameraGRBG;
    f.black = kCameraBlackLevel;
    f.exposure = gCamCurrentExp;
    f.gain = gCamCurrentGain * 32u;   // S5KJN1 code = gain_x32 << 5; report in 1/1024 units
    f.gainUnit = 1024u;
    f.bytes = kCameraFrameBytes;
    f.sequence = sequence;
    f.sofTicks = mach_absolute_time();
    f.drops = drops;
}

unsigned leaseOldest(const SlotState *state, const Sm8475CameraLiveFrame *frames)
{
    unsigned best = kSm8475CameraSlots;
    for (unsigned i = 0; i < kSm8475CameraSlots; ++i)
        if (state[i] == slotReady && (best == kSm8475CameraSlots || frames[i].sequence < frames[best].sequence)) best = i;
    if (best < kSm8475CameraSlots) gSlotState[best] = slotHeld;
    return best;
}

bool releaseLease(const SlotState *state, const Sm8475CameraLiveFrame *frames, const Sm8475CameraLiveReleaseArgs &arg)
{
    if (arg.version != kSm8475CameraLiveVersion || arg.slot >= kSm8475CameraSlots || state[arg.slot] != slotHeld ||
        frames[arg.slot].sequence != arg.sequence) return false;
    gSlotState[arg.slot] = slotFree;
    return true;
}

void deliverFrame(const uint8_t *buf, uint64_t sequence)
{
    if (!buf || !gServeLock) return;
    IOLockLock(gServeLock);
    if (gLiveStop || !gLiveActive || !gLiveMemory) {IOLockUnlock(gServeLock); return;}
    unsigned slot = 0;
    while (slot < kSm8475CameraSlots && gSlotState[slot] != slotFree) ++slot;
    if (slot == kSm8475CameraSlots) {
        ++gLiveDropped; ++gLiveStatus.dropped;
        IOLockUnlock(gServeLock);
        return;
    }
    uint8_t *base = static_cast<uint8_t *>(gLiveMemory->getBytesNoCopy());
    if (!base) {++gLiveDropped; ++gLiveStatus.dropped; IOLockUnlock(gServeLock); return;}
    gSlotState[slot] = slotWriting;
    IOLockUnlock(gServeLock);
    memcpy(base + uint64_t(slot) * kSm8475CameraSlotBytes, buf, kCameraFrameBytes);
    IOLockLock(gServeLock);
    if (gLiveStop || !gLiveActive || !gLiveMemory) {
        gSlotState[slot] = slotFree;
    } else {
        describeLiveFrame(gSlots[slot], slot, sequence, gLiveStatus.dropped);
        gSlotState[slot] = slotReady;
        gLiveStatus.state = kSm8475CameraStreaming;
        ++gLiveProduced;
        gLiveStatus.produced = gLiveProduced;
        IOLockWakeup(gServeLock, &gLiveStatus, false);
    }
    IOLockUnlock(gServeLock);
}

// Read back the GT9764 control/DAC registers for lens bring-up diagnostics. stored[0..4] mirrors
// the last reads (02, 03 hi, 03 lo, 06, 07); stored[5] counts successful reads.
void lensReadback(const char *tag, uint32_t position)
{
    uint8_t ctl = 0, dac[2] = {0, 0}, aac = 0, time = 0;
    const bool ok = cciReadReg8Bytes(kCameraLensAddress, 0x02, &ctl, 1) &&
                    cciReadReg8Bytes(kCameraLensAddress, 0x03, dac, 2) &&
                    cciReadReg8Bytes(kCameraLensAddress, 0x06, &aac, 1) &&
                    cciReadReg8Bytes(kCameraLensAddress, 0x07, &time, 1);
    gLens.stored[0] = ctl; gLens.stored[1] = dac[0]; gLens.stored[2] = dac[1];
    gLens.stored[3] = aac; gLens.stored[4] = time;
    gLens.stored[5] = ok ? 1 : 0;
    IOLog("liuqin camera: lens %s pos=%u rb=%02x/%02x%02x/%02x/%02x ok=%d\n",
          tag, position, ctl, dac[0], dac[1], aac, time, ok ? 1 : 0);
}

// GT9764 autofocus lens in the Q-Tech S5KJN1 module: CCI0 master 1 address 0x0c, VDD on PM8350C LDO7 (ldoc7, 3.1 V),
// VDDIO shared with the sensor's PM8350C LDO1. Register 0x03 is the 10-bit DAC (0..1023, MSB first); the 0x02/0x06/0x07
// sequence configures the AAC ring driver as Linux's qtech,liuqin-gt9764 driver does. The lens is powered only while streaming.
bool lensMoveTo(uint32_t position)
{
    if (position > kCameraLensMax) return false;
    if (!gCamera.lensUp) return false;
    if (!cciWriteReg8(kCameraLensAddress, 0x03, uint16_t(position), 2)) {
        setError(0x5001);
        return false;
    }
    gLens.position = position;
    gLens.moves = gLens.moves + 1u;
    gLens.movedTicks = mach_absolute_time();
    if (gLens.moves <= 8u) lensReadback("move", position);
    return true;
}

bool lensPowerOn()
{
    CameraState &s = gCamera;
    if (s.lensUp) return true;
    if (!voteLensVdd(true)) {gLens.state = kSm8475CameraLensFailed; setError(0x5002); IOLog("liuqin camera: lens vdd failed err=0x%x\n", native_camera_stats[CamError]); return false;}
    IOSleep(3);
    lensReadback("pre", 0);
    bool ok = cciWriteReg8(kCameraLensAddress, 0x02, 0x0002, 1);
    IODelay(150);
    if (ok) {ok = cciWriteReg8(kCameraLensAddress, 0x06, 0x0040, 1); IODelay(150);}
    if (ok) {ok = cciWriteReg8(kCameraLensAddress, 0x07, 0x006a, 1); IODelay(150);}
    if (!ok) {
        setError(0x5003);
        (void)cciWriteReg8(kCameraLensAddress, 0x02, 0x0001, 1);
        voteLensVdd(false);
        gLens.state = kSm8475CameraLensFailed;
        IOLog("liuqin camera: lens init failed err=0x%x\n", native_camera_stats[CamError]);
        return false;
    }
    s.lensUp = true;
    gLens.state = kSm8475CameraLensOn;
    gLens.position = 0;
    gLens.moves = 0;
    gLens.movedTicks = mach_absolute_time();
    lensReadback("init", 0);
    IOLog("liuqin camera: lens init ok\n");
    return true;
}

void lensPowerOff()
{
    CameraState &s = gCamera;
    if (!s.lensUp) {
        if (s.lensVddEnabled) voteLensVdd(false);
        gLens.state = kSm8475CameraLensOff;
        return;
    }
    // Park the actuator gradually (16 codes per 7 ms) before powering its 3.1 V rail down.
    uint32_t position = gLens.position;
    while (position > 0) {
        position = position > 16u ? position - 16u : 0u;
        if (!cciWriteReg8(kCameraLensAddress, 0x03, uint16_t(position), 2)) break;
        gLens.position = position;
        gLens.moves = gLens.moves + 1u;
        gLens.movedTicks = mach_absolute_time();
        IOSleep(7);
    }
    (void)cciWriteReg8(kCameraLensAddress, 0x02, 0x0001, 1);
    IOSleep(1);
    voteLensVdd(false);
    s.lensUp = false;
    gLens.state = kSm8475CameraLensOff;
}

void stopCaptureHardware()
{
    IOLog("liuqin camera: capture stop\n");
    IOSleep(20);
    if (gCamera.csid.va) csidStop();
    if (gCamera.vfe.va) vfeStop();
    if (gCamera.csiphy.va) csiphyDisable();
    lensPowerOff();
    if (gCamera.sensorUp) sensorStopStream();
    sensorPowerOff();
    clearFlag(kFlagStreaming);
}

bool startCaptureHardware(int stopAfter = 0)
{
    IOLog("liuqin camera: capture start stage=%d\n", stopAfter);
    IOSleep(50);
    if (!ensureStreamingClocks()) {IOLog("liuqin camera: capture clocks failed err=0x%x\n", native_camera_stats[CamError]); IOSleep(30); return false;}
    if (stopAfter == 1) {IOLog("liuqin camera: capture reached stage 1\n"); IOSleep(30); return true;}
    if (!ensureDma()) {IOLog("liuqin camera: capture dma failed err=0x%x\n", native_camera_stats[CamError]); IOSleep(30); return false;}
    if (stopAfter == 2) {IOLog("liuqin camera: capture reached stage 2\n"); IOSleep(30); return true;}
    if (!sensorPowerOn()) {IOLog("liuqin camera: capture sensor power failed err=0x%x\n", native_camera_stats[CamError]); IOSleep(30); return false;}
    IOLog("liuqin camera: capture sensor powered\n");
    IOSleep(40);
    if (stopAfter == 3) {IOLog("liuqin camera: capture reached stage 3\n"); IOSleep(30); return true;}
    setStage(60);
    csiphyReset();
    IOLog("liuqin camera: capture csiphy reset done\n");
    IOSleep(30);
    csiphyEnable();
    IOLog("liuqin camera: capture csiphy up ctrl0=%x ctrl5=%x ctrl6=%x\n", rd32(gCamera.csiphy.va, 0x1000), rd32(gCamera.csiphy.va, 0x1014), rd32(gCamera.csiphy.va, 0x1018));
    IOSleep(40);
    if (stopAfter == 4) {IOLog("liuqin camera: capture reached stage 4\n"); IOSleep(30); return true;}
    if (!csidReset()) {IOLog("liuqin camera: capture csid reset failed err=0x%x top=%x\n", native_camera_stats[CamError], rd32(gCamera.csid.va, kCsidTopStatus)); IOSleep(30); csiphyDisable(); return false;}
    IOLog("liuqin camera: capture csid reset ok\n");
    IOSleep(40);
    if (stopAfter == 5) {IOLog("liuqin camera: capture reached stage 5\n"); IOSleep(30); return true;}
    csidConfigure();
    IOLog("liuqin camera: capture csid configured top=%x rx=%x\n", rd32(gCamera.csid.va, kCsidTopStatus), rd32(gCamera.csid.va, kCsidRxCfg0));
    IOSleep(40);
    if (stopAfter == 6) {IOLog("liuqin camera: capture reached stage 6\n"); IOSleep(30); return true;}
    IOLog("liuqin camera: capture vfe start call\n");
    IOSleep(40);
    if (!vfeStart(gDma[0].iova)) {IOLog("liuqin camera: capture vfe start failed err=0x%x\n", native_camera_stats[CamError]); IOSleep(30); csidStop(); csiphyDisable(); return false;}
    IOLog("liuqin camera: capture vfe started iova=%x/%x\n", gDma[0].iova, gDma[1].iova);
    // Queue both DMA buffers before the stream starts, as Linux does: the VFE write master keeps one
    // address pending while it fills the other, so a late BUF_DONE cannot starve it.
    vfeUpdate(gDma[1].iova);
    IOSleep(20);
    IOLog("liuqin camera: capture csid reg update begin\n");
    IOSleep(20);
    csidRegUpdate();
    IOLog("liuqin camera: capture csid reg update done vq=%x/%x/%x/%x\n",
          rd32(gCamera.vfe.va, vfeWmReg(kVfeAddrStatus0)), rd32(gCamera.vfe.va, vfeWmReg(kVfeAddrStatus0 + 4u)),
          rd32(gCamera.vfe.va, vfeWmReg(kVfeAddrStatus0 + 8u)), rd32(gCamera.vfe.va, vfeWmReg(kVfeAddrStatus0 + 12u)));
    IOSleep(20);
    wr32(gCamera.csid.va, kCsidRdiCtrl, 1u);
    IOLog("liuqin camera: capture csid rdi enabled ctrl=%x\n", rd32(gCamera.csid.va, kCsidRdiCtrl));
    IOSleep(20);
    if (stopAfter == 7) {IOLog("liuqin camera: capture reached stage 7\n"); IOSleep(20); return true;}
    IOLog("liuqin camera: capture sensor stream config begin\n");
    IOSleep(20);
    if (!sensorConfigureStream()) {IOLog("liuqin camera: capture sensor config failed err=0x%x\n", native_camera_stats[CamError]); IOSleep(20); csidStop(); csiphyDisable(); return false;}
    IOLog("liuqin camera: capture sensor stream on\n");
    IOSleep(20);
    (void)lensPowerOn();
    setFlag(kFlagStreaming);
    return true;
}

void logCaptureDiag(const char *tag)
{
    Window &c = gCamera.csid;
    Window &v = gCamera.vfe;
    const uint32_t top = c.va ? rd32(c.va, kCsidTopStatus) : 0u;
    const uint32_t buf = c.va ? rd32(c.va, kCsidBufStatus) : 0u;
    const uint32_t rx = c.va ? rd32(c.va, kCsidRxStatus) : 0u;
    const uint32_t rdi = c.va ? rd32(c.va, kCsidRdiStatus) : 0u;
    IOLog("liuqin camera: diag %s csid cur=%x/%x/%x/%x last=%x/%x/%x/%x or=%x/%x/%x/%x pkts=%x ecc=%x crc=%x\n",
          tag, top, buf, rx, rdi, gCamLastCsid[0], gCamLastCsid[1], gCamLastCsid[2], gCamLastCsid[3],
          gCamTopOr, gCamBufOr, gCamRxOr, gCamRdiOr,
          c.va ? rd32(c.va, kCsidRxPkts) : 0u, c.va ? rd32(c.va, kCsidRxEcc) : 0u,
          c.va ? rd32(c.va, kCsidRxCrc) : 0u);
    IOLog("liuqin camera: diag %s csid regs rdictrl=%x cfg0=%x cfg1=%x drop=%x/%x rxcfg=%x/%x\n",
          tag, c.va ? rd32(c.va, kCsidRdiCtrl) : 0u, c.va ? rd32(c.va, kCsidRdiCfg0) : 0u,
          c.va ? rd32(c.va, kCsidRdiCfg1) : 0u, c.va ? rd32(c.va, kCsidRdiDropPat) : 0u,
          c.va ? rd32(c.va, kCsidRdiDropPer) : 0u, c.va ? rd32(c.va, kCsidRxCfg0) : 0u,
          c.va ? rd32(c.va, kCsidRxCfg1) : 0u);
    IOLog("liuqin camera: diag %s vfe hw=%x cfg=%x addr=%x incr=%x cfg0=%x cfg1=%x cfg2=%x packer=%x pref=%x/%x irq=%x/%x topirq=%x/%x busirq=%x/%x viol=%x/%x/%x addrstat=%x\n",
          tag, v.va ? rd32(v.va, 0u) : 0u,
          v.va ? rd32(v.va, vfeWmReg(kVfeCfg)) : 0u,
          v.va ? rd32(v.va, vfeWmReg(kVfeImageAddr)) : 0u,
          v.va ? rd32(v.va, vfeWmReg(kVfeFrameIncr)) : 0u,
          v.va ? rd32(v.va, vfeWmReg(kVfeCfg0)) : 0u,
          v.va ? rd32(v.va, vfeWmReg(kVfeCfg1)) : 0u,
          v.va ? rd32(v.va, vfeWmReg(kVfeCfg2)) : 0u,
          v.va ? rd32(v.va, vfeWmReg(kVfePacker)) : 0u,
          v.va ? rd32(v.va, vfeWmReg(kVfePrefetch)) : 0u,
          v.va ? rd32(v.va, vfeWmReg(kVfePrefetchMax)) : 0u,
          v.va ? rd32(v.va, vfeWmReg(kVfeIrqPattern)) : 0u,
          v.va ? rd32(v.va, vfeWmReg(kVfeIrqPeriod)) : 0u,
          v.va ? rd32(v.va, 0x44) : 0u, v.va ? rd32(v.va, 0x48) : 0u,
          v.va ? rd32(v.va, 0xc28) : 0u, v.va ? rd32(v.va, 0xc2c) : 0u,
          v.va ? rd32(v.va, 0xc64) : 0u, v.va ? rd32(v.va, 0xc68) : 0u,
          v.va ? rd32(v.va, 0xc70) : 0u,
          v.va ? rd32(v.va, vfeWmReg(kVfeAddrStatus0)) : 0u);
    IOLog("liuqin camera: diag %s vfe addrstatus1..3=%x/%x/%x writeclient=%x\n",
          tag, v.va ? rd32(v.va, vfeWmReg(kVfeAddrStatus0 + 4u)) : 0u,
          v.va ? rd32(v.va, vfeWmReg(kVfeAddrStatus0 + 8u)) : 0u,
          v.va ? rd32(v.va, vfeWmReg(kVfeAddrStatus0 + 12u)) : 0u,
          v.va ? rd32(v.va, vfeWmReg(kVfeCfg)) : 0u);
    liuqin_camera_smmu::iova::Fault f;
    if (gCamera.smmu.va && !gSmmuPlan.error) {
        auto rd = [](uint32_t off) { return rd32(gCamera.smmu.va, off); };
        f = liuqin_camera_smmu::iova::fault(gSmmuPlan, rd);
    }
    const uint32_t cbfrsynra = gCamera.smmu.va ? rd32(gCamera.smmu.va, 0x1400u + 4u * gSmmuPlan.bank) : 0u;
    IOLog("liuqin camera: diag %s smmu fsr=%x far=%x/%x fsynr0=%x gfsr=%x cbfrsynra=%x slot=%u bank=%u cb=%x table=%llx\n",
          tag, f.fsr, f.farLo, f.farHi, f.fsynr0, f.gfsr, cbfrsynra, gSmmuPlan.slot, gSmmuPlan.bank, gSmmuPlan.cb,
          (unsigned long long)gDmaWindow.tablePa);
    uint16_t rbId = 0, rbMode = 0, rbExp = 0, rbGain = 0, rbVts = 0, rbHts = 0, rbPat = 0;
    const bool rb = gCamera.cciReady && cciReadReg(0x0000, &rbId) && cciReadReg(0x0100, &rbMode) &&
                    cciReadReg(0x0202, &rbExp) && cciReadReg(0x0204, &rbGain) &&
                    cciReadReg(0x0340, &rbVts) && cciReadReg(0x0342, &rbHts) &&
                    cciReadReg(0x0600, &rbPat);
    IOLog("liuqin camera: diag %s sensor rb=%d id=%x mode0100=%x exp=%x gain=%x vts=%x hts=%x pat=%x\n",
          tag, rb ? 1 : 0, rbId, rbMode, rbExp, rbGain, rbVts, rbHts, rbPat);
    if (gCamera.camcc.va) {
        IOLog("liuqin camera: diag %s clocks gdsc=%x/%x pll0=%x/%x pll3=%x/%x branches=%x/%x/%x/%x\n",
              tag, rd32(gCamera.camcc.va, kGdscTitanTop), rd32(gCamera.camcc.va, kGdscIfe0),
              rd32(gCamera.camcc.va, 0x0), rd32(gCamera.camcc.va, 0x4),
              rd32(gCamera.camcc.va, 0x3000), rd32(gCamera.camcc.va, 0x3004),
              rd32(gCamera.camcc.va, kCcCsid), rd32(gCamera.camcc.va, kCcCsidRx),
              rd32(gCamera.camcc.va, kCcCsiphy3), rd32(gCamera.camcc.va, kCcIfe0));
    }
}

void aeStep(const uint8_t *va)
{
    if (!gCamAeEnabled || !gCamera.cciReady || !va) return;
    // 64x32 Bayer-balanced samples over the frame (4 pixels per raw group, two rows
    // per cell): ~16k samples are enough for stable percentiles without touching the
    // whole 12.5 MP buffer. The controller is a small, rate-limited proportional
    // loop: a mean target sets brightness, but a p99 highlight ceiling always wins,
    // and every frame moves exposure*gain by at most 5% (0.07 EV) so dark-to-bright
    // transitions are smooth. Darkening lowers analogue gain first (more full-well
    // headroom); brightening lengthens exposure first (less gain noise).
    enum { kAeCols = 64, kAeRows = 32, kAeBins = 1024 };
    static uint32_t hist[kAeBins];
    memset(hist, 0, sizeof hist);
    const uint32_t groups = kCameraWidth / 4u;
    uint64_t sum = 0;
    uint32_t n = 0;
    for (uint32_t r = 0; r < kAeRows; ++r) {
        uint32_t y = ((2u * r + 1u) * kCameraHeight) / (2u * kAeRows);
        y &= ~1u;
        if (y + 1u >= kCameraHeight) y = kCameraHeight - 2u;
        const uint8_t *row0 = va + size_t(y) * kCameraStride;
        const uint8_t *row1 = row0 + kCameraStride;
        for (uint32_t c = 0; c < kAeCols; ++c) {
            uint32_t g = (c * groups + kAeCols / 2u) / kAeCols;
            if (g >= groups) g = groups - 1u;
            for (unsigned ry = 0; ry < 2u; ++ry) {
                const uint8_t *p = (ry ? row1 : row0) + size_t(g) * 5u;
                const uint32_t lo = p[4];
                const uint32_t v0 = ((uint32_t)p[0] << 2) | (lo & 3u);
                const uint32_t v1 = ((uint32_t)p[1] << 2) | ((lo >> 2) & 3u);
                const uint32_t v2 = ((uint32_t)p[2] << 2) | ((lo >> 4) & 3u);
                const uint32_t v3 = ((uint32_t)p[3] << 2) | ((lo >> 6) & 3u);
                sum += v0 + v1 + v2 + v3;
                hist[v0]++; hist[v1]++; hist[v2]++; hist[v3]++;
                n += 4u;
            }
        }
    }
    if (!n) return;

    const uint32_t mean = (uint32_t)(sum / n);
    gCamLastMean = mean;
    uint32_t clipped = 0;
    for (uint32_t i = 1000u; i < kAeBins; ++i) clipped += hist[i];
    const uint32_t rank99 = (n * 99u) / 100u;
    uint32_t acc = 0, p99 = kAeBins - 1u;
    for (uint32_t i = 0; i < kAeBins; ++i) {
        acc += hist[i];
        if (acc >= rank99) { p99 = i; break; }
    }
    const uint32_t clipPermille = (clipped * 1000u) / n;

    // 0.17 linear above black is ~middle grey for this sensor (raw 64 + 164 = 228).
    const uint32_t kTargetSignal = 164u;
    // Keep the 99th percentile below 900/1023: the top 1% keeps highlight headroom
    // for the filmic shoulder instead of hitting hard sensor saturation.
    const uint32_t kHighlightLimit = 900u;
    const int32_t signal = (int32_t)mean - (int32_t)kCameraBlackLevel;
    const uint32_t meanSignal = signal > 1 ? (uint32_t)signal : 1u;

    float desired = (float)kTargetSignal / (float)meanSignal;
    bool highlight = false;
    if (p99 > kHighlightLimit || clipPermille >= 3u) {
        highlight = true;
        float hf = (float)kHighlightLimit / (float)(p99 ? p99 : 1u);
        if (p99 <= kHighlightLimit) {
            // A small clipped population can remain just below the p99 ceiling.
            // Request a gentle reduction rather than letting the mean target
            // brighten when clipPermille is at the threshold.
            hf = 0.985f;
        }
        if (p99 >= 990u || clipPermille >= 10u) {
            // Already saturating: ask for a decisive reduction, but the per-frame
            // clamp below still limits the step to 5%.
            if (hf > 0.86f) hf = 0.86f;
        }
        if (hf > 1.0f) hf = 1.0f;
        if (hf < desired) desired = hf;
    }

    uint32_t exp = gCamCurrentExp, gain = gCamCurrentGain;
    bool changed = false;
    if (highlight || desired > 1.03f || desired < 0.97f) {
        float step = 1.0f + (desired - 1.0f) * 0.25f;
        if (step > 1.05f) step = 1.05f;
        if (step < 0.95f) step = 0.95f;
        if (step < 1.0f) {
            float remaining = step;
            if (gain > 0x20u) {
                const float gnew = (float)gain * step;
                if (gnew >= 32.0f) {
                    gain = (uint32_t)(gnew + 0.5f);
                    remaining = 1.0f;
                } else {
                    remaining = step * (float)gain / 32.0f;
                    gain = 0x20u;
                }
            }
            if (remaining < 1.0f) {
                float enew = (float)exp * remaining;
                if (enew < 8.0f) enew = 8.0f;
                exp = (uint32_t)(enew + 0.5f);
            }
        } else if (step > 1.0f) {
            float remaining = step;
            if (exp < 0xc00u) {
                const float enew = (float)exp * step;
                if (enew <= 3072.0f) {
                    exp = (uint32_t)(enew + 0.5f);
                    remaining = 1.0f;
                } else {
                    remaining = step * (float)exp / 3072.0f;
                    exp = 0xc00u;
                }
            }
            if (remaining > 1.0f) {
                float gnew = (float)gain * remaining;
                if (gnew > 2048.0f) gnew = 2048.0f;
                gain = (uint32_t)(gnew + 0.5f);
            }
        }
        // Guarantee progress even when a tiny step rounds to the same register value.
        if (exp == gCamCurrentExp && gain == gCamCurrentGain) {
            if (step < 1.0f) {
                if (gain > 0x20u) gain--;
                else if (exp > 8u) exp--;
            } else if (step > 1.0f) {
                if (exp < 0xc00u) exp++;
                else if (gain < 0x800u) gain++;
            }
        }
        if (exp != gCamCurrentExp || gain != gCamCurrentGain) {
            gCamCurrentExp = exp;
            gCamCurrentGain = gain;
            (void)cciWriteReg(0x0202, uint16_t(exp), 2);
            (void)cciWriteReg(0x0204, uint16_t(gain), 2);
            changed = true;
        }
    }

    static uint32_t logTick;
    ++logTick;
    if ((changed && (logTick % 15u) == 0u) || (!changed && (logTick % 120u) == 0u)) {
        IOLog("liuqin camera: ae mean=%u p99=%u clip=%u/1000 exp=%x gain=%x%s\n",
              mean, p99, clipPermille, exp, gain, highlight ? " hl" : "");
    }
}

void captureLoop(uint32_t sensor, uint32_t antiBandingHz)
{
    (void)sensor; (void)antiBandingHz;
    uint64_t last = mach_absolute_time();
    uint32_t active = 0;
    gFrameSequence = 0;
    IOLog("liuqin camera: capture loop enter\n");
    IOSleep(30);
    for (;;) {
        bool bufDone = false;
        if (gLiveStop) break;
        if (csidPoll(&bufDone) && bufDone) {
            const uint64_t seq = ++gFrameSequence;
            if (seq == 1) IOLog("liuqin camera: first frame done\n");
            const uint32_t done = active, next = active ^ 1u;
            // The completed buffer becomes the next address enqueued behind the already-pending one.
            vfeUpdate(gDma[done].iova);
            csidRegUpdate();
            active = next;
            dcacheInval(gDma[done].va, kCameraFrameBytes);
            aeStep(gDma[done].va);
            const uint64_t frameNow = mach_absolute_time();
            const uint32_t *w = reinterpret_cast<const uint32_t *>(gDma[done].va);
            uint32_t sum = 0;
            for (unsigned i = 0; i < 1024; ++i) sum += w[i];
            gCamLastWord[0] = w[0]; gCamLastWord[1] = w[1]; gCamLastWord[2] = w[2]; gCamLastWord[3] = w[3];
            gCamLastSum = sum;
            if (seq <= 2 || (seq % 300) == 0) {
                uint64_t dtNs = 0;
                static uint64_t sLastFrameTicks;
                if (sLastFrameTicks && frameNow > sLastFrameTicks) absolutetime_to_nanoseconds(frameNow - sLastFrameTicks, &dtNs);
                sLastFrameTicks = frameNow;
                IOLog("liuqin camera: frame seq=%llu dtms=%llu w=%x/%x/%x/%x sum=%x exp=%x gain=%x mean=%u\n",
                      (unsigned long long)seq, (unsigned long long)(dtNs / 1000000ull), w[0], w[1], w[2], w[3], sum,
                      gCamCurrentExp, gCamCurrentGain, gCamLastMean);
            }
            deliverFrame(gDma[done].va, seq);
            last = frameNow;
        }
        const uint64_t now = mach_absolute_time();
        uint64_t ns = 0;
        if (now > last) absolutetime_to_nanoseconds(now - last, &ns);
        if (!gFrameSequence && ns > 3000000000ull) {setError(0x2501); IOLog("liuqin camera: capture timeout no frame seq=%llu lastw=%x/%x/%x/%x sum=%x\n", (unsigned long long)gFrameSequence, gCamLastWord[0], gCamLastWord[1], gCamLastWord[2], gCamLastWord[3], gCamLastSum); logCaptureDiag("noframe"); break;}
        if (gFrameSequence && ns > 3000000000ull) {setError(0x2502); IOLog("liuqin camera: capture frame timeout seq=%llu lastw=%x/%x/%x/%x sum=%x\n", (unsigned long long)gFrameSequence, gCamLastWord[0], gCamLastWord[1], gCamLastWord[2], gCamLastWord[3], gCamLastSum); logCaptureDiag("frame"); break;}
        if (gLiveStop) break;
        IOSleep(1);
    }
    IOLog("liuqin camera: capture loop exit err=0x%x frames=%llu\n", native_camera_stats[CamError], (unsigned long long)gFrameSequence);
    stopCaptureHardware();
}

}  // namespace

// ------------------------------------------------------------------------------------------------------------- service
class Sm8475Camera;

class Sm8475CameraUserClient : public IOUserClient {
    OSDeclareDefaultStructors(Sm8475CameraUserClient)
public:
    bool initWithTask(task_t owningTask, void *securityToken, UInt32 type, OSDictionary *properties) override;
    IOReturn setProperties(OSObject *properties) override;
    IOReturn clientClose() override;
    void free() override;
    IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *a, IOExternalMethodDispatch *dispatch, OSObject *target,
                            void *reference) override;
    IOReturn clientMemoryForType(UInt32 type, IOOptionBits *options, IOMemoryDescriptor **memory) override;
private:
    IOReturn liveMethod(uint32_t selector, IOExternalMethodArguments *a);
    IOReturn startLive(const Sm8475CameraLiveStartArgs &args);
    IOReturn liveLens(const Sm8475CameraLiveLensArgs &args, void *out);
    IOBufferMemoryDescriptor *ring_ = nullptr;
    task_t owningTask_ = nullptr;
    uint64_t token_ = 0;
    uint32_t antiBandingHz_ = 0;
    bool admin_ = false, closed_ = false;
};

OSDefineMetaClassAndStructors(Sm8475CameraUserClient, IOUserClient)

class Sm8475Camera : public IOService {
    OSDeclareDefaultStructors(Sm8475Camera)
public:
    bool start(IOService *provider) override;
    IOReturn newUserClient(task_t owningTask, void *securityID, UInt32 type, OSDictionary *properties,
                           IOUserClient **handler) override;
};

OSDefineMetaClassAndStructors(Sm8475Camera, IOService)

bool Sm8475Camera::start(IOService *provider)
{
    if (!IOService::start(provider)) return false;
    setProperty("IOUserClientClass", "Sm8475CameraUserClient");
    registerService();
    IOLog("liuqin camera: service start registered\n");
    IOSleep(30);
    return true;
}

IOReturn Sm8475Camera::newUserClient(task_t owningTask, void *securityID, UInt32 type, OSDictionary *properties,
                                     IOUserClient **handler)
{
    IOLog("liuqin camera: newUserClient entry type=%u task=%llx props=%llx\n", type,
          (unsigned long long)(uintptr_t)owningTask, (unsigned long long)(uintptr_t)properties);
    IOSleep(60);
    IOReturn rc = IOService::newUserClient(owningTask, securityID, type, properties, handler);
    IOLog("liuqin camera: newUserClient rc=0x%x handler=%llx\n", rc,
          (unsigned long long)(uintptr_t)(handler ? *handler : nullptr));
    IOSleep(60);
    return rc;
}

bool Sm8475CameraUserClient::initWithTask(task_t owningTask, void *securityToken, UInt32 type, OSDictionary *properties)
{
    IOLog("liuqin camera: client initWithTask entry type=%u task=%llx token=%llx props=%llx\n", type,
          (unsigned long long)(uintptr_t)owningTask, (unsigned long long)(uintptr_t)securityToken,
          (unsigned long long)(uintptr_t)properties);
    IOSleep(60);
    admin_ = clientHasPrivilege(securityToken, kIOClientPrivilegeAdministrator) == kIOReturnSuccess;
    IOLog("liuqin camera: client initWithTask admin=%u\n", admin_ ? 1u : 0u);
    IOSleep(40);
    if (type != 0) { IOLog("liuqin camera: client initWithTask bad type\n"); IOSleep(30); return false; }
    if (!admin_) {
        OSObject *e = IOUserClient::copyClientEntitlement(owningTask, "org.unixnu.camera.client");
        const bool allowed = e == kOSBooleanTrue;
        if (e) e->release();
        IOLog("liuqin camera: client initWithTask entitlement=%u\n", allowed ? 1u : 0u);
        IOSleep(40);
        if (!allowed) return false;
    }
    IOLog("liuqin camera: client initWithTask super begin\n");
    IOSleep(40);
    if (!IOUserClient::initWithTask(owningTask, securityToken, type, properties)) {
        IOLog("liuqin camera: client initWithTask super failed\n");
        IOSleep(30);
        return false;
    }
    owningTask_ = owningTask;
    IOLog("liuqin camera: client initWithTask ok\n");
    IOSleep(40);
    return true;
}

IOReturn Sm8475CameraUserClient::setProperties(OSObject *properties)
{
    IOLog("liuqin camera: client setProperties called\n");
    IOSleep(30);
    if (!gServeLock) return kIOReturnNotReady;
    const task_t caller = current_task();
    OSDictionary *dict = OSDynamicCast(OSDictionary, properties);
    if (!dict || dict->getCount() != 1) return kIOReturnBadArgument;
    OSNumber *num = OSDynamicCast(OSNumber, dict->getObject("AntiBandingHz"));
    if (!num) return kIOReturnBadArgument;
    const uint64_t raw = num->unsigned64BitValue();
    if (raw > 60u || (raw != 0 && raw != 50 && raw != 60)) return kIOReturnBadArgument;
    IOLockLock(gServeLock);
    IOReturn rc = kIOReturnSuccess;
    if (!owningTask_ || caller != owningTask_) rc = kIOReturnNotPrivileged;
    else if (closed_) rc = kIOReturnNotOpen;
    else if (token_) rc = kIOReturnBusy;
    else antiBandingHz_ = uint32_t(raw);
    IOLockUnlock(gServeLock);
    return rc;
}

IOReturn Sm8475CameraUserClient::clientClose()
{
    IOLog("liuqin camera: client close called\n");
    IOSleep(30);
    if (!gServeLock) return kIOReturnNotReady;
    IOLockLock(gServeLock);
    closed_ = true;
    IOLockWakeup(gServeLock, &gSuspended, false);
    IOReturn result = kIOReturnSuccess;
    if (token_ && token_ == gLiveToken && gLiveActive) {
        cancelLiveLocked();
        uint64_t deadline;
        clock_interval_to_deadline(4000, kMillisecondScale, &deadline);
        while (gLiveActive && token_ == gLiveToken)
            if (IOLockSleepDeadline(gServeLock, &gLiveStatus, deadline, THREAD_UNINT) == THREAD_TIMED_OUT) {
                result = kIOReturnTimeout; break;
            }
    }
    IOLockUnlock(gServeLock);
    if (!isInactive()) terminate();
    return result;
}

void Sm8475CameraUserClient::free()
{
    if (ring_) ring_->release();
    IOUserClient::free();
}

IOReturn Sm8475CameraUserClient::startLive(const Sm8475CameraLiveStartArgs &args)
{
    if (args.version != kSm8475CameraLiveVersion || args.sensor != kSm8475CameraRear) return kIOReturnBadArgument;
    IOLog("liuqin camera: live start begin sensor=%u\n", args.sensor);
    IOSleep(50);
    const IOOptionBits options = IOOptionBits(kIODirectionInOut) | IOOptionBits(kIOMemoryKernelUserShared);
    const uint64_t ringBytes = kSm8475CameraSlots * uint64_t(kSm8475CameraSlotBytes);
    auto *ring = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, options, ringBytes, 1);
    if (!ring || !ring->getBytesNoCopy()) {
        if (ring) ring->release();
        IOLog("liuqin camera: live start ring allocation failed\n");
        IOSleep(30);
        return kIOReturnNoMemory;
    }
    IOLog("liuqin camera: live start ring allocated\n");
    IOSleep(50);
    memset(ring->getBytesNoCopy(), 0, ringBytes);
    IOLockLock(gServeLock);
    if (!gHardwareReady || !gLiveServing || token_ || gLiveActive) {
        IOLockUnlock(gServeLock);
        ring->release();
        return kIOReturnBusy;
    }
    ring_ = ring;                 // takes the allocation's reference; free() releases it
    gLiveMemory = ring;           // borrowed while the stream is active
    token_ = ++gLiveToken;
    gLiveSensor = args.sensor;
    gLiveAntiBandingHz = antiBandingHz_;
    gLiveStatus = {};
    gLiveStatus.version = kSm8475CameraLiveVersion;
    gLiveStatus.sensor = args.sensor;
    gLiveStatus.state = kSm8475CameraStarting;
    memset(&gLens, 0, sizeof gLens);
    gLens.version = kSm8475CameraLiveVersion;
    for (auto &state : gSlotState) state = slotFree;
    gLiveStop = false;
    gLiveActive = true;
    gLiveProduced = gLiveDropped = gLivePaced = 0;
    gFrameSequence = 0;
    IOLockWakeup(gServeLock, &gLiveActive, false);
    IOLockUnlock(gServeLock);
    IOLog("liuqin camera: live start armed\n");
    IOSleep(30);
    return kIOReturnSuccess;
}

IOReturn Sm8475CameraUserClient::liveLens(const Sm8475CameraLiveLensArgs &args, void *out)
{
    if (args.version != kSm8475CameraLiveVersion) return kIOReturnBadArgument;
    if (args.position != kSm8475CameraLensKeep && args.position > kCameraLensMax) return kIOReturnBadArgument;
    IOLockLock(gServeLock);
    IOReturn rc = kIOReturnSuccess;
    if (closed_ || !token_ || token_ != gLiveToken || !gLiveActive || gLiveStop) rc = kIOReturnNotOpen;
    else if (args.position != kSm8475CameraLensKeep) {
        if (!lensMoveTo(args.position)) rc = kIOReturnError;
    }
    if (!rc) memcpy(out, &gLens, sizeof gLens);
    IOLockUnlock(gServeLock);
    return rc;
}

IOReturn Sm8475CameraUserClient::liveMethod(uint32_t selector, IOExternalMethodArguments *a)
{
    if (selector != kSm8475CameraLiveWait && selector != kSm8475CameraLiveRelease)
        IOLog("liuqin camera: client liveMethod selector=%u\n", selector);
    if (selector == kSm8475CameraLiveStart) {
        if (!a->structureInput || a->structureInputSize != sizeof(Sm8475CameraLiveStartArgs) || a->structureOutputSize)
            return kIOReturnBadArgument;
        Sm8475CameraLiveStartArgs args;
        memcpy(&args, a->structureInput, sizeof args);
        return startLive(args);
    }
    if (selector == kSm8475CameraLiveLens) {
        if (!a->structureInput || a->structureInputSize != sizeof(Sm8475CameraLiveLensArgs) ||
            !a->structureOutput || a->structureOutputSize != sizeof gLens) return kIOReturnBadArgument;
        Sm8475CameraLiveLensArgs args;
        memcpy(&args, a->structureInput, sizeof args);
        return liveLens(args, a->structureOutput);
    }
    Sm8475CameraLiveReleaseArgs release = {};
    if (selector == kSm8475CameraLiveRelease) {
        if (!a->structureInput || a->structureInputSize != sizeof release || a->structureOutputSize)
            return kIOReturnBadArgument;
        memcpy(&release, a->structureInput, sizeof release);
        if (release.version != kSm8475CameraLiveVersion || release.slot >= kSm8475CameraSlots) return kIOReturnBadArgument;
    } else {
        const size_t size = selector == kSm8475CameraLiveWait ? sizeof(Sm8475CameraLiveFrame) : sizeof(Sm8475CameraLiveStatus);
        if (a->structureInputSize || !a->structureOutput || a->structureOutputSize != size) return kIOReturnBadArgument;
    }
    IOLockLock(gServeLock);
    IOReturn rc = kIOReturnNotOpen;
    if (closed_ || !token_ || token_ != gLiveToken) {IOLockUnlock(gServeLock); return rc;}
    switch (selector) {
    case kSm8475CameraLiveStop: {
        cancelLiveLocked();
        uint64_t deadline;
        clock_interval_to_deadline(4000, kMillisecondScale, &deadline);
        while (gLiveActive && token_ == gLiveToken) {
            if (IOLockSleepDeadline(gServeLock, &gLiveStatus, deadline, THREAD_UNINT) == THREAD_TIMED_OUT) break;
        }
        rc = token_ != gLiveToken ? kIOReturnNotOpen : gLiveActive ? kIOReturnTimeout : kIOReturnSuccess;
        if (!rc) memcpy(a->structureOutput, &gLiveStatus, sizeof gLiveStatus);
        break;
    }
    case kSm8475CameraLiveInfo:
        memcpy(a->structureOutput, &gLiveStatus, sizeof gLiveStatus);
        rc = kIOReturnSuccess;
        break;
    case kSm8475CameraLiveWait: {
        uint64_t deadline;
        clock_interval_to_deadline(250, kMillisecondScale, &deadline);
        while (!closed_ && token_ == gLiveToken) {
            const unsigned best = leaseOldest(gSlotState, gSlots);
            if (best < kSm8475CameraSlots) {
                memcpy(a->structureOutput, &gSlots[best], sizeof(Sm8475CameraLiveFrame));
                rc = kIOReturnSuccess;
                break;
            }
            if (!gLiveActive) {
                rc = gLiveStatus.state == kSm8475CameraFailed ? kIOReturnNotReady : kIOReturnTimeout;
                break;
            }
            const auto wake = IOLockSleepDeadline(gServeLock, &gLiveStatus, deadline, THREAD_ABORTSAFE);
            if (wake != THREAD_AWAKENED) {
                rc = wake == THREAD_TIMED_OUT ? kIOReturnTimeout : kIOReturnAborted;
                break;
            }
        }
        break;
    }
    case kSm8475CameraLiveRelease:
        rc = kIOReturnBadArgument;
        if (releaseLease(gSlotState, gSlots, release)) rc = kIOReturnSuccess;
        break;
    default:
        rc = kIOReturnUnsupported;
        break;
    }
    IOLockUnlock(gServeLock);
    return rc;
}

IOReturn Sm8475CameraUserClient::externalMethod(uint32_t selector, IOExternalMethodArguments *a, IOExternalMethodDispatch *,
                                                OSObject *, void *)
{
    if (!a || a->scalarInputCount || a->scalarOutputCount || !gServeLock) return kIOReturnBadArgument;
    if (selector >= kSm8475CameraLiveStart && selector <= kSm8475CameraLiveLens) {
        IOReturn rc = liveMethod(selector, a);
        if (selector != kSm8475CameraLiveWait && selector != kSm8475CameraLiveRelease)
            IOLog("liuqin camera: client selector=%u rc=0x%x\n", selector, rc);
        return rc;
    }
    return kIOReturnUnsupported;
}

IOReturn Sm8475CameraUserClient::clientMemoryForType(UInt32 type, IOOptionBits *options, IOMemoryDescriptor **memory)
{
    if (!gServeLock) return kIOReturnNotReady;
    IOLockLock(gServeLock);
    IOBufferMemoryDescriptor *buffer = nullptr;
    if (!closed_ && type == kSm8475CameraMemoryRing) buffer = ring_;
    if (buffer) buffer->retain();
    IOLockUnlock(gServeLock);
    if (!buffer) return kIOReturnBadArgument;
    *memory = buffer;
    *options = kIOMapReadOnly;
    return kIOReturnSuccess;
}

static bool publishCameraService()
{
    IOLog("liuqin camera: publish begin\n");
    IOSleep(20);
    void *handle = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
    if (!handle) {IOLog("liuqin camera: publish preModLoad failed\n"); IOSleep(20); return false;}
    sm8475_camera_static_init();
    IOReturn post = OSMetaClass::postModLoad(handle);
    if (post) {IOLog("liuqin camera: publish postModLoad failed 0x%x\n", post); IOSleep(20); return false;}
    IOLog("liuqin camera: publish classes registered\n");
    IOSleep(20);
    Sm8475Camera *service = OSTypeAlloc(Sm8475Camera);
    if (!service || !service->init() || !service->attach(IOService::getPlatform())) {
        IOLog("liuqin camera: publish alloc/attach failed service=%llx init?\n", (unsigned long long)(uintptr_t)service);
        IOSleep(20);
        if (service) service->release();
        return false;
    }
    IOLog("liuqin camera: publish attached\n");
    IOSleep(20);
    if (!service->start(IOService::getPlatform())) {
        IOLog("liuqin camera: publish start failed\n");
        IOSleep(20);
        service->detach(IOService::getPlatform());
        service->release();
        return false;
    }
    IOLog("liuqin camera: publish done\n");
    IOSleep(20);
    return true;
}

[[noreturn]] static void serveLoop()
{
    IOLockLock(gServeLock);
    gLiveServing = true;
    IOLockUnlock(gServeLock);
    for (;;) {
        IOLockLock(gServeLock);
        while (!gLiveActive) IOLockSleep(gServeLock, &gLiveActive, THREAD_UNINT);
        const uint32_t sensor = gLiveSensor;
        const uint32_t antiBandingHz = gLiveAntiBandingHz;
        IOLockUnlock(gServeLock);
        IOLog("liuqin camera: serve loop wake sensor=%u\n", sensor);
        IOSleep(40);
        bool ok = startCaptureHardware();
        if (ok) {
            IOLockLock(gServeLock);
            gLiveStatus.state = kSm8475CameraStreaming;
            IOLockUnlock(gServeLock);
            captureLoop(sensor, antiBandingHz);
        } else {
            IOLog("liuqin camera: capture start failed err=0x%x\n", native_camera_stats[CamError]);
            stopCaptureHardware();
        }
        IOLockLock(gServeLock);
        if (!ok) {
            gLiveStatus.state = kSm8475CameraFailed;
            gLiveStatus.failedStep = 1;
            gLiveStatus.cleanOff = gCamera.sensorUp ? 0 : 1;
        } else {
            gLiveStatus.state = kSm8475CameraStopped;
            gLiveStatus.cleanOff = 1;
        }
        gLiveActive = false;
        gLiveMemory = nullptr;
        IOLockWakeup(gServeLock, &gLiveStatus, false);
        IOLockUnlock(gServeLock);
    }
}

static void cameraHeartbeat(void *, wait_result_t)
{
    thread_set_thread_name(current_thread(), "qcom-cam-hb");
    for (unsigned i = 0; i < 100000; ++i) {
        IOSleep(2000);
        uint32_t vq0 = 0, vq1 = 0;
        if (gCamera.streamClocks && gCamera.vfe.va) {
            vq0 = rd32(gCamera.vfe.va, vfeWmReg(kVfeAddrStatus0 + 8u));
            vq1 = rd32(gCamera.vfe.va, vfeWmReg(kVfeAddrStatus0 + 12u));
        }
        IOLog("liuqin camera: hb active=%d state=%u seq=%llu prod=%u drop=%u err=0x%x flags=%x csid=%x/%x/%x/%x w=%x/%x/%x/%x sum=%x vq=%x/%x\n",
              gLiveActive ? 1 : 0, gLiveStatus.state, (unsigned long long)gFrameSequence,
              gLiveProduced, gLiveDropped, native_camera_stats[CamError], native_camera_stats[CamFlags],
              gCamLastCsid[0], gCamLastCsid[1], gCamLastCsid[2], gCamLastCsid[3],
              gCamLastWord[0], gCamLastWord[1], gCamLastWord[2], gCamLastWord[3], gCamLastSum, vq0, vq1);
    }
    thread_terminate(current_thread());
}

static void cameraWorker(void *, wait_result_t)
{
    thread_set_thread_name(current_thread(), "qcom-camera");
    IOLog("liuqin camera: worker start prev=%d test=%d\n", gCamPrev, gCamTest);
    IOSleep(30);
    if (gCamPrev || gCamTest) dumpPreviousLog();
    CameraState &s = gCamera;
    memset(&s, 0, sizeof s);
    s.startTicks = mach_absolute_time();
    setStage(1);
    setFlag(kFlagMode);
    bool ok = bringUpClocksAndGcc();
    if (ok) ok = sensorProbeId();
    // Always leave the sensor unpowered after the probe.
    if (s.sensorUp || s.ldoc1Enabled || s.mclkEnabled) sensorPowerOff();
    sensorPowerOff();   // idempotent; restores pins if partially powered
    setStage(ok ? 99 : (int32_t)(-(int32_t)(native_camera_stats[CamStage] ? native_camera_stats[CamStage] : 1)));
    native_camera_stats[CamElapsedMs] = (uint32_t)elapsedMs();
    native_camera_stats[CamState] = (native_camera_stats[CamFlags] & (kFlagRestored | kFlagIdOk)) ==
                                            (kFlagRestored | kFlagIdOk) ? 0u : 1u;
    if (ok) {
        if (!ensureDma()) {
            IOLog("liuqin camera: dma setup failed err=0x%x\n", native_camera_stats[CamError]);
            __atomic_store_n(&gCamTestDone, true, __ATOMIC_RELEASE);
            thread_terminate(current_thread());
            return;
        }
        if (gCamTest) {
            IOLog("liuqin camera: selftest stage=%d begin\n", gCamTest);
            const bool testOk = startCaptureHardware(gCamTest);
            uint64_t frames = 0;
            if (testOk && gCamTest >= 8) {
                IOLog("liuqin camera: selftest capture poll begin\n");
                for (unsigned waited = 0; waited < 1000; ++waited) {
                    bool bufDone = false;
                    if (csidPoll(&bufDone) && bufDone) {
                        ++frames;
                        if (frames == 1) IOLog("liuqin camera: selftest first frame done\n");
                    }
                    IOSleep(1);
                }
            }
            if (testOk) stopCaptureHardware();
            const uint32_t vfeHw = (testOk && gCamera.streamClocks && gCamera.vfe.va) ? rd32(gCamera.vfe.va, 0u) : 0u;
            IOLog("liuqin camera: selftest finished stage=%d ok=%u frames=%llu err=0x%x vfehw=%x\n",
                  gCamTest, testOk ? 1u : 0u, (unsigned long long)frames, native_camera_stats[CamError], vfeHw);
            __atomic_store_n(&gCamTestDone, true, __ATOMIC_RELEASE);
            for (unsigned report = 0; report < 400; ++report) {
                IOLog("liuqin camera: selftest summary stage=%d ok=%u frames=%llu err=0x%x state=%x/%x/%x/%x vfehw=%x\n",
                      gCamTest, testOk ? 1u : 0u, (unsigned long long)frames, native_camera_stats[CamError],
                      gCamera.csid.va ? rd32(gCamera.csid.va, kCsidTopStatus) : 0u,
                      gCamera.csid.va ? rd32(gCamera.csid.va, kCsidBufStatus) : 0u,
                      gCamera.csid.va ? rd32(gCamera.csid.va, kCsidRxStatus) : 0u,
                      gCamera.csid.va ? rd32(gCamera.csid.va, kCsidRdiStatus) : 0u, vfeHw);
                IOSleep(3000);
            }
            thread_terminate(current_thread());
            return;
        }
        gHardwareReady = true;
        IOLog("liuqin camera: probe ok, publishing service\n");
        if (!publishCameraService()) {
            IOLog("liuqin camera: service publication failed\n");
            gHardwareReady = false;
            thread_terminate(current_thread());
            return;
        }
        if (!gCamTest) {
            thread_t hb = nullptr;
            if (kernel_thread_start(cameraHeartbeat, nullptr, &hb) == KERN_SUCCESS) thread_deallocate(hb);
        }
        serveLoop();
    }
    IOLog("liuqin camera: probe failed stage=%d id=0x%x err=0x%x\n", (int32_t)native_camera_stats[CamStage],
          native_camera_stats[CamId], native_camera_stats[CamError]);
    __atomic_store_n(&gCamTestDone, true, __ATOMIC_RELEASE);
    thread_terminate(current_thread());
}

extern "C" volatile uint32_t native_camera_stats[24] = {};
extern "C" void liuqin_camera_probe(void);

extern "C" void liuqin_camera_probe(void)
{
    unsigned mode = 0;
    const bool found = PE_parse_boot_argn("cam", &mode, sizeof mode);
    if (!PE_parse_boot_argn("camtest", &gCamTest, sizeof gCamTest)) gCamTest = 0;
    if (!PE_parse_boot_argn("camprev", &gCamPrev, sizeof gCamPrev)) gCamPrev = 0;
    unsigned arg = 0;
    if (PE_parse_boot_argn("camtestpat", &arg, sizeof arg)) gCamTestPat = arg;
    if (PE_parse_boot_argn("camexp", &arg, sizeof arg)) gCamExposureOverride = arg;
    if (PE_parse_boot_argn("camgain", &arg, sizeof arg)) gCamGainOverride = arg;
    gCamCurrentExp = gCamExposureOverride ? gCamExposureOverride : kCameraExposureDefault;
    gCamCurrentGain = gCamGainOverride ? gCamGainOverride : kCameraGainDefault;
    gCamAeEnabled = !gCamExposureOverride && !gCamGainOverride;
    IOLog("liuqin camera: probe call found=%u cam=%u test=%d prev=%d ext=%x/%x/%u\n",
          found ? 1u : 0u, mode, gCamTest, gCamPrev, gCamExposureOverride, gCamGainOverride, gCamTestPat);
    IOSleep(30);
    if (!found || !mode) return;
    static bool started;
    if (started) {IOLog("liuqin camera: probe duplicate call\n"); return;}
    started = true;
    gServeLock = IOLockAlloc();
    gSequenceLock = IOLockAlloc();
    gCciLock = IORecursiveLockAlloc();
    if (!gServeLock || !gSequenceLock || !gCciLock) {
        IOLog("liuqin camera: probe lock alloc failed\n");
        if (gServeLock) IOLockFree(gServeLock);
        if (gSequenceLock) IOLockFree(gSequenceLock);
        if (gCciLock) IORecursiveLockFree(gCciLock);
        gServeLock = gSequenceLock = nullptr;
        gCciLock = nullptr;
        return;
    }
    thread_t thread = nullptr;
    const kern_return_t startRc = kernel_thread_start(cameraWorker, nullptr, &thread);
    IOLog("liuqin camera: probe thread start rc=0x%x\n", startRc);
    IOSleep(30);
    if (startRc == KERN_SUCCESS) thread_deallocate(thread);
    if (startRc == KERN_SUCCESS && gCamTest) {
        for (unsigned waited = 0; waited < 2400 && !__atomic_load_n(&gCamTestDone, __ATOMIC_ACQUIRE); ++waited) {
            IOSleep(50);
            if ((waited % 10) == 9 && gCamera.camcc.va) {
                volatile uint8_t *cc = gCamera.camcc.va;
                IOLog("liuqin camera: wait %u ife=%x ifecfg=%x titan=%x br=%x/%x/%x cci=%x cci_rcg=%x/%x rcg=%x rcgcfg=%x hf=%x\n",
                      waited, rd32(cc, kGdscIfe0), rd32(cc, kGdscIfe0 + kGdscCfg), rd32(cc, kGdscTitanTop),
                      rd32(cc, kCcIfe0), rd32(cc, kCcCpasIfe0), rd32(cc, kCcIfe0FastAhb),
                      rd32(cc, kCcCci0), rd32(cc, kCcCci0Rcg), rd32(cc, kCcCci0Rcg + kRcgCfg),
                      rd32(cc, kCcIfe0Rcg), rd32(cc, kCcIfe0Rcg + kRcgCfg), rd32(gCamera.gcc.va, kGccCameraHfAxi));
            }
        }
        IOLog("liuqin camera: selftest wait done done=%d\n", __atomic_load_n(&gCamTestDone, __ATOMIC_ACQUIRE) ? 1 : 0);
        IOSleep(200);
    }
}
