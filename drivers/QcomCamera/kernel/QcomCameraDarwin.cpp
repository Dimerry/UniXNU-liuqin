/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * QcomCameraDarwin.cpp - XNU/IOKit kernel bridge for SM8550 dual cameras (sheng).
 *
 * Uses:
 *   - IODeviceMemory for CAMSS/CAMCC/GCC/TLMM/APPS_RSC/APPS_SMMU/CMD_DB MMIO mappings.
 *   - IOBufferMemoryDescriptor with 16K-page-compatible 40-bit-safe (<=1 TiB, 256B-aligned)
 *     shared ping-pong DMA buffers (~11.2 MiB x 2).
 *   - AppsSmmuLock weak hooks to serialize APPS SMMU stream programming across drivers.
 *   - armcpu_spi_attach weak hook for CSID_LITE0 (SPI 605, Rear S5KJN1) and
 *     CSID_LITE1 (SPI 376, Front OV32D40) hardware interrupts.
 */
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLocks.h>
#include <kern/thread.h>
#include <kern/sched_prim.h>
#include <kern/clock.h>
#include <mach/vm_param.h>
#include <pexpert/pexpert.h>
#include <string.h>

#include "QcomCameraDarwin.h"
#include "QcomCamCci.h"
#include "QcomCamAutofocus.h"
#include "QcomCamIsp.h"

struct YudiCamIspStats {
    uint32_t avg_r, avg_g, avg_b, gain_r, gain_g, gain_b;
    uint16_t raw_quad[4];
    uint16_t raw_row4[8];
    uint32_t chroma_dev;
};
extern "C" {
extern volatile YudiCamIspStats yudi_cam_isp_stats;
bool sm8550_apps_smmu_lock(void) __attribute__((weak_import));
void sm8550_apps_smmu_unlock(void) __attribute__((weak_import));
int  armcpu_spi_attach(uint32_t spi, bool level, void (*handler)(void *), void *ctx,
                       uint32_t *out_intid, uint64_t *out_flags) __attribute__((weak_import));
volatile int32_t native_camera_stats[16];
}

namespace {

constexpr size_t   kSharedDmaBytes = (S5KJN1_RAW_BYTES + 16383u) & ~16383u; /* 16 KiB aligned */
constexpr uint64_t kDmaMask40      = 0x00000000FFFFFF00ull; /* SM8475 Titan 680: 32-bit PA (< 4 GiB), 256 B aligned */
constexpr uint32_t kDefaultTcsIdx  = 4u; /* SM8475 Active TCS 4 (serialized under AppsSmmuLock) */

struct MmioRegion {
    IOMemoryMap *map = nullptr;
    uintptr_t    va  = 0;
    size_t       sz  = 0;
};

struct DmaBuf {
    IOBufferMemoryDescriptor *desc  = nullptr;
    IOMemoryMap              *map   = nullptr;
    uint8_t                  *va    = nullptr;
    uint64_t                  pa    = 0;
    size_t                    bytes = 0;
};

struct CameraBridge {
    IOLock          *lock = nullptr;
    MmioRegion       reg[QCOM_CAM_REG_COUNT]{};
    MmioRegion       cmdDb{};
    DmaBuf           sharedDma[2]{};
    QcomCamPipeline  pipe{};
    uint32_t         irqIntid[QCOM_CAM_ACTIVE_STREAMS]{};
    bool             irqAttached[QCOM_CAM_ACTIVE_STREAMS]{};
    bool             initialized = false;
    bool             lazyMode = false;
    uint32_t         lazySmmuCb = 0xFFFFFFFFu;
    volatile uint32_t probeInProgress = 0u;
    volatile uint8_t irqBusy[QCOM_CAM_ACTIVE_STREAMS]{};
    volatile uint32_t pollRunning = 0u;
    volatile uint32_t pollStopReq = 0u;
    volatile uint32_t pollActiveIdx = 0u;
    volatile uint32_t frameSeq[QCOM_CAM_ACTIVE_STREAMS]{};
    uint32_t         aeExpLines[QCOM_CAM_ACTIVE_STREAMS]{ 1024u, 5200u };
    uint16_t         aeGainReg[QCOM_CAM_ACTIVE_STREAMS]{ 256u, 704u };
    uint32_t         aeFrameCount[QCOM_CAM_ACTIVE_STREAMS]{};
    bool             ispDiagLogged[QCOM_CAM_ACTIVE_STREAMS]{};
};

CameraBridge gCam;
static volatile uint32_t gLensPos = 0;
static volatile int32_t  gAfState = QCOM_AF_OFF;
static volatile uint32_t gAfTrigger = 0;
static volatile uint32_t gAfRunning = 0;
#if defined(__aarch64__) && !defined(QCOM_CAM_HOST_STUB)
inline size_t dcacheLineSize()
{
    uint64_t ctr = 0u;
    __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
    const size_t line = 4u << ((ctr >> 16) & 15u);
    return line ? line : 64u;
}
#endif

inline void dcacheCleanInv(const void *addr, size_t len)
{
    if (!addr || len == 0u) return;
#if defined(__aarch64__) && !defined(QCOM_CAM_HOST_STUB)
    const size_t line = dcacheLineSize();
    uintptr_t p = reinterpret_cast<uintptr_t>(addr) & ~(line - 1u);
    const uintptr_t end = reinterpret_cast<uintptr_t>(addr) + len;
    for (; p < end; p += line) {
        __asm__ volatile("dc civac, %0" :: "r"(p) : "memory");
    }
    __asm__ volatile("dsb sy" ::: "memory");
#else
    (void)addr;
    (void)len;
#endif
}

inline void dcacheInval(const void *addr, size_t len)
{
    if (!addr || len == 0u) return;
#if defined(__aarch64__) && !defined(QCOM_CAM_HOST_STUB)
    const size_t line = dcacheLineSize();
    uintptr_t p = reinterpret_cast<uintptr_t>(addr) & ~(line - 1u);
    const uintptr_t end = reinterpret_cast<uintptr_t>(addr) + len;
    for (; p < end; p += line) {
        __asm__ volatile("dc civac, %0" :: "r"(p) : "memory");
    }
    __asm__ volatile("dsb sy" ::: "memory");
#else
    (void)addr;
    (void)len;
#endif
}

inline size_t frameInvalBytes(const QcomCamStreamState &s)
{
    const QcomCamSensorDesc *d = qcom_cam_sensor_desc(s.sensor_id);
    if (d && d->raw_bytes > 0u && d->raw_bytes < s.dma_bytes) {
        return d->raw_bytes;
    }
    return s.dma_bytes;
}

uint32_t mmioRd32(void *ctx, uint32_t region, uint32_t off)
{
    auto *b = static_cast<CameraBridge *>(ctx);
    if (!b || region >= QCOM_CAM_REG_COUNT || !b->reg[region].va) return 0u;
    if (off + 4u > b->reg[region].sz) return 0u;
#if defined(__aarch64__) && !defined(QCOM_CAM_HOST_STUB)
    __asm__ volatile("dsb sy" ::: "memory");
#endif
    const uint32_t v = *reinterpret_cast<volatile uint32_t *>(b->reg[region].va + off);
#if defined(__aarch64__) && !defined(QCOM_CAM_HOST_STUB)
    __asm__ volatile("dsb ld" ::: "memory");
#endif
    return v;
}

void mmioWr32(void *ctx, uint32_t region, uint32_t off, uint32_t val)
{
    auto *b = static_cast<CameraBridge *>(ctx);
    if (!b || region >= QCOM_CAM_REG_COUNT || !b->reg[region].va) return;
    if (off + 4u > b->reg[region].sz) return;
#if defined(__aarch64__) && !defined(QCOM_CAM_HOST_STUB)
    __asm__ volatile("dsb st" ::: "memory");
#endif
    *reinterpret_cast<volatile uint32_t *>(b->reg[region].va + off) = val;
#if defined(__aarch64__) && !defined(QCOM_CAM_HOST_STUB)
    __asm__ volatile("dsb sy" ::: "memory");
#endif
}

void opsUdelay(void *, uint32_t us) { IODelay(us); }
void opsMsleep(void *, uint32_t ms) { IOSleep(ms); }

int opsSmmuLock(void *)
{
    if (&sm8550_apps_smmu_lock && &sm8550_apps_smmu_unlock) {
        return sm8550_apps_smmu_lock() ? 1 : 0;
    }
    return 1;
}

void opsSmmuUnlock(void *)
{
    if (&sm8550_apps_smmu_unlock) sm8550_apps_smmu_unlock();
}

bool mapRegion(MmioRegion &r, uint64_t pa, size_t sz)
{
    /* Align down to PAGE_SIZE (16 KiB on 16K hybrid XNU) and add page offset to r.va */
    const uint64_t mask = static_cast<uint64_t>(PAGE_SIZE) - 1ull;
    const uint64_t alignedPa = pa & ~mask;
    const size_t pageOff = static_cast<size_t>(pa - alignedPa);
    const size_t alignedSz = (sz + pageOff + static_cast<size_t>(mask)) & ~static_cast<size_t>(mask);
    IODeviceMemory *mem = IODeviceMemory::withRange(alignedPa, alignedSz);
    if (!mem) return false;
    const IOOptionBits opts = static_cast<IOOptionBits>(kIOMapAnywhere) |
                              static_cast<IOOptionBits>(kIOMapInhibitCache);
    r.map = mem->map(opts);
    mem->release();
    if (!r.map) return false;
    const uintptr_t baseVa = static_cast<uintptr_t>(r.map->getVirtualAddress());
    if (!baseVa) { r.map->release(); r.map = nullptr; return false; }
    r.va = baseVa + pageOff;
    r.sz = sz;
    return true;
}

void unmapRegion(MmioRegion &r)
{
    if (r.map) {
        r.map->release();
        r.map = nullptr;
    }
    r.va = 0u;
    r.sz = 0u;
}

bool allocSharedDma(DmaBuf &d, size_t bytes)
{
    /* SM8475 (yudi): XNU's managed vm_page pool lives in high DRAM (>= 0x800000000),
     * so inTaskWithPhysicalMask(< 4 GiB) always fails and triggers global zone_gc()!
     * Map two dedicated < 4 GiB ping-pong slots inside verified unreserved DXE Heap
     * Conventional DRAM (0xF8000000..0xFFC00000, WRITE_BACK_XN; 0xFB000000+ is Audio/DSP):
     *   sharedDma[0] = 0xF8000000 (11.22 MiB <= 16 MiB)
     *   sharedDma[1] = 0xF9400000 (11.22 MiB <= 12 MiB, ends at 0xF9F38000 < 0xFA000000) */
    (void)kDmaMask40;
    if (d.va && d.map && d.bytes >= bytes) return true;
    const uint64_t slotPa = (&d == &gCam.sharedDma[0]) ? 0xF8000000ULL
                          : ((&d == &gCam.sharedDma[1]) ? 0xF9400000ULL : 0ULL);
    const size_t pmask = static_cast<size_t>(PAGE_SIZE) - 1u;
    const size_t mapBytes = (bytes + pmask) & ~pmask;
    if (!slotPa || !bytes || mapBytes > 0x00C00000u || slotPa + mapBytes > 0xFA000000ULL) {
        return false;
    }
    IODeviceMemory *mem = IODeviceMemory::withRange(slotPa, mapBytes);
    if (!mem) return false;
    const IOOptionBits mopts = static_cast<IOOptionBits>(kIOMapAnywhere) |
                               static_cast<IOOptionBits>(kIOMapCopybackCache);
    d.map = mem->map(mopts);
    mem->release();
    d.desc = nullptr;
    if (!d.map) return false;
    d.va = reinterpret_cast<uint8_t *>(d.map->getVirtualAddress());
    if (!d.va) {
        d.map->release();
        d.map = nullptr;
        return false;
    }
    d.pa = slotPa;
    d.bytes = bytes;
    memset(d.va, 0, bytes);
    dcacheCleanInv(d.va, bytes);
    return true;
}

void freeSharedDma(DmaBuf &d)
{
    if (d.map) {
        d.map->release();
        d.map = nullptr;
    }
    if (d.desc) {
        d.desc->complete();
        d.desc->release();
        d.desc = nullptr;
    }
    d.va = nullptr;
    d.pa = 0ull;
    d.bytes = 0u;
}

void syncStats()
{
    native_camera_stats[1]  = static_cast<int32_t>(gCam.pipe.bringup.rpmh_mask);
    native_camera_stats[2]  = static_cast<int32_t>(gCam.pipe.streams[0].probed);
    native_camera_stats[3]  = static_cast<int32_t>(gCam.pipe.streams[0].chip_id);
    native_camera_stats[4]  = static_cast<int32_t>(gCam.pipe.streams[0].probe_err);
    native_camera_stats[5]  = static_cast<int32_t>(gCam.pipe.streams[1].probed);
    native_camera_stats[6]  = static_cast<int32_t>(gCam.pipe.streams[1].chip_id);
    native_camera_stats[7]  = static_cast<int32_t>(gCam.pipe.streams[1].probe_err);
    native_camera_stats[8]  = static_cast<int32_t>(gCam.pipe.depth_probed);
    native_camera_stats[9]  = static_cast<int32_t>(gCam.pipe.depth_chip_id);
    native_camera_stats[10] = static_cast<int32_t>(gCam.pipe.streams[0].hw_frames);
    native_camera_stats[11] = static_cast<int32_t>(gCam.pipe.streams[1].hw_frames);
    native_camera_stats[12] = static_cast<int32_t>(gCam.pipe.streams[0].isr_count);
    native_camera_stats[13] = static_cast<int32_t>(gCam.pipe.streams[1].isr_count);
    native_camera_stats[14] = static_cast<int32_t>(gCam.pipe.smmu_cb);
    native_camera_stats[15] = static_cast<int32_t>(gCam.pipe.cci0_ver);
}

void csidIrqDispatch(uint32_t idx)
{
    if (idx >= QCOM_CAM_ACTIVE_STREAMS) return;
    if (__atomic_exchange_n(&gCam.irqBusy[idx], 1u, __ATOMIC_ACQUIRE) != 0u) return;
    int frameReady = 0;
    if (qcom_cam_pipeline_isr(&gCam.pipe, idx, &frameReady) && frameReady) {
        __atomic_fetch_add(&gCam.frameSeq[idx], 1u, __ATOMIC_RELEASE);
        thread_wakeup(reinterpret_cast<event_t>(const_cast<uint32_t *>(&gCam.frameSeq[idx])));
    }
    syncStats();
    __atomic_store_n(&gCam.irqBusy[idx], 0u, __ATOMIC_RELEASE);
}

void cameraPollThread(void *, wait_result_t)
{
    uint32_t lastIdx = 0xFFFFFFFFu;
    uint32_t lastFr  = 0u;
    uint32_t stallTicks = 0u;
    while (!__atomic_load_n(&gCam.pollStopReq, __ATOMIC_ACQUIRE)) {
        const uint32_t idx = __atomic_load_n(&gCam.pollActiveIdx, __ATOMIC_ACQUIRE);
        if (idx < QCOM_CAM_ACTIVE_STREAMS &&
            __atomic_load_n(&gCam.pipe.streams[idx].streaming, __ATOMIC_ACQUIRE)) {
            csidIrqDispatch(idx);
            const uint32_t fr = gCam.pipe.streams[idx].hw_frames;
            if (idx != lastIdx || fr != lastFr) {
                lastIdx = idx;
                lastFr = fr;
                stallTicks = 0u;
            } else if (++stallTicks == 60u) {
                /* Tier 1 (~120 ms stall): re-arm VFE WM addr + CSID RUP/AUP without dropping stream. */
                if (__atomic_exchange_n(&gCam.irqBusy[idx], 1u, __ATOMIC_ACQUIRE) == 0u) {
                    const QcomCamStreamState &s = gCam.pipe.streams[idx];
                    const QcomCamSensorDesc *d = qcom_cam_sensor_desc(s.sensor_id);
                    if (d && __atomic_load_n(&s.streaming, __ATOMIC_ACQUIRE)) {
                        const uint64_t pa = s.dma_pa[s.active_buf & 1u];
                        IOLog("[YUDI-CAM] stall(%u) tier=1 fr=%u isr=%u rx=0x%x rdi=0x%x -> rearm RUP/AUP\n",
                              idx, s.hw_frames, s.isr_count, s.rx_irq_last, s.rdi_irq_last);
                        gCam.pipe.ops.wr32(gCam.pipe.ops.ctx, d->csid_region, CSID780_RUP_AUP_CMD, 0U);
                        if (pa) (void)qcom_cam_vfe_wm_update(&gCam.pipe.ops, d->vfe_region, 0U, pa);
                        qcom_cam_csid_rup_aup(&gCam.pipe.ops, d->csid_region, 0U);
                    }
                    __atomic_store_n(&gCam.irqBusy[idx], 0u, __ATOMIC_RELEASE);
                }
            } else if (stallTicks == 150u) {
                /* Tier 2 (~300 ms stall): restart VFE WM write master under TryLock (deadlock-free). */
                if (IOLockTryLock(gCam.lock)) {
                    const QcomCamStreamState &s = gCam.pipe.streams[idx];
                    const QcomCamSensorDesc *d = qcom_cam_sensor_desc(s.sensor_id);
                    if (d && !__atomic_load_n(&gCam.pollStopReq, __ATOMIC_ACQUIRE) &&
                        __atomic_load_n(&s.streaming, __ATOMIC_ACQUIRE)) {
                        const uint64_t pa = s.dma_pa[s.active_buf & 1u];
                        IOLog("[YUDI-CAM] stall(%u) tier=2 fr=%u isr=%u rx=0x%x rdi=0x%x -> restart VFE WM\n",
                              idx, s.hw_frames, s.isr_count, s.rx_irq_last, s.rdi_irq_last);
                        qcom_cam_vfe_wm_stop(&gCam.pipe.ops, d->vfe_region, 0U);
                        qcom_cam_csid_rup_aup(&gCam.pipe.ops, d->csid_region, 0U);
                        IODelay(500u);
                        if (pa) {
                            (void)qcom_cam_vfe_wm_start(&gCam.pipe.ops, d->vfe_region, 0U, pa,
                                                        d->raw_stride, d->raw_height);
                            qcom_cam_csid_rup_aup(&gCam.pipe.ops, d->csid_region, 0U);
                        }
                    }
                    IOLockUnlock(gCam.lock);
                }
            } else if (stallTicks >= 300u) {
                /* Tier 3 (~600 ms stall): full clean pipeline bounce under TryLock (deadlock-free). */
                if (IOLockTryLock(gCam.lock)) {
                    if (!__atomic_load_n(&gCam.pollStopReq, __ATOMIC_ACQUIRE) &&
                        __atomic_load_n(&gCam.pipe.streams[idx].streaming, __ATOMIC_ACQUIRE) &&
                        gCam.sharedDma[0].va && gCam.sharedDma[1].va) {
                        IOLog("[YUDI-CAM] stall(%u) tier=3 fr=%u isr=%u rx=0x%x rdi=0x%x -> bounce pipeline\n",
                              idx, gCam.pipe.streams[idx].hw_frames, gCam.pipe.streams[idx].isr_count,
                              gCam.pipe.streams[idx].rx_irq_last, gCam.pipe.streams[idx].rdi_irq_last);
                        qcom_cam_pipeline_stop(&gCam.pipe, idx);
                        if (qcom_cam_pipeline_attach_dma(&gCam.pipe, idx,
                                gCam.sharedDma[0].va, gCam.sharedDma[0].pa,
                                gCam.sharedDma[1].va, gCam.sharedDma[1].pa,
                                static_cast<uint32_t>(kSharedDmaBytes), 1) == 0) {
                            (void)qcom_cam_pipeline_start(&gCam.pipe, idx);
                        }
                        lastFr = gCam.pipe.streams[idx].hw_frames;
                    }
                    IOLockUnlock(gCam.lock);
                }
                stallTicks = 0u;
            }
        } else {
            stallTicks = 0u;
        }
        IOSleep(2u);
    }
    __atomic_store_n(&gCam.pollRunning, 0u, __ATOMIC_RELEASE);
    thread_terminate(current_thread());
}

void startCamPoller(uint32_t idx)
{
    __atomic_store_n(&gCam.pollActiveIdx, idx, __ATOMIC_RELEASE);
    __atomic_store_n(&gCam.pollStopReq, 0u, __ATOMIC_RELEASE);
    if (__atomic_exchange_n(&gCam.pollRunning, 1u, __ATOMIC_ACQ_REL) == 0u) {
        thread_t thr = nullptr;
        if (kernel_thread_start(cameraPollThread, nullptr, &thr) == KERN_SUCCESS) {
            thread_deallocate(thr);
        } else {
            __atomic_store_n(&gCam.pollRunning, 0u, __ATOMIC_RELEASE);
        }
    }
}

void stopCamPoller()
{
    __atomic_store_n(&gCam.pollStopReq, 1u, __ATOMIC_RELEASE);
    for (uint32_t w = 0u; w < 200u && __atomic_load_n(&gCam.pollRunning, __ATOMIC_ACQUIRE); ++w) {
        IOSleep(1u);
    }
}

/* SM8475 Titan 680: GIC SPI unmask on CSID_LITE0/1 freezes XNU ArmCpu::interrupt().
 * Streaming-only 3 ms kernel poller (cameraPollThread) delivers full 30 fps with 0% idle CPU. */

bool mapAllHardware()
{
    struct RegEntry { uint32_t id; uint64_t pa; size_t sz; };
    static const RegEntry kRegs[] = {
        { QCOM_CAM_REG_APPS_RSC,     SM8550_CAM_PA_APPS_RSC,     SM8550_CAM_SZ_APPS_RSC },
        { QCOM_CAM_REG_GCC,          SM8550_CAM_PA_GCC,          SM8550_CAM_SZ_GCC },
        { QCOM_CAM_REG_TLMM,         SM8550_CAM_PA_TLMM,         SM8550_CAM_SZ_TLMM },
        { QCOM_CAM_REG_CAMCC,        SM8550_CAM_PA_CAMCC,        SM8550_CAM_SZ_CAMCC },
        { QCOM_CAM_REG_CCI0,         SM8550_CAM_PA_CCI0,         SM8550_CAM_SZ_CCI },
        { QCOM_CAM_REG_CCI1,         SM8550_CAM_PA_CCI1,         SM8550_CAM_SZ_CCI },
        { QCOM_CAM_REG_CSIPHY3,      SM8550_CAM_PA_CSIPHY3,      SM8550_CAM_SZ_CSIPHY },
        { QCOM_CAM_REG_CSIPHY4,      SM8550_CAM_PA_CSIPHY4,      SM8550_CAM_SZ_CSIPHY },
        { QCOM_CAM_REG_CSID_LITE0,   SM8550_CAM_PA_CSID_LITE0,   SM8550_CAM_SZ_CSID_LITE },
        { QCOM_CAM_REG_CSID_LITE1,   SM8550_CAM_PA_CSID_LITE1,   SM8550_CAM_SZ_CSID_LITE },
        { QCOM_CAM_REG_VFE_LITE0,    SM8550_CAM_PA_VFE_LITE0,    SM8550_CAM_SZ_VFE_LITE },
        { QCOM_CAM_REG_VFE_LITE1,    SM8550_CAM_PA_VFE_LITE1,    SM8550_CAM_SZ_VFE_LITE },
        { QCOM_CAM_REG_APPS_SMMU,    SM8550_CAM_PA_APPS_SMMU,    SM8550_CAM_SZ_APPS_SMMU },
        { QCOM_CAM_REG_CSID_WRAPPER, SM8550_CAM_PA_CSID_WRAPPER, SM8550_CAM_SZ_CSID_WRAPPER },
    };
    for (const auto &e : kRegs) {
        if (!mapRegion(gCam.reg[e.id], e.pa, e.sz)) return false;
    }
    return mapRegion(gCam.cmdDb, SM8550_CAM_PA_CMD_DB, SM8550_CAM_SZ_CMD_DB);
}

void unmapAllHardware()
{
    for (uint32_t i = 0; i < QCOM_CAM_REG_COUNT; i++) unmapRegion(gCam.reg[i]);
    unmapRegion(gCam.cmdDb);
}

} // namespace

extern "C" int qcom_camera_prepare_smmu_only(void)
{
    if (gCam.initialized || gCam.lazyMode) return 0;
    MmioRegion smmu{};
    if (!mapRegion(smmu, SM8550_CAM_PA_APPS_SMMU, SM8550_CAM_SZ_APPS_SMMU)) {
        return -2;
    }
    gCam.reg[QCOM_CAM_REG_APPS_SMMU] = smmu;
    const QcomCamOps ops = {
        &gCam, mmioRd32, mmioWr32, opsUdelay, opsMsleep,
        nullptr, nullptr, opsSmmuLock, opsSmmuUnlock,
    };
    uint32_t cb = 0xFFFFFFFFu;
    const int rc = qcom_cam_smmu_ensure_bypass_range(&ops, 0ULL, 0ULL, &cb);
    unmapRegion(gCam.reg[QCOM_CAM_REG_APPS_SMMU]);
    if (rc != 0) {
        IOLog("[YUDI-CAM] lazy SMMU pre-arm failed rc=%d\n", rc);
        return rc;
    }
    gCam.lazySmmuCb = cb;
    gCam.lazyMode = true;
    native_camera_stats[0] = 3; /* lazy-armed (0 mW hardware off until first capture) */
    native_camera_stats[14] = static_cast<int32_t>(cb);
    IOLog("[YUDI-CAM] lazy armed: apps-smmu cb=%u (0 mW until first capture)\n", cb);
    return 0;
}

extern "C" int qcom_camera_probe(void)
{
    if (gCam.initialized) return 0;
    if (__atomic_exchange_n(&gCam.probeInProgress, 1u, __ATOMIC_ACQ_REL) != 0u) {
        for (unsigned w = 0u; w < 200u && __atomic_load_n(&gCam.probeInProgress, __ATOMIC_ACQUIRE); ++w) {
            IOSleep(10u);
        }
        return gCam.initialized ? 0 : -11;
    }
    gCam.lock = IOLockAlloc();
    if (!gCam.lock) {
        native_camera_stats[0] = -1;
        __atomic_store_n(&gCam.probeInProgress, 0u, __ATOMIC_RELEASE);
        return -1;
    }
    if (!mapAllHardware()) {
        unmapAllHardware();
        IOLockFree(gCam.lock);
        gCam.lock = nullptr;
        native_camera_stats[0] = -2;
        __atomic_store_n(&gCam.probeInProgress, 0u, __ATOMIC_RELEASE);
        return -2;
    }

    uint8_t *dbCopy = static_cast<uint8_t *>(IOMallocData(SM8550_CAM_SZ_CMD_DB));
    if (!dbCopy) {
        unmapAllHardware();
        IOLockFree(gCam.lock);
        gCam.lock = nullptr;
        native_camera_stats[0] = -3;
        __atomic_store_n(&gCam.probeInProgress, 0u, __ATOMIC_RELEASE);
        return -3;
    }
    for (uint32_t off = 0u; off < SM8550_CAM_SZ_CMD_DB; off += 4u) {
        const uint32_t w = *reinterpret_cast<volatile uint32_t *>(gCam.cmdDb.va + off);
        memcpy(dbCopy + off, &w, 4u);
    }

    const QcomCamOps ops = {
        &gCam,
        mmioRd32,
        mmioWr32,
        opsUdelay,
        opsMsleep,
        nullptr,
        nullptr,
        opsSmmuLock,
        opsSmmuUnlock,
    };
    qcom_cam_pipeline_init(&gCam.pipe, &ops);

    const int rc = qcom_cam_pipeline_bringup(&gCam.pipe, dbCopy, SM8550_CAM_SZ_CMD_DB, kDefaultTcsIdx);
    IOFreeData(dbCopy, SM8550_CAM_SZ_CMD_DB);
    if (rc != 0) {
        native_camera_stats[0] = -10 + rc;
        syncStats();
        unmapAllHardware();
        IOLockFree(gCam.lock);
        gCam.lock = nullptr;
        __atomic_store_n(&gCam.probeInProgress, 0u, __ATOMIC_RELEASE);
        return rc;
    }
    native_camera_stats[0] = 1;

    /* Pre-allocate shared 40-bit ping-pong DMA pool (immune to runtime fragmentation) */
    (void)allocSharedDma(gCam.sharedDma[0], kSharedDmaBytes);
    (void)allocSharedDma(gCam.sharedDma[1], kSharedDmaBytes);

    /* Attach hardware CSID_LITE interrupts (GIC INTID = SPI + 32, edge-rising per sm8550.dtsi). */
    /* Do NOT attach GIC SPI for CSID_LITE0/1 on SM8475 (bisected: unmasking SPI 359/468 freezes SoC).
     * CSID_TOP/BUF_DONE status latches cleanly for cameraPollThread (verified 32 fps, 0 freezes). */
    gCam.irqAttached[0] = false;
    gCam.irqAttached[1] = false;

    /* Park both sensors safely in low-power reset with MCLK1/2/5 gated until streaming starts */
    qcom_cam_pipeline_idle(&gCam.pipe);
    if (gCam.lazySmmuCb != 0xFFFFFFFFu && gCam.pipe.smmu_cb == 0xFFFFFFFFu) {
        gCam.pipe.smmu_cb = gCam.lazySmmuCb;
        gCam.pipe.bringup.smmu_cb = gCam.lazySmmuCb;
    }
    gCam.initialized = true;
    __atomic_store_n(&gCam.probeInProgress, 0u, __ATOMIC_RELEASE);
    native_camera_stats[0] = 2;
    syncStats();
    IOLog("[YUDI-CAM] Titan 680 probed: rpmh=0x%x gdscr=0x%x pll0=0x%x cci0=0x%x "
          "cbcr=(p3=0x%x p4=0x%x ife=0x%x csid=0x%x) "
          "front=%u(id=0x%x err=0x%x) rear=%u(id=0x%x err=0x%x) depth=%u(id=0x%x) mode=poll3ms\n",
          gCam.pipe.bringup.rpmh_mask, gCam.pipe.bringup.titan_gdscr, gCam.pipe.bringup.pll0_mode,
          gCam.pipe.cci0_ver, gCam.pipe.bringup.csiphy3_cbcr, gCam.pipe.bringup.csiphy4_cbcr,
          gCam.pipe.bringup.ife_lite_cbcr, gCam.pipe.bringup.csid_cbcr,
          gCam.pipe.streams[1].probed, gCam.pipe.streams[1].chip_id,
          gCam.pipe.streams[1].probe_err, gCam.pipe.streams[0].probed, gCam.pipe.streams[0].chip_id,
          gCam.pipe.streams[0].probe_err, gCam.pipe.depth_probed, gCam.pipe.depth_chip_id);
    return 0;
}

extern "C" void qcom_camera_shutdown(void)
{
    if (!gCam.initialized && !gCam.lock) return;
    __atomic_store_n(&gAfTrigger, 0u, __ATOMIC_RELEASE);
    for (unsigned i = 0; i < 200u && __atomic_load_n(&gAfRunning, __ATOMIC_ACQUIRE) != 0u; ++i) IOSleep(5);
    if (gCam.lock) IOLockLock(gCam.lock);
    stopCamPoller();
    qcom_cam_pipeline_idle(&gCam.pipe);
    freeSharedDma(gCam.sharedDma[0]);
    freeSharedDma(gCam.sharedDma[1]);
    unmapAllHardware();
    gCam.initialized = false;
    IOLock *lk = gCam.lock;
    gCam.lock = nullptr;
    if (lk) {
        IOLockUnlock(lk);
        IOLockFree(lk);
    }
    native_camera_stats[0] = 0;
}

extern "C" int qcom_camera_start(uint32_t idx)
{
    if (idx >= QCOM_CAM_ACTIVE_STREAMS) return -1;
    if (!gCam.initialized && gCam.lazyMode) {
        IOLog("[YUDI-CAM] lazy bringup triggered by start(%u)\n", idx);
        const int prc = qcom_camera_probe();
        if (prc != 0) return prc;
    }
    if (!gCam.initialized) return -1;
    IOLockLock(gCam.lock);
    if (!gCam.sharedDma[0].va || !gCam.sharedDma[1].va) {
        if (!allocSharedDma(gCam.sharedDma[0], kSharedDmaBytes) ||
            !allocSharedDma(gCam.sharedDma[1], kSharedDmaBytes)) {
            IOLockUnlock(gCam.lock);
            return -2;
        }
    }
    /* Ensure the other camera and poller are cleanly stopped before taking the shared DMA pool. */
    const uint32_t other = idx ^ 1u;
    if (other < QCOM_CAM_ACTIVE_STREAMS && gCam.pipe.streams[other].streaming) {
        stopCamPoller();
        qcom_cam_pipeline_stop(&gCam.pipe, other);
    }
    const int arc = qcom_cam_pipeline_attach_dma(
        &gCam.pipe, idx,
        gCam.sharedDma[0].va, gCam.sharedDma[0].pa,
        gCam.sharedDma[1].va, gCam.sharedDma[1].pa,
        static_cast<uint32_t>(kSharedDmaBytes), 1);
    if (arc != 0) {
        IOLockUnlock(gCam.lock);
        return arc;
    }
    memset(gCam.sharedDma[0].va, 0, kSharedDmaBytes);
    memset(gCam.sharedDma[1].va, 0, kSharedDmaBytes);
    dcacheCleanInv(gCam.sharedDma[0].va, kSharedDmaBytes);
    dcacheCleanInv(gCam.sharedDma[1].va, kSharedDmaBytes);
    gCam.aeExpLines[idx]    = (idx == 1u) ? 5200u : 1024u;
    gCam.aeGainReg[idx]     = (idx == 1u) ? 704u  : 256u;
    gCam.aeFrameCount[idx]  = 0u;
    gCam.ispDiagLogged[idx] = false;
    stopCamPoller();
    const int rc = qcom_cam_pipeline_start(&gCam.pipe, idx);
    if (rc == 0) {
        startCamPoller(idx);
    }
    syncStats();
    IOLog("[YUDI-CAM] start(%u) rc=%d smmu=%u wr_ok=%u wr_err=0x%x csid_ver=0x%x dma=(0x%llx,0x%llx)\n",
          idx, rc, gCam.pipe.smmu_cb, gCam.pipe.streams[idx].sensor_wr_ok,
          gCam.pipe.streams[idx].sensor_wr_err, gCam.pipe.streams[idx].csid_ver,
          (unsigned long long)gCam.sharedDma[0].pa, (unsigned long long)gCam.sharedDma[1].pa);
    IOLockUnlock(gCam.lock);
    return rc;
}

extern "C" void qcom_camera_stop(uint32_t idx)
{
    if (!gCam.initialized || idx >= QCOM_CAM_ACTIVE_STREAMS) return;
    if (idx == 0u) __atomic_store_n(&gAfTrigger, 0u, __ATOMIC_RELEASE);
    IOLockLock(gCam.lock);
    const bool wasStreaming = (gCam.pipe.streams[idx].streaming != 0);
    if (wasStreaming || __atomic_load_n(&gCam.pollActiveIdx, __ATOMIC_ACQUIRE) == idx) {
        stopCamPoller();
    }
    if (wasStreaming) {
        qcom_cam_pipeline_stop(&gCam.pipe, idx);
    }
    if (!gCam.pipe.streams[0].streaming && !gCam.pipe.streams[1].streaming) {
        qcom_cam_pipeline_idle(&gCam.pipe);
    }
    syncStats();
    IOLog("[YUDI-CAM] stop(%u) active=%u fr=%u isr=%u rx=0x%x rdi=0x%x\n",
          idx, wasStreaming ? 1u : 0u,
          gCam.pipe.streams[idx].hw_frames, gCam.pipe.streams[idx].isr_count,
          gCam.pipe.streams[idx].rx_irq_last, gCam.pipe.streams[idx].rdi_irq_last);
    IOLockUnlock(gCam.lock);
}

extern "C" void qcom_camera_idle(void)
{
    if (!gCam.initialized) return;
    IOLockLock(gCam.lock);
    stopCamPoller();
    qcom_cam_pipeline_idle(&gCam.pipe);
    syncStats();
    IOLockUnlock(gCam.lock);
}

extern "C" int qcom_camera_copy_nv12(uint32_t idx, uint8_t *nv12_dst, uint32_t dst_w, uint32_t dst_h)
{
    if (!gCam.initialized || idx >= QCOM_CAM_ACTIVE_STREAMS || !nv12_dst) return -1;
    IOLockLock(gCam.lock);
    const QcomCamStreamState &s = gCam.pipe.streams[idx];
    if (s.hw_frames == 0u || !s.dma_va[s.ready_buf & 1u]) {
        IOLockUnlock(gCam.lock);
        return -2;
    }
    dcacheInval(s.dma_va[s.ready_buf & 1u], frameInvalBytes(s));
    const int rc = qcom_cam_pipeline_copy_nv12(&gCam.pipe, idx, nv12_dst, dst_w, dst_h);
    IOLockUnlock(gCam.lock);
    return rc;
}

/* Runtime rear-camera (S5KJN1) YUY2 orientation fix: bit0=H-flip, bit1=V-flip.
 * Default 2 (V-flip only) verified upright and non-mirrored on liuqin S5KJN1
 * without altering Bayer GRBG color phase or sensor init registers. */
extern "C" volatile uint32_t native_rear_cam_flip = 2u;

static inline uint32_t swapYuy2MacroPx(uint32_t px)
{
    /* [Y0, U, Y1, V] (little-endian: byte0=Y0, byte1=U, byte2=Y1, byte3=V) -> [Y1, U, Y0, V] */
    return (px & 0xFF00FF00u) | ((px & 0x000000FFu) << 16) | ((px >> 16) & 0x000000FFu);
}

static void flipYuy2InPlace(uint8_t *buf, uint32_t w, uint32_t h, uint32_t mode)
{
    if (!buf || w < 2u || (w & 1u) || h < 1u || (mode & 3u) == 0u) return;
    const uint32_t m = mode & 3u;
    const uint32_t pairs = w >> 1;
    auto *px = reinterpret_cast<uint32_t *>(buf);

    if (m == 3u) {
        /* 180-degree rotation (H + V flip): swap macropixels across center and swap Y0 <-> Y1. */
        const size_t total = static_cast<size_t>(pairs) * static_cast<size_t>(h);
        const size_t half = total >> 1;
        for (size_t i = 0; i < half; ++i) {
            const size_t j = total - 1u - i;
            const uint32_t a = swapYuy2MacroPx(px[i]);
            const uint32_t b = swapYuy2MacroPx(px[j]);
            px[i] = b;
            px[j] = a;
        }
        if (total & 1u) {
            px[half] = swapYuy2MacroPx(px[half]);
        }
    } else if (m == 2u) {
        /* Vertical flip only: swap whole rows. */
        const uint32_t halfH = h >> 1;
        for (uint32_t y = 0; y < halfH; ++y) {
            uint32_t *top = px + static_cast<size_t>(y) * pairs;
            uint32_t *bot = px + static_cast<size_t>(h - 1u - y) * pairs;
            for (uint32_t x = 0; x < pairs; ++x) {
                const uint32_t tmp = top[x];
                top[x] = bot[x];
                bot[x] = tmp;
            }
        }
    } else {
        /* Horizontal flip only: reverse macropixels within each row and swap Y0 <-> Y1. */
        const uint32_t halfP = pairs >> 1;
        for (uint32_t y = 0; y < h; ++y) {
            uint32_t *row = px + static_cast<size_t>(y) * pairs;
            for (uint32_t x = 0; x < halfP; ++x) {
                const uint32_t j = pairs - 1u - x;
                const uint32_t a = swapYuy2MacroPx(row[x]);
                const uint32_t b = swapYuy2MacroPx(row[j]);
                row[x] = b;
                row[j] = a;
            }
            if (pairs & 1u) {
                row[halfP] = swapYuy2MacroPx(row[halfP]);
            }
        }
    }
}

extern "C" int qcom_camera_copy_yuy2(uint32_t idx, uint8_t *yuy2_dst, uint32_t dst_w, uint32_t dst_h)
{
    if (!gCam.initialized || idx >= QCOM_CAM_ACTIVE_STREAMS || !yuy2_dst) return -1;
    /* Snapshot ready DMA buffer under gCam.lock, then invalidate + debayer lock-free for 30 fps! */
    IOLockLock(gCam.lock);
    const QcomCamStreamState &s = gCam.pipe.streams[idx];
    const QcomCamSensorDesc *d = qcom_cam_sensor_desc(s.sensor_id);
    const uint8_t *raw = (s.hw_frames > 0u) ? s.dma_va[s.ready_buf & 1u] : nullptr;
    const size_t invalLen = raw ? frameInvalBytes(s) : 0u;
    const bool ok = (raw != nullptr && d != nullptr && s.dma_bytes >= d->raw_bytes);
    IOLockUnlock(gCam.lock);
    if (!ok) return -2;

    dcacheInval(raw, invalLen);
    const int rc = qcom_cam_debayer_raw10_to_yuy2(raw, d->raw_width, d->raw_height,
                                                  d->raw_stride, d->bayer_fmt,
                                                  yuy2_dst, dst_w, dst_h);
    if (rc == 0) {
        uint32_t flip = (idx == 0u) ? __atomic_load_n(&native_rear_cam_flip, __ATOMIC_ACQUIRE) : 0u;
        /* Global horizontal-mirror sysctl (kern.liuqin_cam_flip_h) applies to both cameras. */
        const QcomCamIspTuning tuning = qcom_cam_isp_default_tuning();
        QcomCamIspTuning current = tuning;
        qcom_cam_isp_get_tuning(&current);
        if (current.flip_h) flip ^= 1u;
        if (flip & 3u) flipYuy2InPlace(yuy2_dst, dst_w, dst_h, flip);
    }
    if (rc == 0) {
        const uint32_t fc = ++gCam.aeFrameCount[idx];
        if ((fc == 8u || fc == 40u) && !gCam.ispDiagLogged[idx]) {
            if (fc == 40u) gCam.ispDiagLogged[idx] = true;
            IOLog("[YUDI-CAM-ISP] cam=%u avg=(%u,%u,%u) gain=(%u,%u,%u) quad=(%u,%u,%u,%u) "
                  "r0=(%u,%u,%u,%u) r1=(%u,%u,%u,%u) cdev=%u exp=%u again=%u\n",
                  idx, yudi_cam_isp_stats.avg_r, yudi_cam_isp_stats.avg_g, yudi_cam_isp_stats.avg_b,
                  yudi_cam_isp_stats.gain_r, yudi_cam_isp_stats.gain_g, yudi_cam_isp_stats.gain_b,
                  yudi_cam_isp_stats.raw_quad[0], yudi_cam_isp_stats.raw_quad[1],
                  yudi_cam_isp_stats.raw_quad[2], yudi_cam_isp_stats.raw_quad[3],
                  yudi_cam_isp_stats.raw_row4[0], yudi_cam_isp_stats.raw_row4[1],
                  yudi_cam_isp_stats.raw_row4[2], yudi_cam_isp_stats.raw_row4[3],
                  yudi_cam_isp_stats.raw_row4[4], yudi_cam_isp_stats.raw_row4[5],
                  yudi_cam_isp_stats.raw_row4[6], yudi_cam_isp_stats.raw_row4[7],
                  yudi_cam_isp_stats.chroma_dev, gCam.aeExpLines[idx], gCam.aeGainReg[idx]);
        }
        /* Smooth closed-loop hardware AE every 8 frames (Front IMX596 & Rear S5KJN1): avg_g in [120..360] */
        if ((fc & 7u) == 0u) {
            const uint32_t avgG = yudi_cam_isp_stats.avg_g;
            const uint32_t maxExp = (idx == 1u) ? 6260u : 2200u;
            const uint32_t minExp = (idx == 1u) ? 160u  : 80u;
            const uint16_t maxAg  = (idx == 1u) ? 960u  : 512u;
            const uint16_t minAg  = (idx == 1u) ? 0u    : 32u;
            const uint16_t stepAg = (idx == 1u) ? 48u   : 32u;
            uint32_t exp = gCam.aeExpLines[idx];
            uint16_t ag  = gCam.aeGainReg[idx];
            bool changed = false;
            if (avgG < 120u) {
                if (exp < maxExp) { exp = (exp * 5u) / 4u; if (exp > maxExp) exp = maxExp; changed = true; }
                else if (ag < maxAg) { ag = static_cast<uint16_t>(ag + stepAg); if (ag > maxAg) ag = maxAg; changed = true; }
            } else if (avgG > 360u) {
                if (ag > minAg) { ag = (ag > minAg + stepAg) ? static_cast<uint16_t>(ag - stepAg) : minAg; changed = true; }
                else if (exp > minExp) { exp = (exp * 4u) / 5u; if (exp < minExp) exp = minExp; changed = true; }
            }
            if (changed) {
                gCam.aeExpLines[idx] = exp;
                gCam.aeGainReg[idx]  = ag;
                IOLockLock(gCam.lock);
                if (gCam.pipe.streams[idx].streaming) {
                    (void)qcom_cam_sensor_set_exposure(&gCam.pipe.ops, d->id, exp);
                    (void)qcom_cam_sensor_set_gain(&gCam.pipe.ops, d->id, ag);
                }
                IOLockUnlock(gCam.lock);
            }
        }
    }
    return rc;
}

extern "C" int qcom_camera_grab_yuy2(uint32_t idx, uint8_t *yuy2_dst, uint32_t dst_w, uint32_t dst_h,
                                     uint32_t *last_seq, uint32_t timeout_ms)
{
    if (!gCam.initialized || idx >= QCOM_CAM_ACTIVE_STREAMS || !yuy2_dst) return -1;
    const uint32_t prev = last_seq ? *last_seq : 0u;
    uint32_t cur = __atomic_load_n(&gCam.frameSeq[idx], __ATOMIC_ACQUIRE);

    if (last_seq && cur == prev && timeout_ms > 0u) {
        if (gCam.irqAttached[idx] || __atomic_load_n(&gCam.pollRunning, __ATOMIC_ACQUIRE)) {
            /* Streaming poller (3 ms) or GIC SPI wakes us directly on BUF_DONE. */
            event_t ev = reinterpret_cast<event_t>(const_cast<uint32_t *>(&gCam.frameSeq[idx]));
            (void)assert_wait_timeout(ev, THREAD_UNINT, timeout_ms, 1000000u);
            cur = __atomic_load_n(&gCam.frameSeq[idx], __ATOMIC_ACQUIRE);
            if (cur != prev) {
                (void)thread_wakeup_thread(ev, current_thread());
            }
            (void)thread_block(THREAD_CONTINUE_NULL);
            cur = __atomic_load_n(&gCam.frameSeq[idx], __ATOMIC_ACQUIRE);
            if (cur == prev) {
                csidIrqDispatch(idx);
                cur = __atomic_load_n(&gCam.frameSeq[idx], __ATOMIC_ACQUIRE);
            }
        } else {
            /* Fallback poll only when GIC SPI failed to attach */
            for (uint32_t waited = 0u; waited < timeout_ms; waited += 4u) {
                csidIrqDispatch(idx);
                cur = __atomic_load_n(&gCam.frameSeq[idx], __ATOMIC_ACQUIRE);
                if (cur != prev) break;
                IOSleep(4u);
            }
        }
    }

    const int rc = qcom_camera_copy_yuy2(idx, yuy2_dst, dst_w, dst_h);
    if (rc != 0) return rc;
    const bool fresh = (cur != prev);
    if (last_seq) *last_seq = cur;
    return fresh ? 1 : 0;
}

/* Integer-only hardware AE for the user-space RAW ISP path. Keeps yudi_cam_isp_stats
 * (and therefore the kernel ISP path) untouched. Mirrors the old raw camera AE:
 * mean target 164 above black, p99 highlight ceiling 900, <=5% step per frame. */
static uint32_t gRawAeHist[1024];

static void rawAeUpdate(uint32_t idx, const uint8_t *raw, const QcomCamSensorDesc *d)
{
    if (!raw || !d || idx >= QCOM_CAM_ACTIVE_STREAMS) return;
    const uint32_t width = d->raw_width, height = d->raw_height, stride = d->raw_stride;
    if (width < 8u || height < 4u || stride < (width / 4u) * 5u) return;
    const uint32_t groups = width / 4u;
    const uint32_t cols = 64u, rows = 32u;
    memset(gRawAeHist, 0, sizeof(gRawAeHist));
    uint64_t sum = 0;
    uint32_t n = 0;
    for (uint32_t r = 0; r < rows; ++r) {
        uint32_t y = ((2u * r + 1u) * height) / (2u * rows);
        y &= ~1u;
        if (y + 1u >= height) y = height - 2u;
        const uint8_t *row0 = raw + (size_t)y * stride;
        const uint8_t *row1 = row0 + stride;
        for (uint32_t c = 0; c < cols; ++c) {
            uint32_t g = (c * groups + cols / 2u) / cols;
            if (g >= groups) g = groups - 1u;
            for (unsigned ry = 0; ry < 2u; ++ry) {
                const uint8_t *p = (ry ? row1 : row0) + (size_t)g * 5u;
                const uint32_t lo = p[4];
                const uint32_t v0 = ((uint32_t)p[0] << 2) | (lo & 3u);
                const uint32_t v1 = ((uint32_t)p[1] << 2) | ((lo >> 2) & 3u);
                const uint32_t v2 = ((uint32_t)p[2] << 2) | ((lo >> 4) & 3u);
                const uint32_t v3 = ((uint32_t)p[3] << 2) | ((lo >> 6) & 3u);
                sum += (uint64_t)v0 + v1 + v2 + v3;
                gRawAeHist[v0]++; gRawAeHist[v1]++; gRawAeHist[v2]++; gRawAeHist[v3]++;
                n += 4u;
            }
        }
    }
    if (!n) return;

    const uint32_t mean = (uint32_t)(sum / n);
    uint32_t clipped = 0;
    for (uint32_t i = 1000u; i < 1024u; ++i) clipped += gRawAeHist[i];
    const uint32_t rank99 = (n * 99u) / 100u;
    uint32_t acc = 0, p99 = 1023u;
    for (uint32_t i = 0; i < 1024u; ++i) {
        acc += gRawAeHist[i];
        if (acc >= rank99) { p99 = i; break; }
    }
    const uint32_t clipPermille = (clipped * 1000u) / n;
    const int32_t signal = (int32_t)mean - 64;
    const uint32_t meanSignal = signal > 1 ? (uint32_t)signal : 1u;

    // Desired gain ratio in Q16 (1.0 = 65536).
    uint32_t desired = (164u << 16) / meanSignal;
    if (p99 > 900u || clipPermille >= 3u) {
        uint32_t hf = p99 > 0u ? ((900u << 16) / p99) : (1u << 16);
        if (p99 <= 900u) hf = 64618u; // ~0.986
        if (p99 >= 990u || clipPermille >= 10u) {
            const uint32_t floor = 56361u; // ~0.86
            if (hf > floor) hf = floor;
        }
        if (hf > (1u << 16)) hf = 1u << 16;
        if (hf < desired) desired = hf;
    }
    if (desired < (1u << 16) / 4u) desired = (1u << 16) / 4u;
    if (desired > (1u << 16) * 16u) desired = (1u << 16) * 16u;

    uint32_t exp = gCam.aeExpLines[idx];
    uint32_t gain = gCam.aeGainReg[idx];
    const uint32_t oldExp = exp, oldGain = gain;
    if (desired > 67584u || desired < 63488u) { // outside 1.0 +/- ~3%
        int64_t step = 65536 + ((int64_t)desired - 65536) / 4;
        if (step > 68813) step = 68813;   // 1.05
        if (step < 62259) step = 62259;   // 0.95
        const uint32_t minExp = idx == 1u ? 160u : 80u;
        const uint32_t maxExp = idx == 1u ? 6260u : 2200u;
        const uint32_t minGain = idx == 1u ? 0u : 32u;
        const uint32_t maxGain = idx == 1u ? 960u : 512u;
        if (step > 65536) {
            // Brighten: exposure first, then analogue gain.
            const uint64_t want = ((uint64_t)exp * (uint64_t)step + 32768u) >> 16;
            if (want <= maxExp) {
                exp = (uint32_t)want;
                if (exp < minExp) exp = minExp;
            } else {
                const uint64_t used = ((uint64_t)maxExp << 16) / (uint64_t)exp;
                if (used > 0u && used <= (uint64_t)step) {
                    const uint64_t rem = ((uint64_t)step << 16) / used;
                    exp = maxExp;
                    uint64_t ng = ((uint64_t)gain * rem + 32768u) >> 16;
                    if (ng > maxGain) ng = maxGain;
                    gain = (uint32_t)ng;
                }
            }
        } else {
            // Darken: analogue gain first, then exposure.
            const uint64_t want = ((uint64_t)gain * (uint64_t)step + 32768u) >> 16;
            if (want >= minGain) {
                gain = (uint32_t)want;
                if (gain > maxGain) gain = maxGain;
            } else {
                const uint64_t used = ((uint64_t)minGain << 16) / (uint64_t)(gain ? gain : 1u);
                if (used > 0u && used <= (uint64_t)step) {
                    const uint64_t rem = ((uint64_t)step << 16) / used;
                    gain = minGain;
                    uint64_t ne = ((uint64_t)exp * rem + 32768u) >> 16;
                    if (ne < minExp) ne = minExp;
                    if (ne > maxExp) ne = maxExp;
                    exp = (uint32_t)ne;
                }
            }
        }
        if (exp < minExp) exp = minExp;
        if (exp > maxExp) exp = maxExp;
        if (gain < minGain) gain = minGain;
        if (gain > maxGain) gain = maxGain;
        // Guarantee progress when rounding leaves both unchanged.
        if (exp == oldExp && gain == oldGain) {
            if (step < 65536) {
                if (gain > minGain) gain--;
                else if (exp > minExp) exp--;
            } else {
                if (exp < maxExp) exp++;
                else if (gain < maxGain) gain++;
            }
        }
        if (exp != oldExp || gain != oldGain) {
            gCam.aeExpLines[idx] = exp;
            gCam.aeGainReg[idx] = (uint16_t)gain;
            (void)qcom_cam_sensor_set_exposure(&gCam.pipe.ops, d->id, exp);
            (void)qcom_cam_sensor_set_gain(&gCam.pipe.ops, d->id, (uint16_t)gain);
        }
    }
}

extern "C" int qcom_camera_grab_raw(uint32_t idx, uint8_t *raw_dst, uint32_t raw_cap,
                                    QcomCameraRawInfo *out, uint32_t *last_seq, uint32_t timeout_ms)
{
    if (!gCam.initialized || idx >= QCOM_CAM_ACTIVE_STREAMS || !raw_dst || !out) return -1;
    const uint32_t prev = last_seq ? *last_seq : 0u;
    uint32_t cur = __atomic_load_n(&gCam.frameSeq[idx], __ATOMIC_ACQUIRE);
    if (last_seq && cur == prev && timeout_ms > 0u) {
        if (gCam.irqAttached[idx] || __atomic_load_n(&gCam.pollRunning, __ATOMIC_ACQUIRE)) {
            event_t ev = reinterpret_cast<event_t>(const_cast<uint32_t *>(&gCam.frameSeq[idx]));
            (void)assert_wait_timeout(ev, THREAD_UNINT, timeout_ms, 1000000u);
            cur = __atomic_load_n(&gCam.frameSeq[idx], __ATOMIC_ACQUIRE);
            if (cur != prev) (void)thread_wakeup_thread(ev, current_thread());
            (void)thread_block(THREAD_CONTINUE_NULL);
            cur = __atomic_load_n(&gCam.frameSeq[idx], __ATOMIC_ACQUIRE);
            if (cur == prev) {
                csidIrqDispatch(idx);
                cur = __atomic_load_n(&gCam.frameSeq[idx], __ATOMIC_ACQUIRE);
            }
        } else {
            for (uint32_t waited = 0u; waited < timeout_ms; waited += 4u) {
                csidIrqDispatch(idx);
                cur = __atomic_load_n(&gCam.frameSeq[idx], __ATOMIC_ACQUIRE);
                if (cur != prev) break;
                IOSleep(4u);
            }
        }
    }

    IOLockLock(gCam.lock);
    const QcomCamStreamState &s = gCam.pipe.streams[idx];
    const QcomCamSensorDesc *d = qcom_cam_sensor_desc(s.sensor_id);
    const uint8_t *raw = (s.hw_frames > 0u) ? s.dma_va[s.ready_buf & 1u] : nullptr;
    const size_t invalLen = raw ? frameInvalBytes(s) : 0u;
    const bool ok = (raw != nullptr && d != nullptr && raw_cap >= d->raw_bytes && s.dma_bytes >= d->raw_bytes);
    IOLockUnlock(gCam.lock);
    if (!ok) return -2;

    dcacheInval(raw, invalLen);
    memcpy(raw_dst, raw, d->raw_bytes);
    const bool fresh = (cur != prev);
    if (fresh) {
        IOLockLock(gCam.lock);
        rawAeUpdate(idx, raw_dst, d);
        IOLockUnlock(gCam.lock);
    }

    IOLockLock(gCam.lock);
    const uint32_t exp = gCam.aeExpLines[idx];
    const uint32_t gainReg = gCam.aeGainReg[idx];
    IOLockUnlock(gCam.lock);

    static const uint32_t kBayerToAbi[4] = { 1u, 3u, 0u, 2u }; // QcomCamBayerFmt -> Sm8475CameraABI
    const uint32_t bayer = (uint32_t)d->bayer_fmt < 4u ? kBayerToAbi[(uint32_t)d->bayer_fmt] : 1u;
    memset(out, 0, sizeof(*out));
    out->sensor = idx + 1u;
    out->width = d->raw_width;
    out->height = d->raw_height;
    out->stride = d->raw_stride;
    out->bytes = (uint32_t)d->raw_bytes;
    out->bayer = bayer;
    out->black = 64u;
    out->exposure = exp;
    out->gain_unit = 1024u;
    if (idx == 0u) out->gain = gainReg * 32u;                 // S5KJN1: reg = gain_x32 << 5
    else out->gain = (1024u * 1024u) / (1024u > gainReg ? 1024u - gainReg : 1u); // IMX596 global gain
    out->sequence = cur;
    if (last_seq) *last_seq = cur;
    return fresh ? 1 : 0;
}

extern "C" int qcom_camera_set_exposure(uint32_t idx, uint32_t lines)
{
    if (!gCam.initialized || idx >= QCOM_CAM_ACTIVE_STREAMS) return -1;
    IOLockLock(gCam.lock);
    const uint32_t err = qcom_cam_sensor_set_exposure(&gCam.pipe.ops, gCam.pipe.streams[idx].sensor_id, lines);
    IOLockUnlock(gCam.lock);
    return err == 0u ? 0 : -2;
}

extern "C" int qcom_camera_set_gain(uint32_t idx, uint16_t gain_reg)
{
    if (!gCam.initialized || idx >= QCOM_CAM_ACTIVE_STREAMS) return -1;
    IOLockLock(gCam.lock);
    const uint32_t err = qcom_cam_sensor_set_gain(&gCam.pipe.ops, gCam.pipe.streams[idx].sensor_id, gain_reg);
    IOLockUnlock(gCam.lock);
    return err == 0u ? 0 : -2;
}


static uint32_t lensWriteDac(uint32_t pos)
{
    if (pos > 1023u) pos = 1023u;
    if (!gCam.initialized && !gCam.pipe.powered_up) return 0xDEAD1001u;
    uint8_t b[3] = { 0x03u, (uint8_t)(pos >> 8), (uint8_t)(pos & 0xffu) };
    /* GT9764 VCM: CCI0 master 1, 7-bit addr 0x0c, 8-bit reg 0x03 (DAC 16-bit) */
    return qcom_cam_cci_write(&gCam.pipe.ops, QCOM_CAM_REG_CCI0, 1u, 0x0cu, b, 3u);
}

extern "C" int qcom_camera_set_lens_position(uint32_t pos)
{
    if (pos > 1023u) return -1;
    IOLockLock(gCam.lock);
    const uint32_t err = lensWriteDac(pos);
    if (err == 0u) __atomic_store_n(&gLensPos, pos, __ATOMIC_RELEASE);
    IOLockUnlock(gCam.lock);
    return err == 0u ? 0 : -2;
}

extern "C" int qcom_camera_get_lens_position(uint32_t *out)
{
    if (!out) return -1;
    *out = __atomic_load_n(&gLensPos, __ATOMIC_ACQUIRE);
    return 0;
}

static void afThread(void *, wait_result_t)
{
    thread_set_thread_name(current_thread(), "liuqin af");
    QcomAf af; memset(&af, 0, sizeof(af));
    /* liuqin GT9764 typical range: infinity ~150, near ~450 (coarse ~60). Conservative defaults. */
    af.infinity = 180u;
    af.coarse = 60u;
    qcom_af_restart(&af);
    __atomic_store_n(&gAfState, (int32_t)af.state, __ATOMIC_RELEASE);

    while (__atomic_load_n(&gAfTrigger, __ATOMIC_ACQUIRE) != 0u) {
        QcomAfSample m = {0, 0, 0, QCOM_AF_ONE};
        IOLockLock(gCam.lock);
        const bool streaming = gCam.initialized && gCam.pipe.powered_up &&
                               __atomic_load_n(&gCam.pipe.streams[0].streaming, __ATOMIC_ACQUIRE) &&
                               gCam.sharedDma[0].va != nullptr;
        if (!streaming) {
            IOLockUnlock(gCam.lock);
            break;
        }
        (void)lensWriteDac(af.want);
        __atomic_store_n(&gLensPos, af.want, __ATOMIC_RELEASE);
        /* Measure sharpness from the latest rear RAW ping-pong buffer. The DMA pool is only
         * valid while stream 0 is running, so snapshot and read it under gCam.lock. */
        const QcomCamStreamState &s = gCam.pipe.streams[0];
        const QcomCamSensorDesc *d = qcom_cam_sensor_desc(s.sensor_id);
        if (s.dma_va[s.ready_buf & 1u] && d) {
            const uint8_t *raw = s.dma_va[s.ready_buf & 1u];
            dcacheInval(raw, frameInvalBytes(s));
            const uint32_t stride = d->raw_stride;
            const uint32_t y0 = (d->raw_height > 600u ? (d->raw_height / 2u - 300u) : 0u);
            const uint32_t hh = d->raw_height > 600u ? 600u : d->raw_height;
            const uint32_t gain256 = yudi_cam_isp_stats.gain_g ? yudi_cam_isp_stats.gain_g : 256u;
            if (d->raw_bytes >= (size_t)(y0 + hh) * stride) {
                m = qcom_af_measure(raw + (size_t)y0 * stride, d->raw_width, hh,
                                    stride, d->bayer_fmt, 64u, gain256, 1024u);
            }
        }
        IOLockUnlock(gCam.lock);
        IOSleep(40); /* lens settle + frame */

        qcom_af_next(&af, &m);
        __atomic_store_n(&gAfState, (int32_t)af.state, __ATOMIC_RELEASE);
        if (af.state == QCOM_AF_HELD) break;
    }

    __atomic_store_n(&gAfState, QCOM_AF_OFF, __ATOMIC_RELEASE);
    __atomic_store_n(&gAfTrigger, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&gAfRunning, 0u, __ATOMIC_RELEASE);
    thread_terminate(current_thread());
}

extern "C" int qcom_camera_af_trigger(void)
{
    if (!gCam.lock || !gCam.initialized) return -1;
    if (__atomic_exchange_n(&gAfRunning, 1u, __ATOMIC_ACQ_REL) != 0u) return 0;
    IOLockLock(gCam.lock);
    const bool can_run = gCam.pipe.powered_up && __atomic_load_n(&gCam.pipe.streams[0].streaming, __ATOMIC_ACQUIRE);
    if (can_run) __atomic_store_n(&gAfTrigger, 1u, __ATOMIC_RELEASE);
    IOLockUnlock(gCam.lock);
    if (!can_run) {
        __atomic_store_n(&gAfRunning, 0u, __ATOMIC_RELEASE);
        return -1;
    }
    thread_t t = nullptr;
    if (kernel_thread_start(afThread, nullptr, &t) != KERN_SUCCESS) {
        __atomic_store_n(&gAfTrigger, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&gAfRunning, 0u, __ATOMIC_RELEASE);
        return -1;
    }
    thread_deallocate(t);
    return 0;
}

extern "C" int qcom_camera_af_state(void)
{
    return __atomic_load_n(&gAfState, __ATOMIC_ACQUIRE);
}

extern "C" void qcom_camera_get_info(QcomCameraInfo *out)
{
    if (!out) return;
    memset(out, 0, sizeof(*out));
    out->powered_up      = gCam.pipe.powered_up;
    out->sensors_awake   = gCam.pipe.sensors_awake;
    out->smmu_cb         = gCam.pipe.smmu_cb;
    out->cci0_ver        = gCam.pipe.cci0_ver;
    out->cci1_ver        = gCam.pipe.cci1_ver;
    if (!gCam.initialized && gCam.lazyMode) {
        out->smmu_cb      = gCam.lazySmmuCb;
        out->rear_probed  = 1u;
        out->front_probed = 1u;
        return;
    }
    out->rear_probed     = gCam.pipe.streams[0].probed;
    out->rear_chip_id    = gCam.pipe.streams[0].chip_id;
    out->rear_probe_err  = gCam.pipe.streams[0].probe_err;
    out->front_probed    = gCam.pipe.streams[1].probed;
    out->front_chip_id   = gCam.pipe.streams[1].chip_id;
    out->front_probe_err = gCam.pipe.streams[1].probe_err;
    out->depth_probed    = gCam.pipe.depth_probed;
    out->depth_chip_id   = gCam.pipe.depth_chip_id;
    out->rear_frames     = gCam.pipe.streams[0].hw_frames;
    out->front_frames    = gCam.pipe.streams[1].hw_frames;
    out->rear_isr_count  = gCam.pipe.streams[0].isr_count;
    out->front_isr_count = gCam.pipe.streams[1].isr_count;
    out->rear_streaming  = static_cast<uint32_t>(gCam.pipe.streams[0].streaming);
    out->front_streaming = static_cast<uint32_t>(gCam.pipe.streams[1].streaming);
    out->bringup_error   = gCam.pipe.bringup.error;
}
