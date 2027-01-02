/* SPDX-License-Identifier: MIT */
/* SM8475 Adreno 730 CP, ZAP (PAS 13), QSMMU V500 48-bit per-process context,
 * CP SMMU aperture, and SPI 300 IRQ bring-up wired to UniXNU's NativeAdreno. */
#include "PongAdrenoCp.h"
#include "PongAdrenoCpProfile.h"
#include "PongAdrenoZap.h"
#include "NativeAdrenoGpuContext.h"
#include "NativeAdrenoCpInit.h"
#include "NativeAdrenoIrq.h"
#include "NativeAdrenoPwrup.h"
#include "AdrenoPM4.h"
#include "../../package/GpuLlcc.h"
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <libkern/c++/OSSharedPtr.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <mach/mach_time.h>
#include <machine/machine_routines.h>
#include <pexpert/pexpert.h>
#include <string.h>

extern "C" const uint8_t PongAdrenoSqeFirmware[], PongAdrenoZapMdt[], PongAdrenoZapCode[], PongAdrenoZapSignature[];
extern "C" const size_t PongAdrenoSqeFirmwareBytes, PongAdrenoZapMdtBytes, PongAdrenoZapCodeBytes, PongAdrenoZapSignatureBytes;
extern "C" volatile uint32_t native_adreno_wc_enabled;
extern "C" volatile uint32_t native_adreno_io_coherent, native_adreno_owned_coherent;
extern "C" volatile uint32_t native_adreno_cp_aperture[4];
extern "C" volatile uint32_t native_gpu_llcc[SHENG_LLCC_TEL_COUNT];
volatile uint32_t native_gpu_llcc[SHENG_LLCC_TEL_COUNT] = {};
extern "C" uint64_t (*native_adreno_vm_now_us)(void);
extern "C" void native_adreno_gpu_interrupt(uint32_t status);
extern "C" IOReturn armcpu_spi_attach(uint32_t, bool, void (*)(void *), void *, uint32_t *, uint64_t *);
extern "C" int get_preemption_level(void);
extern "C" void native_liuqin_scm_lock(void);
extern "C" void native_liuqin_scm_unlock(void);
extern "C" void native_liuqin_pas_lock(void);
extern "C" void native_liuqin_pas_unlock(void);

namespace {
/* SM8475 DT gfx3d_user: SID 0 / mask 0x400; gfx3d_lpac: SID 1 / mask 0x400.
 * SQE boots LPAC before consuming the first PM4 packet; both share bank 0.
 * SID 2 / 0x402 belongs to gfx3d_secure and is never leased. */
constexpr uint16_t gpu_sids[] = {0, 0x400, 1, 0x401};
constexpr unsigned gpu_stream_count = sizeof(gpu_sids) / sizeof(*gpu_sids);
constexpr uint32_t SmmuContextFaultMask = 0xc00001feu;
constexpr uint64_t GmemBaseIova = 0x1000000ULL;

struct Device {
    PongCpOps ops{};
    NativeAdrenoGmuContextReport ctx_report{};
    NativeAdrenoGpuBuffer gpu_buffers[GpuBufferCount]{};
    OSSharedPtr<IOMemoryMap> gpu_maps[5];
    volatile uint8_t *gpu_cpu[5]{};
    NativeAdrenoMemory metadata;
    NativeAdrenoRing ring;
    NativeAdrenoCpInit init;
    NativeAdrenoSubmit submit;
    NativeAdrenoTimer timer;
    NativeAdrenoStatus status;
    NativeAdrenoIrq irq;
    IOLock *scm_lock = nullptr;
    uint32_t irq_fatal = 0, irq_count = 0, irq_cp_status = 0, irq_protect_status = 0;
    PongCpBackend backend{};
    OSSharedPtr<IOMemoryMap> zap_map;
    PongZapState zap{};
    size_t bank_offset = 0;
    unsigned input_bits = 0, output_bits = 0;
    unsigned slots[gpu_stream_count] = {};
    uint32_t stream_off = 0;
    bool prepared = false, started = false, poisoned = false, irq_attached = false;
    bool llcc_enabled = false;
    ShengGpuLlccSliceState llcc_gpu{};
    ShengGpuLlccSliceState llcc_htw{};
    uint32_t llcc_reprograms = 0;
};

Device *gpu = nullptr;

static uint64_t now(void *)
{
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return ns / 1000;
}
static uint64_t vm_now() { return now(nullptr); }

static int idle(void *)
{
    if (gpu->irq_attached && ml_get_interrupts_enabled() && !ml_at_interrupt_context() && !get_preemption_level()) {
        const uint32_t before = __atomic_load_n(&gpu->irq_count, __ATOMIC_ACQUIRE);
        assert_wait_timeout(event_t(&gpu->irq_count), THREAD_UNINT, 1, NSEC_PER_MSEC);
        if (__atomic_load_n(&gpu->irq_count, __ATOMIC_ACQUIRE) != before)
            thread_wakeup(event_t(&gpu->irq_count));
        thread_block(THREAD_CONTINUE_NULL);
    } else {
        IODelay(20);
    }
    return 0;
}

static void note(const char *phase, unsigned result, uint64_t a = 0, uint64_t b = 0)
{
    gpu->ops.record(phase, result, a, b);
}

static IOReturn failed(const char *step, IOReturn status, uint64_t a = 0, uint64_t b = 0)
{
    note(step, unsigned(status), a, b);
    return status;
}

static uint32_t rd(uint32_t reg)
{
    uint32_t v = 0;
    if (gpu->ops.registers.read32(gpu->ops.registers.cookie, reg, &v)) gpu->poisoned = true;
    return v;
}
static bool wr(uint32_t reg, uint32_t value)
{
    return !gpu->ops.registers.write32(gpu->ops.registers.cookie, reg, value);
}
static bool wr64(uint32_t reg, uint64_t value)
{
    return wr(reg, uint32_t(value)) && wr(reg + 1, uint32_t(value >> 32));
}
static uint32_t sr(size_t at)
{
    uint32_t v = 0;
    if (gpu->ops.smmu.read32(gpu->ops.smmu.cookie, at, &v)) gpu->poisoned = true;
    return v;
}
static bool sw(size_t at, uint32_t v)
{
    return !gpu->ops.smmu.write32(gpu->ops.smmu.cookie, at, v);
}

struct LlccWindows {
    OSSharedPtr<IOMemoryMap> maps[SHENG_LLCC_BANKS + 1];
    uintptr_t va[SHENG_LLCC_BANKS + 1]{};
    uint64_t pa[SHENG_LLCC_BANKS + 1]{};
};

static volatile uint32_t *llcc_resolve(const LlccWindows *w, uint64_t phys)
{
    if (!w) return nullptr;
    for (unsigned i = 0; i < SHENG_LLCC_BANKS + 1; ++i) {
        if (w->va[i] && phys >= w->pa[i] && phys + 4 <= w->pa[i] + SHENG_LLCC_WINDOW_SIZE)
            return reinterpret_cast<volatile uint32_t *>(w->va[i] + size_t(phys - w->pa[i]));
    }
    return nullptr;
}
static int llcc_read32(void *cookie, uint64_t phys, uint32_t *out)
{
    volatile uint32_t *p = llcc_resolve(static_cast<const LlccWindows *>(cookie), phys);
    if (!p) return 1;
    *out = *p;
    return 0;
}
static int llcc_write32(void *cookie, uint64_t phys, uint32_t value)
{
    volatile uint32_t *p = llcc_resolve(static_cast<const LlccWindows *>(cookie), phys);
    if (!p) return 1;
    __asm__ volatile("dsb sy" ::: "memory");
    *p = value;
    __asm__ volatile("dsb sy" ::: "memory");
    return 0;
}
static int llcc_gpu_read32(void *, uint32_t reg_dword, uint32_t *out)
{
    return gpu->ops.registers.read32(gpu->ops.registers.cookie, reg_dword, out);
}
static int llcc_gpu_write32(void *, uint32_t reg_dword, uint32_t value)
{
    return gpu->ops.registers.write32(gpu->ops.registers.cookie, reg_dword, value);
}
static void llcc_barrier(void *)
{
    __asm__ volatile("dsb sy" ::: "memory");
}
static void llcc_delay_us(void *, unsigned us)
{
    IODelay(us);
}

static void configure_llcc()
{
    // gpu-llcc: 1 the GPU's slice of the system cache, 2 the processor's, 3 both. Without it nothing is touched.
    unsigned mode = 0;
    PE_parse_boot_argn("gpu-llcc", &mode, sizeof(mode));
    mode &= SHENG_LLCC_MODE_GPU | SHENG_LLCC_MODE_CPU;
    gpu->llcc_enabled = mode != 0;
    if (!gpu->llcc_enabled) {
        sheng_gpu_llcc_configure(nullptr, 0, &gpu->llcc_gpu, &gpu->llcc_htw, &gpu->llcc_reprograms, native_gpu_llcc);
        return;
    }
    LlccWindows win{};
    bool mapped_ok = true;
    for (unsigned i = 0; i < SHENG_LLCC_BANKS + 1; ++i) {
        const uint64_t phys = (i < SHENG_LLCC_BANKS) ? sheng_llcc_bank_bases[i] : uint64_t(SHENG_LLCC_BROADCAST);
        OSSharedPtr<IOMemoryDescriptor> md(
            IOMemoryDescriptor::withPhysicalAddress(phys, SHENG_LLCC_WINDOW_SIZE, kIODirectionInOut), OSNoRetain);
        if (md) win.maps[i] = OSSharedPtr<IOMemoryMap>(md->map(kIOMapAnywhere | kIOMapInhibitCache), OSNoRetain);
        if (!win.maps[i] || !win.maps[i]->getVirtualAddress()) {
            mapped_ok = false;
            break;
        }
        win.pa[i] = phys;
        win.va[i] = win.maps[i]->getVirtualAddress();
    }
    if (!mapped_ok) {
        sheng_gpu_llcc_publish_telemetry(native_gpu_llcc, true, &gpu->llcc_gpu, &gpu->llcc_htw, gpu->llcc_reprograms);
        note("GPU LLCC map fail", 1);
        return;
    }
    const ShengGpuLlccIo io = {&win, llcc_read32, llcc_write32, llcc_gpu_read32, llcc_gpu_write32, llcc_barrier, llcc_delay_us};
    sheng_gpu_llcc_configure(&io, mode, &gpu->llcc_gpu, &gpu->llcc_htw, &gpu->llcc_reprograms, native_gpu_llcc);
    note("GPU LLCC", !(mode & SHENG_LLCC_MODE_GPU) || gpu->llcc_gpu.stage == 4u ? 0u : 1u,
         (uint64_t(gpu->llcc_gpu.version) << 32) | (uint64_t(gpu->llcc_gpu.stage) << 8) | gpu->llcc_htw.stage,
         (uint64_t(gpu->llcc_gpu.route[0]) << 32) | gpu->llcc_gpu.route[1]);
}

static void reprogram_llcc_on_restart()
{
    if (!gpu->llcc_enabled || gpu->llcc_gpu.stage != 4u) return;
    const ShengGpuLlccIo io = {nullptr, nullptr, nullptr, llcc_gpu_read32, llcc_gpu_write32, llcc_barrier, llcc_delay_us};
    (void)sheng_gpu_llcc_reprogram_on_restart(&io, true, &gpu->llcc_gpu, &gpu->llcc_htw, &gpu->llcc_reprograms, native_gpu_llcc);
}

static uint32_t classifyIrq(uint32_t status, uint32_t cp_status)
{
    constexpr uint32_t kKnown = (1u << 0) | (1u << 1) | (1u << 6) | (1u << 7) | (1u << 8) | (1u << 9) |
        (1u << 10) | (1u << 11) | (1u << 12) | (1u << 13) | (1u << 14) | (1u << 15) | (1u << 16) |
        (1u << 17) | (1u << 18) | (1u << 20) | (1u << 21) | (1u << 22) | (1u << 23) | (1u << 24) |
        (1u << 25) | (1u << 28) | (1u << 29) | (1u << 30) | (1u << 31);
    uint32_t flags = 0;
    if (status & (1u << 20)) flags |= NativeAdrenoIrqFence;
    if (status & (1u << 8)) flags |= NativeAdrenoIrqPreempt;
    if (status & (1u << 0)) flags |= NativeAdrenoIrqIdle;
    if (status & (1u << 23)) flags |= NativeAdrenoIrqHang;
    if (status & ((1u << 24) | (1u << 25))) flags |= NativeAdrenoIrqUche;
    if (status & ((1u << 1) | (1u << 6) | (1u << 7) | (1u << 22))) flags |= NativeAdrenoIrqBusError;
    if (status & ((1u << 28) | (1u << 29))) flags |= NativeAdrenoIrqSecurity;
    if ((status & (1u << 9)) && (cp_status & NativeAdrenoIrq::cpErrorMask())) flags |= NativeAdrenoIrqCpError;
    if (status & ~kKnown) flags |= NativeAdrenoIrqUnknown;
    if (flags & (NativeAdrenoIrqHang | NativeAdrenoIrqCpError | NativeAdrenoIrqUche |
                 NativeAdrenoIrqBusError | NativeAdrenoIrqSecurity | NativeAdrenoIrqUnknown))
        flags |= NativeAdrenoIrqFatal;
    return flags;
}

static bool faulted()
{
    if (!gpu || gpu->poisoned) return true;
    const uint32_t fsr = sr(gpu->bank_offset + 0x58);
    const uint32_t global = sr(0x48);
    const uint32_t irq = rd(GEN7_RBBM_INT_0_STATUS);
    const uint32_t cp = rd(GEN7_CP_HW_FAULT);
    const uint32_t cp_status = (irq & (1u << 9)) ? rd(GEN7_CP_INTERRUPT_STATUS) : 0;
    const uint32_t captured = __atomic_load_n(&gpu->irq_fatal, __ATOMIC_ACQUIRE);
    const bool fatal_irq = (classifyIrq(irq, cp_status) & NativeAdrenoIrqFatal) != 0;
    if ((fsr & SmmuContextFaultMask) || (global & 0x3ffu) || fatal_irq || captured || cp) {
        gpu->poisoned = true;
        note("CP/SMMU fault", 1, (uint64_t(fsr) << 32) | global, (uint64_t(irq | captured) << 32) | cp);
        const uint32_t cause = cp_status | __atomic_load_n(&gpu->irq_cp_status, __ATOMIC_ACQUIRE);
        const uint32_t protect = __atomic_load_n(&gpu->irq_protect_status, __ATOMIC_ACQUIRE) |
            ((cause & (1u << 4)) ? rd(GEN7_CP_PROTECT_STATUS) : 0);
        note("CP cause/protect", cause, (uint64_t(protect) << 32) | rd(GEN7_CP_BV_PROTECT_STATUS),
             (uint64_t(rd(GEN7_CP_RB_RPTR)) << 32) | rd(GEN7_CP_RB_WPTR));
        if (fsr & SmmuContextFaultMask)
            note("SMMU fault FAR", fsr, (uint64_t(sr(gpu->bank_offset + 0x64)) << 32) | sr(gpu->bank_offset + 0x60),
                 (uint64_t(sr(gpu->bank_offset + 0x68)) << 32) | sr(gpu->bank_offset + 0x6c));
    }
    return gpu->poisoned;
}

static bool client_healthy() { return gpu && gpu->started && !faulted(); }

static void interrupt(void *)
{
    NativeAdrenoIrqResult result = {};
    const IOReturn status = gpu->irq.handle(&result);
    __atomic_fetch_add(&gpu->irq_count, 1, __ATOMIC_RELAXED);
    thread_wakeup(event_t(&gpu->irq_count));
    if (LiuqinGpuStarted()) {
        /* Only a CP that stands still needs a reset (Linux a6xx_irq): what a program's command buffer does wrong otherwise is its own. The
         * hang keeps firing, so until then only fences do. */
        const bool hang = status || (result.flags & NativeAdrenoIrqHang);
        __atomic_fetch_or(&gpu->irq_cp_status, result.cp_status, __ATOMIC_RELAXED);
        __atomic_fetch_or(&gpu->irq_protect_status, result.protect_status, __ATOMIC_RELAXED);
        if (hang) {
            gpu->ops.registers.write32(gpu->ops.registers.cookie, GEN7_RBBM_INT_0_MASK, 1u << 20);
            gpu->ops.registers.barrier(gpu->ops.registers.cookie);
        }
        LiuqinGpuInterrupt(result.flags & NativeAdrenoIrqFence, hang);
        return;
    }
    if (!status)
        native_adreno_gpu_interrupt(result.status);
    if (status || (result.flags & NativeAdrenoIrqFatal)) {
        __atomic_fetch_or(&gpu->irq_cp_status, result.cp_status, __ATOMIC_RELAXED);
        __atomic_fetch_or(&gpu->irq_protect_status, result.protect_status, __ATOMIC_RELAXED);
        __atomic_fetch_or(&gpu->irq_fatal, result.status ? result.status : 0x80000000u, __ATOMIC_RELEASE);
        gpu->ops.registers.write32(gpu->ops.registers.cookie, GEN7_RBBM_INT_0_MASK, 0);
        gpu->ops.registers.barrier(gpu->ops.registers.cookie);
    }
}

/* Ring, memptrs, pwrup, SQE, and scratch are mapped Normal-NC in the SMMU and
 * write-combined on the CPU via IODeviceMemory, so only ordering is required. */
static int publish_ring(void *, const volatile uint32_t *, size_t)
{
    __asm__ volatile("dsb sy" ::: "memory");
    return 0;
}

static int acquire_fence(void *, volatile uint32_t *, size_t)
{
    __asm__ volatile("dsb sy" ::: "memory");
    return 0;
}

static bool wait_fence(uint32_t fence)
{
    const NativeAdrenoRingClock clock{nullptr, now, idle};
    uint32_t observed = 0;
    const auto result = gpu->ring.wait(fence, &clock, 500000, &observed);
    note("CP fence", result, fence, observed);
    if (result != NativeAdrenoRingFenceComplete) {
        note("CP fence fail", rd(GEN7_RBBM_INT_0_STATUS),
             (uint64_t(rd(GEN7_CP_RB_RPTR)) << 32) | rd(GEN7_CP_RB_WPTR),
             (uint64_t(rd(GEN7_RBBM_STATUS)) << 32) | rd(GEN7_CP_HW_FAULT));
    }
    const bool failed = faulted();
    return result == NativeAdrenoRingFenceComplete && !failed;
}

static bool wait_bootstrap(uint32_t wptr, const char *phase)
{
    const uint64_t begin = now(nullptr);
    while (now(nullptr) - begin < 2000000) {
        if (faulted()) return false;
        if (rd(GEN7_CP_RB_RPTR) == wptr && !(rd(GEN7_RBBM_STATUS) & (1u << 23))) {
            note(phase, 0, wptr, rd(GEN7_RBBM_STATUS));
            return true;
        }
        IOSleep(1);
    }
    note(phase, 1, (uint64_t(rd(GEN7_CP_RB_RPTR)) << 32) | rd(GEN7_CP_RB_WPTR),
         (uint64_t(rd(GEN7_RBBM_STATUS)) << 32) | rd(GEN7_CP_HW_FAULT));
    (void)faulted();
    return false;
}

/* What LiuqinGpu's core asks of the board (LiuqinGpuBoard.h). */
static bool shared_wait(uint32_t fence)
{
    const NativeAdrenoRingClock clock{nullptr, now, idle};
    uint32_t observed = 0;
    return gpu->ring.wait(fence, &clock, 500000, &observed) == NativeAdrenoRingFenceComplete;
}
static uint32_t shared_fault(uint64_t *address)
{
    const uint32_t cp = __atomic_exchange_n(&gpu->irq_cp_status, 0, __ATOMIC_RELAXED);
    if (cp) note("CP error", cp, __atomic_exchange_n(&gpu->irq_protect_status, 0, __ATOMIC_RELAXED), rd(GEN7_CP_HW_FAULT));
    uint32_t fault[4] = {};
    if (NativeAdrenoGpuContextObject()->endFault(fault)) return 0;
    if (fault[0]) *address = (uint64_t(fault[2]) << 32) | fault[1];
    return fault[0];
}
static IOReturn shared_cut(void *)
{
    IOReturn status = kIOReturnSuccess;
    for (const unsigned slot : gpu->slots)
        if (!sw(0xc00 + 4 * slot, gpu->stream_off)) status = kIOReturnIOError;
    return status;
}
static uint64_t shared_progress()
{
    return (uint64_t(rd(GEN7_CP_RB_RPTR)) << 40) ^ (uint64_t(rd(GEN7_CP_IB1_REM_SIZE)) << 32) ^ rd(GEN7_CP_IB1_BASE);
}
static bool shared_busy() { return rd(GEN7_RBBM_STATUS) & (1u << 23); }
static void shared_stuck()
{
    note("GPU stuck: ring, status", 1, (uint64_t(rd(GEN7_CP_RB_RPTR)) << 32) | rd(GEN7_CP_RB_WPTR),
         (uint64_t(rd(GEN7_RBBM_STATUS)) << 32) | rd(GEN7_RBBM_INT_0_STATUS));
    note("GPU stuck: IB1, CP fault", rd(GEN7_CP_IB1_REM_SIZE), (uint64_t(rd(GEN7_CP_IB1_BASE_HI)) << 32) | rd(GEN7_CP_IB1_BASE),
         (uint64_t(rd(GEN7_CP_HW_FAULT)) << 32) | rd(GEN7_CP_INTERRUPT_STATUS));
}

/* CP_MEMCPY of one page, then CP_WAIT_MEM_WRITES. */
static bool copy_page(uint64_t from, uint64_t to)
{
    uint32_t words[7] = {0, GpuPageBytes / 4, uint32_t(from), uint32_t(from >> 32), uint32_t(to), uint32_t(to >> 32), 0}, fence = 0;
    return AdrenoPM4Type7(0x75, 5, &words[0]) == AdrenoPM4Success && AdrenoPM4Type7(0x12, 0, &words[6]) == AdrenoPM4Success &&
        !gpu->ring.submit(words, 7, &fence) && wait_fence(fence);
}

static int scm4(uint32_t fn, uint32_t info, uint64_t p0, uint64_t p1, uint64_t p2, uint64_t p3,
                int32_t *transport, int64_t *result)
{
    if (!gpu || !gpu->scm_lock) return 1;
    IOLockLock(gpu->scm_lock);
    const uint64_t begin = now(nullptr);
    int rc = 1;
    for (unsigned busy = 0; busy < 200 && now(nullptr) - begin < 10000000ULL; ++busy) {
        native_liuqin_scm_lock();
        uint64_t first = fn, a6 = 0;
        int64_t out_x0 = -1;
        int64_t out_x1 = 0;
        unsigned resumes = 0;
        for (; resumes < 100000 && now(nullptr) - begin < 10000000ULL;) {
            register uint64_t x0 __asm__("x0") = first;
            register uint64_t x1 __asm__("x1") = info;
            register uint64_t x2 __asm__("x2") = p0;
            register uint64_t x3 __asm__("x3") = p1;
            register uint64_t x4 __asm__("x4") = p2;
            register uint64_t x5 __asm__("x5") = p3;
            register uint64_t x6 __asm__("x6") = a6;
            register uint64_t x7 __asm__("x7") = 0;
            __asm__ volatile("smc #0"
                : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3), "+r"(x4), "+r"(x5), "+r"(x6), "+r"(x7)
                :
                : "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17", "memory");
            out_x0 = int64_t(x0);
            out_x1 = int64_t(x1);
            if (x0 == 1) {
                /* Exact Qualcomm SMCCC QCOM_SCM_INTERRUPTED resume: x0 = 1, x6 = session. */
                first = 1;
                a6 = x6;
                ++resumes;
                continue;
            }
            break;
        }
        native_liuqin_scm_unlock();
        if (out_x0 == -12) {
            IOSleep(30);
            continue;
        }
        if (out_x0 != 1) {
            *transport = int32_t(out_x0);
            *result = out_x1;
            rc = 0;
        }
        break;
    }
    IOLockUnlock(gpu->scm_lock);
    return rc;
}

static int scm(void *, uint32_t fn, uint32_t info, const uint64_t args[3], int32_t *transport, int64_t *result)
{
    return scm4(fn, info, args[0], args[1], args[2], 0, transport, result);
}

static void openCpAperture()
{
    /* QCOM_SCM_SVC_INFO (0x06) / IS_CALL_AVAIL (0x01) for SVC_MP (0x0c) / CP_SMMU_APERTURE_ID (0x1b). */
    int32_t tr = -1;
    int64_t res = 0;
    if (scm4(0x42000601u, 1, 0x02000000u | (0x0cu << 8) | 0x1bu, 0, 0, 0, &tr, &res)) {
        native_adreno_cp_aperture[0] = 0x800000ffu;
        native_adreno_cp_aperture[1] = 0xffffffffu;
        note("CP aperture avail err", 1);
        return;
    }
    native_adreno_cp_aperture[0] = tr ? (0x80000000u | uint32_t(tr)) : uint32_t(res);
    if (tr || !res) {
        native_adreno_cp_aperture[1] = 0xffffffffu;
        note("CP aperture unavailable", uint32_t(tr), uint64_t(res));
        return;
    }
    /* QCOM_SCM_CP_APERTURE_REG (0) << 8 | context bank 0; remaining 3 args = 0xffffffff. */
    tr = -1;
    res = 0;
    if (scm4(0x42000c1bu, 4, 0xffff0000u | (0u << 8) | 0u, 0xffffffffu, 0xffffffffu, 0xffffffffu, &tr, &res)) {
        native_adreno_cp_aperture[1] = 0xfffffffeu;
        note("CP aperture call err", 1);
        return;
    }
    native_adreno_cp_aperture[1] = uint32_t(tr);
    note("CP SMMU aperture", uint32_t(tr), native_adreno_cp_aperture[0], uint64_t(res));
}

static int zap_ready(void *) { return gpu->ring.outstanding() || faulted(); }
static int zap_publish(void *, const PongZapMemory *, size_t)
{
    __asm__ volatile("dsb sy" ::: "memory");
    return 0;
}

static bool authorize()
{
    /* On liuqin, XNU's owned RAM starts at 0x840000000; 0x8b91a000/0x2000 is
     * Qualcomm's reserved gpu_micro_code_mem outside XNU's DRAM window. */
    if (gpu->metadata.allocate(4096, gpu->output_bits, true, 4096) || gpu->metadata.makeWriteCombined()) {
        note("ZAP meta alloc fail", 1, gpu->output_bits);
        return false;
    }
    OSSharedPtr<IOMemoryDescriptor> memory(
        IOMemoryDescriptor::withPhysicalAddress(PongZapReservedPhysical, PongZapReservedBytes, kIODirectionInOut),
        OSNoRetain);
    if (memory)
        gpu->zap_map = OSSharedPtr<IOMemoryMap>(memory->map(kIOMapAnywhere | kIOMapWriteCombineCache), OSNoRetain);
    if (!gpu->zap_map) {
        note("ZAP reserved map fail", 1, PongZapReservedPhysical, PongZapReservedBytes);
        return false;
    }
    PongZapConfig c = {
        PongAdrenoZapMdt, PongAdrenoZapMdtBytes,
        PongAdrenoZapSignature, PongAdrenoZapSignatureBytes, 2,
        PongAdrenoZapCode, PongAdrenoZapCodeBytes, 1,
        {static_cast<volatile uint8_t *>(gpu->metadata.mapping()), gpu->metadata.spans()[0].physical, 4096},
        {reinterpret_cast<volatile uint8_t *>(gpu->zap_map->getVirtualAddress()), PongZapReservedPhysical, PongZapReservedBytes}
    };
    PongZapOps ops = {nullptr, 64, zap_ready, zap_publish, scm};
    PongZapResult r = {};
    native_liuqin_pas_lock();
    const auto status = PongAdrenoStartZap(&ops, &c, &gpu->zap, &r);
    native_liuqin_pas_unlock();
    note("PAS13 ZAP auth", status, (uint64_t(r.phase) << 32) | uint32_t(r.transport), uint64_t(r.secure_result));
    return status == PongZapSuccess;
}

/* first: the bring-up's, which also writes the list of registers the CP loads. After a reset that list is as good as it was. */
static bool hardware_init(bool first = true)
{
    if (!wr(GEN7_GBIF_HALT, 0) || !wr(GEN7_RBBM_GBIF_HALT, 0)) return false;
    const uint32_t cx = rd(GEN7_GBIF_HALT), gx = rd(GEN7_RBBM_GBIF_HALT);
    note("GBIF released", 0, (uint64_t(cx) << 32) | gx,
         (uint64_t(rd(GEN7_GBIF_HALT_ACK)) << 32) | rd(GEN7_RBBM_GBIF_HALT_ACK));
    if (!wr(GEN7_RBBM_SECVID_TSB_CNTL, 0) || !wr64(GEN7_RBBM_SECVID_TSB_TRUSTED_BASE_LO, 0) ||
        !wr(GEN7_RBBM_SECVID_TSB_TRUSTED_SIZE, 0))
        return false;
    for (const auto &p : PongCpGbif)
        if (!wr(p[0], p[1])) return false;
    if (!wr(GEN7_RBBM_INT_0_MASK, 0) || !wr(GEN7_UCHE_GBIF_GX_CONFIG, 0x10240e0) ||
        !wr(GEN7_RBBM_PERFCTR_GPU_BUSY_MASKED, 0xffffffff) ||
        !wr64(GEN7_UCHE_TRAP_BASE_LO, 0x1fffffffff000ULL) ||
        !wr64(GEN7_UCHE_WRITE_THRU_BASE_LO, 0x1fffffffff000ULL) ||
        !wr64(GEN7_UCHE_GMEM_RANGE_MIN_LO, GmemBaseIova) ||
        !wr64(GEN7_UCHE_GMEM_RANGE_MAX_LO, GmemBaseIova + PongAdrenoGmemBytes - 1) ||
        !wr(GEN7_UCHE_CACHE_WAYS, 0x800000) || !wr(GEN7_UCHE_CMDQ_CONFIG, 0x6690e) ||
        !wr(GEN7_CP_AHB_CNTL, 1) || !wr(GEN7_RBBM_PERFCTR_CNTL, 1))
        return false;
    const uint32_t bank = (PongAdrenoHighestBankBit - 13) & 3;
    if (!wr(GEN7_RB_NC_MODE_CNTL, (1u << 11) | (1u << 4) | (bank << 1)) ||
        !wr(GEN7_TPL1_NC_MODE_CNTL, bank << 1) || !wr(GEN7_SP_NC_MODE_CNTL, (2u << 4) | (bank << 1)) ||
        !wr(GEN7_UCHE_MODE_CNTL, bank << 21) ||
        !wr(GEN7_RBBM_INTERFACE_HANG_INT_CNTL, (1u << 30) | 0xcfffff) || !wr(GEN7_UCHE_CLIENT_PF, 0x81) ||
        !wr(GEN7_RB_CMP_DBG_ECO_CNTL, rd(GEN7_RB_CMP_DBG_ECO_CNTL) | (1u << 11)) ||
        !wr(GEN7_CP_PROTECT_CNTL, 11))
        return false;
    for (uint32_t pipe = 1; pipe <= 2; pipe++)
        if (!wr(GEN7_CP_APERTURE_CNTL_HOST, pipe << 12) || !wr(GEN7_GRAS_NC_MODE_CNTL, bank << 5))
            return false;
    if (!wr(GEN7_CP_APERTURE_CNTL_HOST, 0) || !wr(GEN7_RBBM_NC_MODE_CNTL, 1)) return false;
    for (const auto &p : PongCpProtect)
        if (!wr(p[0], p[1])) return false;
    if (!wr(GEN7_CP_APRIV_CNTL, 0x6f) || !wr(GEN7_CP_BV_APRIV_CNTL, 0xf) || !wr(GEN7_CP_LPAC_APRIV_CNTL, 0xf) ||
        !wr(GEN7_CP_CHICKEN_DBG, 1) || !wr(GEN7_CP_BV_CHICKEN_DBG, 1) || !wr(GEN7_CP_LPAC_CHICKEN_DBG, 1) ||
        !wr(GEN7_GPU_GMU_AO_GMU_CGC_MODE_CNTL, 0x20000) || !wr(GEN7_GPU_GMU_AO_GMU_CGC_DELAY_CNTL, 0x10111) ||
        !wr(GEN7_GPU_GMU_AO_GMU_CGC_HYST_CNTL, 0x5555))
        return false;
    for (const auto &p : PongCpHwcg)
        if (!wr(p[0], p[1])) return false;
    if (!wr(GEN7_RBBM_CLOCK_CNTL, 0x8aa8aa82) || rd(GEN7_RBBM_CLOCK_CNTL) != 0x8aa8aa82) return false;
    if (!first) return !gpu->poisoned;
    constexpr unsigned count = sizeof(PongCpRestore) / sizeof(*PongCpRestore);
    uint32_t values[count] = {};
    for (unsigned i = 0; i < count; i++) values[i] = rd(PongCpRestore[i]);
    const uint32_t dynamic[] = {0, GEN7_RBBM_PERFCTR_CNTL, 1};
    size_t written = 0;
    static uint8_t pwrup_buf[GpuPageBytes];
    bzero(pwrup_buf, sizeof(pwrup_buf));
    const NativeAdrenoPwrupCounts counts = {0, count, 1};
    if (NativeAdrenoPwrupList::pack(counts, nullptr, nullptr, PongCpRestore, values, dynamic,
                                    pwrup_buf, sizeof(pwrup_buf), &written))
        return false;
    for (size_t i = 0; i < sizeof(pwrup_buf); ++i) gpu->gpu_cpu[3][i] = pwrup_buf[i];
    __asm__ volatile("dsb sy" ::: "memory");
    return !gpu->poisoned;
}

/* The CP runs its microcode and has CP_ME_INIT on the empty ring. */
static IOReturn cp_boot(NativeAdrenoCpInit *init)
{
    if (!wr64(GEN7_CP_BV_RB_RPTR_ADDR_LO, gpu->gpu_buffers[2].iova + 8) ||
        !wr64(GEN7_CP_SQE_INSTR_BASE_LO, gpu->gpu_buffers[0].iova) || !wr(GEN7_CP_SQE_CNTL, 1))
        return kIOReturnIOError;
    const NativeAdrenoCpInitConfig config = {gpu->gpu_buffers[0].iova, gpu->gpu_buffers[3].iova, 1};
    uint32_t unused_fence = 0;
    return init->run(&gpu->ops.registers, &gpu->ring, &config, &unused_fence, false);
}
/* CP_SET_SECURE_MODE 0, which the ZAP firmware lets the CP do. */
static IOReturn cp_nonsecure()
{
    uint32_t words[2] = {};
    return AdrenoPM4Type7(0x66, 1, words) == AdrenoPM4Success ? gpu->ring.submitUnfenced(words, 2) : kIOReturnIOError;
}

/* A hung GPU again, as Linux's a6xx_recover but with GX powered all the time: the GMU holds it on, and with IFPC and ACD off, as here, its
 * blocks can be reset beneath the running GMU (UniXNU's sheng, an Adreno 740: gpuRestart in package/GpuPowerProbe.cpp). The SMMU is not in GX,
 * and the ZAP firmware stays in place. */
static IOReturn shared_stop()
{
    const uint32_t power = rd(GEN7_GMU_GFX_PWR_CLK_STATUS);
    if (power & 3) return failed("GPU reset: GX is off", kIOReturnNotReady, power);
    if (!wr(GEN7_RBBM_INT_0_MASK, 0) || !wr(GEN7_CP_SQE_CNTL, 3)) return kIOReturnIOError;
    const IOReturn status = gpu->ring.busHalt(true, 1000000);
    if (status) return failed("GPU reset: bus not quiet", status, (uint64_t(rd(GEN7_GBIF_HALT)) << 32) | rd(GEN7_GBIF_HALT_ACK), rd(GEN7_RBBM_STATUS));
    for (uint32_t reset = 2; reset--;) {
        if (!wr(GEN7_RBBM_SW_RESET_CMD, reset)) return kIOReturnIOError;
        (void)rd(GEN7_RBBM_SW_RESET_CMD);
        IODelay(100);
    }
    return gpu->poisoned ? kIOReturnIOError : kIOReturnSuccess;
}
static IOReturn shared_start()
{
    const NativeAdrenoRingClock clock{nullptr, now, nullptr};
    NativeAdrenoCpInit init;
    unsigned step = 1;
    IOReturn status = hardware_init(false) ? kIOReturnSuccess : kIOReturnIOError;
    if (!status) reprogram_llcc_on_restart();
    if (!status) step = 2, status = gpu->ring.restart(gpu->ring.lastSubmitted());
    if (!status) step = 3, status = cp_boot(&init);
    if (!status) step = 4, status = gpu->ring.idle(&clock, 1000000);
    if (!status) step = 5, status = cp_nonsecure();
    if (!status) step = 6, status = gpu->ring.idle(&clock, 1000000);
    if (!status) step = 7, status = wr(GEN7_RBBM_INT_CLEAR_CMD, ~0u) ? gpu->irq.programMask(nullptr) : kIOReturnIOError;
    note("GPU reset", unsigned(status), step, (uint64_t(rd(GEN7_RBBM_STATUS)) << 32) | rd(GEN7_CP_HW_FAULT));
    return status;
}

/* The shared address space of LiuqinGpu keeps the ring and the fences from the programs with pages only privileged accesses reach. The CP's
 * are (CP_APRIV_CNTL above); this sees it, on the table in use, before anything depends on it. */
static bool privileged_write(NativeAdrenoVm *vm)
{
    constexpr uint64_t iova = 0x18000000;
    constexpr uint32_t word = 0x730a9a11;
    NativeAdrenoMemory memory;
    uint64_t handle = 0;
    auto status = memory.allocate(PAGE_SIZE, gpu->output_bits, true, PAGE_SIZE);
    if (!status) status = memory.makeWriteCombined();
    if (!status) status = vm->map(&memory, 0, iova, ArmSmmu4KRead | ArmSmmu4KWrite | ArmSmmu4KPrivileged, 0, 2, &handle);
    uint32_t words[4] = {0, uint32_t(iova), uint32_t(iova >> 32), word}, fence = 0;
    if (!status && (AdrenoPM4Type7(0x3d, 3, words) != AdrenoPM4Success || gpu->ring.submit(words, 4, &fence))) status = kIOReturnIOError;
    if (!status && !shared_wait(fence)) status = kIOReturnTimeout;
    uint64_t address = 0;
    const uint32_t fault = shared_fault(&address);
    const uint32_t seen = status ? 0 : *static_cast<volatile uint32_t *>(memory.mapping());
    note("CP privileged write", unsigned(status), (uint64_t(seen) << 32) | fault, address);
    if (handle && vm->unmap(handle)) return false;
    (void)memory.release();
    return !status && !fault && seen == word;
}

static LiuqinGpuBuffer shared_buffer(unsigned index)
{
    return {gpu->gpu_buffers[index].physical, gpu->gpu_buffers[index].bytes, gpu->gpu_buffers[index].iova};
}
/* The GPU to LiuqinGpu's core. back: it can still be given to the other driver. */
static IOReturn start_shared(NativeAdrenoVm *vm, bool rehearsal, bool *back)
{
    *back = true;
    if (!gpu->ops.smmu.read64 || !gpu->ops.smmu.write64 || !native_adreno_io_coherent) return kIOReturnUnsupported;
    if (!privileged_write(vm)) return kIOReturnNotPermitted;
    gpu->ring.setTimeline(false);
    LiuqinGpuBoard board = {};
    board.ring = &gpu->ring;
    board.smmu = &gpu->ops.smmu;
    board.context_offset = gpu->bank_offset;
    board.input_bits = gpu->input_bits;
    board.output_bits = gpu->output_bits;
    board.microcode = shared_buffer(0);
    board.ring_memory = shared_buffer(1);
    board.fences = shared_buffer(2);
    board.power_up = shared_buffer(3);
    board.scratch = shared_buffer(4);
    board.fence = reinterpret_cast<const volatile uint32_t *>(gpu->gpu_cpu[2]) + 1;
    const size_t slot = gpu->gpu_buffers[4].bytes - sizeof(uint64_t);
    board.clock_slot = reinterpret_cast<volatile uint64_t *>(gpu->gpu_cpu[4] + slot);
    board.clock_iova = gpu->gpu_buffers[4].iova + slot;
    board.gmem_base = GmemBaseIova;
    board.uche_trap_base = 0x1fffffffff000ULL;
    board.chip_id = PongAdrenoChipId;
    board.gmem_bytes = PongAdrenoGmemBytes;
    board.highest_bank_bit = PongAdrenoHighestBankBit;
    board.ubwc_swizzle = 6;
    board.ubwc_version = 4;
    board.macrotile_mode = 1;
    board.rehearsal = rehearsal;
    board.wait = shared_wait;
    board.fault = shared_fault;
    board.cut = shared_cut;
    board.progress = shared_progress;
    board.busy = shared_busy;
    board.stuck = shared_stuck;
    board.stop = shared_stop;
    board.start = shared_start;
    board.note = note;
    return PongAdrenoPublishShared(&board, back);
}
} // namespace

IOReturn PongAdrenoCpPrepare(const PongCpOps *ops)
{
    if (gpu || !ops || !ops->record) return kIOReturnBadArgument;
    gpu = new Device;
    if (!gpu) return kIOReturnNoMemory;
    gpu->scm_lock = IOLockAlloc();
    if (!gpu->scm_lock) return kIOReturnNoMemory;
    gpu->ops = *ops;
    native_adreno_vm_now_us = vm_now;
    const uint32_t id0 = sr(0x20), id1 = sr(0x24), id2 = sr(0x28);
    const unsigned count = (id0 & 255) > PongAdrenoStreamSlots ? PongAdrenoStreamSlots : (id0 & 255);
    const unsigned pages = 1u << (((id1 >> 28) & 7) + 1);
    const bool ex = (id0 >> 8) & 1;
    const uint8_t bits[] = {32, 36, 40, 42, 44, 48};
    const unsigned code = (id2 >> 4) & 15;
    if ((id1 >> 31) || count < gpu_stream_count || (id1 & 255) < 2 || code >= 6)
        return failed("FAIL GPU SMMU IDs", kIOReturnUnsupported, id0, (uint64_t(id1) << 32) | id2);
    gpu->output_bits = bits[code] > 40 ? 40 : bits[code];
    unsigned slots[gpu_stream_count] = {~0u, ~0u, ~0u, ~0u}, found = 0;
    for (unsigned i = 0; i < count; i++) {
        const uint32_t smr = sr(0x800 + 4 * i), sc = sr(0xc00 + 4 * i);
        const bool valid = ex ? !!(sc & 1024) : !!(smr & 0x80000000);
        if (!valid) continue;
        const uint32_t mask = (smr >> 16) & (ex ? 65535 : 32767), sid = smr & 65535;
        bool matches = false;
        for (uint16_t wanted : gpu_sids) matches |= !((sid ^ wanted) & ~mask & 65535);
        if (matches) {
            if ((mask != 0 && mask != 0x400) || (sid & ~0x401u) || found == gpu_stream_count)
                return failed("FAIL GPU stream mask", kIOReturnBusy, i, smr);
            slots[found++] = i;
            if (!sw(0xc00 + 4 * i, 0x20000 | (ex ? 1024 : 0))) return kIOReturnIOError;
        } else if (!(sc & 0x30000) && !(sc & 255)) {
            return failed("FAIL GPU bank 0 in use", kIOReturnBusy, smr, sc);
        }
    }
    for (unsigned i = 0; i < count && found < gpu_stream_count; i++) {
        const bool valid = ex ? !!(sr(0xc00 + 4 * i) & 1024) : !!(sr(0x800 + 4 * i) & 0x80000000);
        bool leased = false;
        for (unsigned j = 0; j < found; j++) leased |= slots[j] == i;
        if (!valid && !leased) slots[found++] = i;
    }
    if (found != gpu_stream_count) return failed("FAIL GPU stream slots", kIOReturnNoResources, found, count);
    memcpy(gpu->slots, slots, sizeof(slots));
    gpu->stream_off = 0x20000u | (ex ? 1024u : 0u);
    const size_t bank = size_t(pages) * 4096;
    gpu->bank_offset = bank;
    if (!sw(bank, 0) || sr(bank)) return failed("FAIL GPU bank off", kIOReturnIOError, sr(bank));
    /* SM8475 qcom,qsmmu-v500 ACTLR = 0x32b. */
    constexpr uint32_t actlr = 0x32b;
    if (!sw(bank + 4, actlr) || sr(bank + 4) != actlr || (sr(bank + 0x58) & SmmuContextFaultMask))
        return failed("FAIL GPU ACTLR/FSR", kIOReturnIOError, sr(bank + 4), sr(bank + 0x58));
    for (unsigned i = 0; i < gpu_stream_count; i++) {
        if (!sw(0xc00 + slots[i] * 4, 0x20000) ||
            !sw(0x800 + slots[i] * 4, (ex ? 0 : 0x80000000u) | gpu_sids[i]) ||
            !sw(0xc00 + slots[i] * 4, 0x20000 | (ex ? 1024 : 0)))
            return kIOReturnIOError;
    }
    IOReturn status = NativeAdrenoGpuContextBringupStreams(
        &ops->smmu, 0, 2, slots, gpu_sids, gpu_stream_count, nullptr, &gpu->ctx_report);
    if (!status && sr(bank + 4) != actlr) {
        if (!sw(bank + 4, actlr) || sr(bank + 4) != actlr) status = kIOReturnIOError;
        else {
            (void)sw(bank + 0x618, 0);
            (void)sw(bank + 0x7f0, 0);
            const uint64_t b = now(nullptr);
            while ((sr(bank + 0x7f4) & 1u) && now(nullptr) - b < 2000) IODelay(1);
        }
    }
    if (!status) {
        gpu->input_bits = NativeAdrenoGpuContextInputBits();
        if (gpu->ctx_report.output_bits) gpu->output_bits = gpu->ctx_report.output_bits;
        if (gpu->input_bits <= 32 || gpu->input_bits > 48) status = kIOReturnUnsupported;
    }
    if (!status) status = NativeAdrenoGpuContextBuffers(gpu->gpu_buffers);
    for (unsigned i = 0; i < 5 && !status; ++i) {
        IODeviceMemory *m = IODeviceMemory::withRange(gpu->gpu_buffers[i].physical, gpu->gpu_buffers[i].bytes);
        if (m) {
            gpu->gpu_maps[i] = OSSharedPtr<IOMemoryMap>(m->map(kIOMapAnywhere | kIOMapWriteCombineCache), OSNoRetain);
            m->release();
        }
        if (!gpu->gpu_maps[i]) {
            status = kIOReturnNoMemory;
            break;
        }
        gpu->gpu_cpu[i] = reinterpret_cast<volatile uint8_t *>(gpu->gpu_maps[i]->getVirtualAddress());
    }
    if (!status && (PongAdrenoSqeFirmwareBytes < 8 || PongAdrenoSqeFirmwareBytes - 4 > gpu->gpu_buffers[0].bytes))
        status = kIOReturnBadArgument;
    if (!status) {
        for (size_t i = 4; i < PongAdrenoSqeFirmwareBytes; ++i)
            gpu->gpu_cpu[0][i - 4] = PongAdrenoSqeFirmware[i];
        __asm__ volatile("dsb sy" ::: "memory");
    }
    note("GPU 48b ctx/SQE ready", unsigned(status),
         (uint64_t(gpu->input_bits) << 32) | gpu->output_bits,
         (uint64_t(gpu->ctx_report.step) << 32) | gpu->ctx_report.routes_verified);
    gpu->prepared = !status;
    return status;
}

IOReturn PongAdrenoCpStart(PongGpuGmuDevice *gmu)
{
    if (!gpu || !gpu->prepared || gpu->started || !gmu) return kIOReturnNotReady;
    PongGpuPowerResult power = {};
    const auto held = PongAdrenoGmuHoldGpu(gmu, &power);
    note("GX OOB/START", held, power.phase, power.firmware_error);
    if (held) return kIOReturnNotReady;
    const uint64_t began = now(nullptr);
    while ((rd(GEN7_GMU_GFX_PWR_CLK_STATUS) & 3) && now(nullptr) - began < 100000) IODelay(10);
    if (gpu->poisoned || (rd(GEN7_GMU_GFX_PWR_CLK_STATUS) & 3)) {
        note("GX power/clock not on", 1, rd(GEN7_GMU_GFX_PWR_CLK_STATUS));
        return kIOReturnNotReady;
    }
    if (!hardware_init()) {
        note("CP hw_init failed", 1, rd(GEN7_RBBM_CLOCK_CNTL), gpu->poisoned);
        return kIOReturnIOError;
    }
    configure_llcc();
    NativeAdrenoRingCache cache = {nullptr, publish_ring, acquire_fence};
    auto status = gpu->ring.attach(&gpu->ops.registers, &cache,
                                   const_cast<uint8_t *>(gpu->gpu_cpu[1]), gpu->gpu_buffers[1].bytes, gpu->gpu_buffers[1].iova,
                                   const_cast<uint8_t *>(gpu->gpu_cpu[2]), gpu->gpu_buffers[2].bytes, gpu->gpu_buffers[2].iova);
    uint32_t fence = 0;
    if (!status) status = cp_boot(&gpu->init);
    const uint32_t init_wptr = gpu->ring.writePointer();
    note("CP_ME_INIT submitted", unsigned(status), init_wptr, (uint64_t(rd(GEN7_CP_RB_RPTR)) << 32) | rd(GEN7_CP_RB_WPTR));
    if (status || !wait_bootstrap(init_wptr, "CP_ME_INIT drained")) return kIOReturnIOError;
    if (!authorize()) return kIOReturnNotPermitted;
    if (cp_nonsecure()) return kIOReturnIOError;
    const uint32_t ns_wptr = gpu->ring.writePointer();
    if (!wait_bootstrap(ns_wptr, "CP nonsecure drained")) return kIOReturnIOError;
    auto *scratch = reinterpret_cast<volatile uint32_t *>(gpu->gpu_cpu[4]);
    scratch[0] = 0;
    __asm__ volatile("dsb sy" ::: "memory");
    uint32_t write[4] = {0, uint32_t(gpu->gpu_buffers[4].iova), uint32_t(gpu->gpu_buffers[4].iova >> 32), 0x7300302};
    if (AdrenoPM4Type7(0x3d, 3, write) != AdrenoPM4Success || gpu->ring.submit(write, 4, &fence) || !wait_fence(fence))
        return kIOReturnIOError;
    __asm__ volatile("dsb sy" ::: "memory");
    if (scratch[0] != write[3]) {
        note("CP nonsecure write incomplete", 1, scratch[0]);
        return kIOReturnIOError;
    }
    status = gpu->irq.attach(&gpu->ops.registers);
    uint32_t route = 0;
    uint64_t affinity = 0;
    /* SM8475 GPU IRQ: GIC_SPI 300 (architectural INTID 332), level-high. */
    if (!status) status = armcpu_spi_attach(332, false, interrupt, nullptr, &route, &affinity);
    if (!status) status = gpu->irq.programMask(nullptr);
    note("GPU IRQ 332", unsigned(status), route, affinity);
    if (status) {
        wr(GEN7_RBBM_INT_0_MASK, 0);
        return status;
    }
    gpu->irq_attached = true;
    NativeAdrenoVm *vm = NativeAdrenoGpuContextVm();
    if (!vm) return kIOReturnNotReady;
    status = gpu->submit.attach(vm, &gpu->ring);
    NativeAdrenoTimeIo timer = {gpu->ops.registers.cookie, gpu->ops.registers.read32};
    if (!status) status = gpu->timer.attach(&timer, NativeAdrenoTimeCp);
    uint64_t ticks = 0;
    if (!status) status = gpu->timer.read(&ticks);
    if (status || !ticks) return status ? status : kIOReturnNotReady;
    unsigned timeline = 0;
    PE_parse_boot_argn("gpu-timeline", &timeline, sizeof(timeline));
    gpu->ring.setTimeline(timeline != 0);
    gpu->started = true;
    {
        unsigned wc = 1;
        PE_parse_boot_argn("gpu-wc", &wc, sizeof(wc));
        native_adreno_wc_enabled = wc ? 1 : 0;
    }
    /* gpu-owned-coherent=1 (macOS: package/BootWatchdogPolicy.c) offers clients cached coherent memory, if it proves to be coherent. */
    unsigned owned = 0;
    PE_parse_boot_argn("gpu-owned-coherent", &owned, sizeof(owned));
    const PongCoherence coherence = PongAdrenoTryCoherence(vm, copy_page);
    native_adreno_io_coherent = coherence.proven;
    native_adreno_owned_coherent = owned != 0;
    note(coherence.proven ? "GPU sees CPU caches" : "GPU does not see CPU caches", unsigned(coherence.status),
         (uint64_t(coherence.attempts) << 32) | coherence.stale_lines,
         (uint64_t(coherence.read) << 32) | (coherence.written << 16) | coherence.written_memory);
    /* gpu-turnip=1: the driver that compiles Metal itself (drivers/LiuqinGpu). What fails before the GPU is on its table leaves this one.
     * 2 tries the change of tables and a job, then goes back. */
    unsigned turnip = 0;
    PE_parse_boot_argn("gpu-turnip", &turnip, sizeof(turnip));
    if (turnip) {
        bool back = true;
        status = start_shared(vm, turnip == 2, &back);
        const uint32_t fatal = __atomic_load_n(&gpu->irq_fatal, __ATOMIC_ACQUIRE);
        note("GPU on the shared space", unsigned(status), back, fatal);
        if (fatal) {
            /* Until the hand-over interrupt() took it for the end of the GPU and masked every class. The other driver would not take it. */
            back = false;
            if (!status) status = gpu->irq.programMask(nullptr);
        }
        if (!status || !back) return status;
        gpu->ring.setTimeline(timeline != 0);
    }
    openCpAperture();
    const uint64_t va_size = gpu->input_bits > 32 ? (UINT64_C(1) << gpu->input_bits) - GpuClientVaStart : 0;
    gpu->backend = {
        vm, &gpu->submit, &gpu->ring, &gpu->timer, &gpu->status,
        {nullptr, now, idle},
        {PongAdrenoChipId, PongAdrenoGmemBytes, GmemBaseIova, 0x1fffffffff000ULL, GpuClientVaStart, va_size,
         PongAdrenoHighestBankBit, 6, 1, 4, NativeAdrenoDeviceClientIova, 0},
        gpu->input_bits, gpu->output_bits, client_healthy
    };
    note("CP ready; nonsecure fence ok", 0, fence, ticks);
    return PongAdrenoPublishClient(&gpu->backend) ? kIOReturnSuccess : kIOReturnNoResources;
}
