/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The video processor of the Xiaomi Pad 6 Pro (SM8475, VPU 2.0) under the QcomIris driver: what mainline's iris_probe and platform code
 * give the iris core. The VPU's translating domain on the apps SMMU (stream IDs 0x2180 and 0x2187, mask 0x400), a second one with
 * protected memory for the encoder (0x2184, LiuqinVideoSecure.h), the HFI queues and SFR,
 * the interrupt (SPI 174) as a threaded interrupt, the deferred work (autosuspend and the system error recovery), the clocks and power
 * domains through LiuqinVideoCc, the RPMh votes, and the firmware through the peripheral authentication service (PAS 9) from the Data
 * addon. After package/VideoProbe.cpp of UniXNU-sheng, whose tablet has the SM8550. Boot argument hw-video=0 leaves all of it out, and
 * VideoToolbox its own codecs.
 *
 * RPMh: on the first power-on MMCX and MXC are voted to nominal and the MM1 bus clock enabled; the votes are never lowered, because the
 * panel hangs on the same rails (one fixed operating point, MVS0 at 1332 MHz, the core at 444 MHz). Between the clips the clocks and the
 * VPU's own power domains are off (autosuspend). */
#include <IOKit/IOLib.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <kern/thread.h>
#include <kern/clock.h>
#include <pexpert/pexpert.h>
#include <sys/errno.h>
#include "AppsSmmuLock.h"
#include "QcomIrisDevice.h"
extern "C" {
#include "QcomMdt.h"
#include "QcomRpmh.h"
#include "QcomScm.h"
#include "LiuqinVideoSmmu.h"
#include "LiuqinVideoSecure.h"
#include "LiuqinVideoCc.h"
#include "ArmSmmu4KLive.h"
#include "QcomIrisMmu.h"
void native_liuqin_scm_lock(void);
void native_liuqin_scm_unlock(void);
void native_liuqin_pas_lock(void);
void native_liuqin_pas_unlock(void);
int sheng_fw_open(const char *path, void **handle, uint64_t *size);
int sheng_fw_read(void *handle, uint64_t offset, void *to, size_t length);
void sheng_fw_close(void *handle);
int armcpu_spi_attach(uint32_t, bool, void (*)(void *), void *, uint32_t *, uint64_t *) __attribute__((weak_import));
int armcpu_spi_mask(uint32_t, bool) __attribute__((weak_import));
extern volatile int native_gpu_addon_stage;
extern volatile int32_t vt_host_encoder __attribute__((weak_import));             // VtHost.cpp
extern void (*volatile vt_host_step)(const char *) __attribute__((weak_import));
void boot_log_step(const char *stage) __attribute__((weak_import));               // on the medium before it returns
int liuqin_video_encoder(int set, int value);
size_t liuqin_video_diag(char *out, size_t capacity);
extern char vt_host_trace[][112] __attribute__((weak_import));
extern volatile uint32_t vt_host_trace_count __attribute__((weak_import));
extern const uint32_t vt_host_trace_lines __attribute__((weak_import));
extern volatile uint32_t iris_media_stats[14] __attribute__((weak_import));
/* [0] stage (negative: the step that failed), [1] its error, [2] bank | asid << 8 | output bits << 24, [3] interrupts, [4] thread
 * passes, [5] core state, [6] last system error, [7] recoveries, [8] suspends, [9] resumes, [10] firmware load result, [11] videocc
 * failed step | value << 8, [12] SCM x0 of the last failed call, [13] its x1, [14] RPMh resources found (bit 0 mmcx, 1 mxc, 2 MM1),
 * [15] the last table status, [16] bytes mapped / 4 KiB, [17] live buffers. native_video_text: the firmware's image version. */
volatile int32_t native_video_stats[24];
char native_video_text[128];
/* The last buffer the VPU could not be given: [0] how many, [1] its bytes / 4 KiB, [2] the step (1 the memory, 2 wiring it, 3 its
 * translation), [3] the step's result, [4] the physical address bits the VPU's table reaches. */
volatile int32_t native_video_alloc[5];
/* The firmware's last debug messages (log-video=1 asks it for errors, fatal and high ones), newest last. */
char native_video_fw_text[4][100];
volatile uint32_t native_video_fw_lines;
/* Its error messages (VFW_E), whole: the first two kept, then the newest four. */
char native_video_fw_error[6][200];
volatile uint32_t native_video_fw_errors;
}

namespace {
constexpr uint64_t kVpu = QCOM_IRIS_BASE, kRsc = 0x17a20000, kCmdDb = 0x80860000, kCarveout = 0x85700000;
constexpr uint64_t kCarveoutSize = 0x700000, kCmdDbSize = 0x20000;
constexpr uint32_t kIntid = 32 + QCOM_IRIS_SPI, kMvs0Hz = 1332000000u, kRscTcs = 0xd00;
constexpr unsigned kOwnedTcs = 2;                 // shared with USB, the keyboard, the audio and the memory's speed, under the apps SMMU lock
constexpr uint32_t kLevelNominal = 256;           // RPMH_REGULATOR_LEVEL_NOM
constexpr uint16_t kSids[2] = {0x2180, 0x2187}, kSidMask = 0x400;
/* kern.hwencoder: how the encoder runs. 0 is not at all; the bits after the first take one part of it away each, which found
 * why the whole tablet stopped at the first picture up to 0.5.4 (LiuqinVideoSecure.h). */
enum EncoderBits : int {EncOn = 1, EncKeepBack = 2, EncSlow = 4, EncPowerHeld = 8,
    EncTalk = 16 /* the firmware's messages in kern.hwvideo_diag */, EncOneStage = 32, EncOnePipe = 64, EncAll = 127};
constexpr uint32_t kMvs0SlowHz = 720000000u;
volatile int encoderBits;
uint32_t bootDebug;   /* log-video=1 */
constexpr unsigned kPollBudget = 20000;
const char kFirmware[] = "/private/var/ngpu/firmware/qcom/sm8475/liuqin/vpu20_4v.mbn";

enum Stage {StMapped = 1, StDomain, StQueues, StInterrupt, StThreads, StReady};

enum SecureStep {SecurePick = 1, SecurePrepare, SecureProgrammed, SecureMap, SecureTables, SecureMemory, SecureRoute, SecureReady};

struct Window {IOMemoryMap *map; volatile uint8_t *va; uint64_t size;};
bool mapWindow(Window &w, uint64_t base, uint64_t size, IOOptionBits cache = kIOMapInhibitCache)
{
    IODeviceMemory *memory = IODeviceMemory::withRange(base, size);
    w.map = memory ? memory->map(kIOMapAnywhere | cache) : nullptr;
    if (memory) memory->release();
    w.va = w.map ? reinterpret_cast<volatile uint8_t *>(w.map->getVirtualAddress()) : nullptr;
    w.size = size;
    return w.va != nullptr;
}
void unmap(Window &w) {if (w.map) w.map->release(); w = {};}
void barrier() {__asm__ volatile("dsb sy" ::: "memory");}
uint32_t rd(const Window &w, uint64_t at) {return *reinterpret_cast<volatile uint32_t *>(w.va + at);}
void wr(const Window &w, uint64_t at, uint32_t value) {*reinterpret_cast<volatile uint32_t *>(w.va + at) = value; barrier();}
uint64_t nowMs() {uint64_t ns; absolutetime_to_nanoseconds(mach_absolute_time(), &ns); return ns / 1000000;}
void cleanToPoc(const volatile void *start, size_t length)
{
    uint64_t ctr;
    __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
    const uintptr_t line = static_cast<uintptr_t>(4) << ((ctr >> 16) & 15);
    for (uintptr_t a = reinterpret_cast<uintptr_t>(start) & ~(line - 1); a < reinterpret_cast<uintptr_t>(start) + length; a += line)
        __asm__ volatile("dc civac, %0" :: "r"(a) : "memory");
    barrier();
}
void fail(int step, int error) {native_video_stats[1] = error; native_video_stats[0] = -step;}

// ---- table pages of the VPU domain: one wired page at a time, sorted by physical address ----
struct TablePages {
    struct Page {uint64_t physical; volatile uint64_t *mapping; IOBufferMemoryDescriptor *memory;};
    Page *pages = nullptr;
    size_t count = 0, capacity = 0;
    uint64_t limit = 0;
    ArmSmmu4KTablePages provider = {};
    size_t lowerBound(uint64_t physical) const
    {
        size_t low = 0, high = count;
        while (low < high) {const size_t mid = low + (high - low) / 2; if (pages[mid].physical < physical) low = mid + 1; else high = mid;}
        return low;
    }
    static int allocate(void *cookie, uint64_t *physical, volatile uint64_t **mapping)
    {
        auto *self = static_cast<TablePages *>(cookie);
        if (self->count == self->capacity) {
            const size_t size = self->capacity ? self->capacity * 2 : 64;
            Page *made = IONewData(Page, size);
            if (!made) return 1;
            if (self->count) memcpy(made, self->pages, sizeof(Page) * self->count);
            if (self->pages) IODeleteData(self->pages, Page, self->capacity);
            self->pages = made; self->capacity = size;
        }
        IOBufferMemoryDescriptor *page = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task,
            (IOOptionBits)kIODirectionInOut | (IOOptionBits)kIOMemoryPhysicallyContiguous, 4096, (self->limit - 1) & ~UINT64_C(4095));
        if (!page) return 1;
        if (page->prepare() != kIOReturnSuccess) {page->release(); return 1;}
        IOByteCount length = 0;
        const addr64_t at = page->getPhysicalSegment(0, &length, kIOMemoryMapperNone);
        void *virt = page->getBytesNoCopy();
        if (!at || (at & 4095) || at >= self->limit || length < 4096 || !virt) {page->complete(); page->release(); return 1;}
        memset(virt, 0, 4096);
        cleanToPoc(virt, 4096);
        const size_t i = self->lowerBound(at);
        memmove(self->pages + i + 1, self->pages + i, sizeof(Page) * (self->count - i));
        self->pages[i] = {at, static_cast<volatile uint64_t *>(virt), page};
        ++self->count;
        *physical = at; *mapping = static_cast<volatile uint64_t *>(virt);
        return 0;
    }
    static volatile uint64_t *find(void *cookie, uint64_t physical)
    {
        auto *self = static_cast<TablePages *>(cookie);
        const size_t i = self->lowerBound(physical);
        return i < self->count && self->pages[i].physical == physical ? self->pages[i].mapping : nullptr;
    }
    static int overlaps(void *cookie, uint64_t physical, uint64_t bytes)
    {
        auto *self = static_cast<TablePages *>(cookie);
        if (!bytes || !self->count) return 0;
        const size_t i = self->lowerBound(physical > 4095 ? physical - 4095 : 0);
        return i < self->count && self->pages[i].physical < physical + bytes;
    }
};
// The apps SMMU walks its tables without snooping: a changed page is cleaned to the point of coherency.
int publishTable(void *, volatile uint64_t *page, size_t bytes) {cleanToPoc(page, bytes); return 0;}

struct Video {
    Window vpu, gcc, videocc, smmu, rsc;
    IOLock *lock;
    struct qcom_iris_core core;
    struct qcom_iris_vpu_io vpuIo;
    struct liuqin_video_cc_io ccIo;
    struct liuqin_video_cc_state cc;
    struct liuqin_video_smmu_domain domain;
    struct qcom_iris_mmu mmu;
    TablePages tables;
    QcomIrisBuffer uc;
    /* The encoder's secure memory: step 0 not asked for yet, 1 to 7 being set up, 8 ready; result is what stopped it, for good. */
    struct {
        IOBufferMemoryDescriptor *memory;
        struct liuqin_video_smmu_domain domain;
        struct qcom_iris_mmu mmu;
        TablePages tables;
        uint32_t taken;
        int step, result;
    } secure;
    bool voted, ready, initSignalled;
    IOSimpleLock *irqLock;
    unsigned irqDepth;
    volatile uint32_t irqPending;
    uint64_t suspendAt, recoveryAt;   // 0: none
    uint32_t workPending;
} v;

// ---- register access ----
uint32_t vpuRead(void *, uint32_t offset) {return rd(v.vpu, offset);}
void vpuWrite(void *, uint32_t offset, uint32_t value) {wr(v.vpu, offset, value);}
void delayUs(void *, unsigned us) {IODelay(us);}
uint32_t ccRead(void *, enum liuqin_video_cc_window w, uint32_t offset) {return rd(w == LiuqinVideoGcc ? v.gcc : v.videocc, offset);}
void ccWrite(void *, enum liuqin_video_cc_window w, uint32_t offset, uint32_t value) {wr(w == LiuqinVideoGcc ? v.gcc : v.videocc, offset, value);}
uint32_t smmuRead(void *, uint32_t offset) {return rd(v.smmu, offset);}
void smmuWrite(void *, uint32_t offset, uint32_t value) {wr(v.smmu, offset, value);}
int kitRead32(void *, size_t at, uint32_t *value) {if (at + 4 > v.smmu.size) return 1; *value = rd(v.smmu, at); return 0;}
int kitRead64(void *, size_t at, uint64_t *value)
{
    if (at + 8 > v.smmu.size || (at & 7)) return 1;
    *value = *reinterpret_cast<volatile uint64_t *>(v.smmu.va + at);
    return 0;
}
int kitWrite32(void *, size_t at, uint32_t value) {if (at + 4 > v.smmu.size) return 1; wr(v.smmu, at, value); return 0;}
int kitWrite64(void *, size_t at, uint64_t value)
{
    if (at + 8 > v.smmu.size || (at & 7)) return 1;
    *reinterpret_cast<volatile uint64_t *>(v.smmu.va + at) = value;
    barrier();
    return 0;
}
int kitBarrier(void *) {barrier(); return 0;}

// ---- secure world calls: SMCCC with up to four value arguments, interrupted calls resumed, busy ones retried ----
// All yielding, from the core's ops under v.lock (a mutex) on a kernel thread: each attempt holds the board's SCM lock through its
// resumes (LiuqinScmLock.c), not across the busy pause.
struct ScmResult {int64_t x0; uint64_t x1;};
/* d: the fourth argument, or with more than four the physical address of the fourth and the rest. */
ScmResult scmCall(uint32_t svc, uint32_t command, uint32_t arginfo, uint64_t a, uint64_t b, uint64_t c, uint64_t d)
{
    ScmResult result = {-1, 0};
    for (unsigned busy = 0; busy < 20; ++busy) {
        uint64_t function = qcom_scm_fn(svc, command), session = 0;
        native_liuqin_scm_lock();
        for (unsigned resumes = 0;;) {
            register uint64_t x0 __asm__("x0") = function, x1 __asm__("x1") = arginfo, x2 __asm__("x2") = a, x3 __asm__("x3") = b,
                              x4 __asm__("x4") = c, x5 __asm__("x5") = d, x6 __asm__("x6") = session, x7 __asm__("x7") = 0;
            __asm__ volatile("smc #0" : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3), "+r"(x4), "+r"(x5), "+r"(x6), "+r"(x7)
                             :: "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17", "memory");
            result = {(int64_t)x0, x1};
            if ((int64_t)x0 != QCOM_SCM_INTERRUPTED || ++resumes > 100000) break;
            function = QCOM_SCM_INTERRUPTED;
            session = x6;
        }
        native_liuqin_scm_unlock();
        if (result.x0 != QCOM_SCM_V2_EBUSY) break;
        IOSleep(30);
    }
    if (result.x0 || result.x1) {native_video_stats[12] = (int32_t)result.x0; native_video_stats[13] = (int32_t)result.x1;}
    return result;
}
ScmResult scm(uint32_t svc, uint32_t command, unsigned count, uint64_t a, uint64_t b, uint64_t c, uint64_t d, unsigned rwSecond = 0)
{
    return scmCall(svc, command, qcom_scm_args(count, 0, rwSecond ? QCOM_SCM_RW : 0, 0), a, b, c, d);
}
bool scmOk(const ScmResult &r) {return r.x0 == 0 && r.x1 == 0;}
constexpr uint32_t kSvcBoot = 0x01, kBootSetRemoteState = 0x0a, kSvcMp = 0x0c, kMpVideoVar = 0x08;

// ---- RPMh: MMCX and MXC at nominal, MM1 enabled; raised once, never lowered ----
bool vote()
{
    if (v.voted) return true;
    uint8_t *db = static_cast<uint8_t *>(IOMallocData(kCmdDbSize));
    Window dbw = {};
    bool ok = db && mapWindow(dbw, kCmdDb, kCmdDbSize) && (v.rsc.va || mapWindow(v.rsc, kRsc, 0x10000));
    if (ok) {
        for (uint32_t i = 0; i < kCmdDbSize; i += 4) {const uint32_t w = rd(dbw, i); memcpy(db + i, &w, 4);}
        const QcomRscLayout layout = qcom_rsc_layout(rd(v.rsc, 0));
        QcomRpmhResource mmcx, mxc, mm1;
        uint32_t mmcxLevel = 0, mxcLevel = 0;
        if (!qcom_cmd_db_find(db, kCmdDbSize, "mmcx.lvl", &mmcx) && !qcom_rpmh_level_index(&mmcx, kLevelNominal, &mmcxLevel))
            native_video_stats[14] |= 1;
        if (!qcom_cmd_db_find(db, kCmdDbSize, "mxc.lvl", &mxc) && !qcom_rpmh_level_index(&mxc, kLevelNominal, &mxcLevel))
            native_video_stats[14] |= 2;
        if (!qcom_cmd_db_find(db, kCmdDbSize, "MM1", &mm1)) native_video_stats[14] |= 4;
        ok = native_video_stats[14] == 7;
        AppsSmmuLock guard;
        auto send = [&](uint32_t address, uint32_t value) {
            QcomRpmhWrite writes[16];
            const unsigned n = qcom_rpmh_active_request(&layout, kOwnedTcs, &address, &value, 1, writes, 16);
            for (unsigned i = 0; i < n; ++i) wr(v.rsc, kRscTcs + writes[i].offset, writes[i].value);
            IOSleep(2);
            const unsigned m = qcom_rpmh_finish(&layout, kOwnedTcs, writes, 16);
            for (unsigned i = 0; i < m; ++i) wr(v.rsc, kRscTcs + writes[i].offset, writes[i].value);
        };
        if (ok) {
            send(mxc.address, mxcLevel);
            send(mmcx.address, mmcxLevel);
            // bcm_mm1 has an enable mask: BCM_TCS_CMD(commit, valid, vote_x 0, vote_y enable_mask 1)
            send(mm1.address, 1u << 30 | 1u << 29 | 1u);
        }
    }
    unmap(dbw);
    if (db) IOFreeData(db, kCmdDbSize);
    v.voted = ok;
    return ok;
}

// ---- the core's platform ops ----
int powerOnController(void *)
{
    if (!vote()) return -EIO;
    const uint32_t hz = encoderBits & EncSlow ? kMvs0SlowHz : kMvs0Hz;
    if (v.cc.configured && !v.cc.controller_on && v.cc.mvs0_hz != hz) v.cc.configured = false;   /* the PLL is off: set again below */
    if (!liuqin_video_cc_configure(&v.ccIo, &v.cc, hz) || !liuqin_video_cc_controller_on(&v.ccIo, &v.cc)) {
        native_video_stats[11] = (int32_t)(v.cc.failed_step | v.cc.failed_value << 8);
        return -EIO;
    }
    return 0;
}
int powerOnHardware(void *)
{
    if (liuqin_video_cc_hardware_on(&v.ccIo, &v.cc)) return 0;
    native_video_stats[11] = (int32_t)(v.cc.failed_step | v.cc.failed_value << 8);
    return -EIO;
}
int setHwmode(void *) {return encoderBits & EncPowerHeld || liuqin_video_cc_hardware_mode(&v.ccIo, &v.cc, true) ? 0 : -EIO;}
void powerOffHardware(void *)
{
    (void)liuqin_video_cc_hardware_mode(&v.ccIo, &v.cc, false);
    liuqin_video_cc_hardware_off(&v.ccIo, &v.cc);
}
void powerOffController(void *) {liuqin_video_cc_controller_off(&v.ccIo, &v.cc);}

int fileRead(void *context, uint64_t offset, void *to, size_t length) {return sheng_fw_read(context, offset, to, length);}
// iris_load_fw_to_memory (qcom_mdt_load: metadata, memory setup, segments) and iris_fw_load (authentication, content protection)
int loadFirmwareImage()
{
    if (native_gpu_addon_stage < 1) return -EAGAIN;
    void *file = nullptr;
    uint64_t size = 0;
    int rc = sheng_fw_open(kFirmware, &file, &size);
    if (rc) return -rc;
    QcomMdtImage *image = IOMallocType(QcomMdtImage);
    IOBufferMemoryDescriptor *meta = nullptr;
    Window region = {};
    rc = qcom_mdt_parse(image, size, fileRead, file) ? -EINVAL : 0;
    if (!rc && qcom_mdt_span(image) > kCarveoutSize) rc = -EINVAL;
    uint64_t bytes = rc ? 0 : qcom_mdt_metadata_size(image);
    if (!rc) {
        meta = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task, (IOOptionBits)kIODirectionInOut |
            (IOOptionBits)kIOMemoryPhysicallyContiguous, bytes, 0xfffffffffffff000ull);
        if (!meta || meta->prepare() != kIOReturnSuccess) rc = -ENOMEM;
    }
    if (!rc) {
        uint8_t *va = static_cast<uint8_t *>(meta->getBytesNoCopy());
        if (qcom_mdt_metadata(image, fileRead, file, va, bytes)) rc = -EIO;
        else cleanToPoc(va, bytes);
    }
    if (!rc && !scmOk(scm(QCOM_SCM_SVC_PIL, QCOM_SCM_PAS_INIT_IMAGE, 2, QCOM_IRIS_PAS_ID,
                          meta->getPhysicalSegment(0, nullptr, kIOMemoryMapperNone), 0, 0, 1)))
        rc = -EIO;
    if (!rc && image->relocatable &&
        !scmOk(scm(QCOM_SCM_SVC_PIL, QCOM_SCM_PAS_MEM_SETUP, 3, QCOM_IRIS_PAS_ID, kCarveout, qcom_mdt_span(image), 0)))
        rc = -EIO;
    bool initialized = !rc;
    if (!rc && !mapWindow(region, kCarveout, kCarveoutSize, kIOMapWriteCombineCache)) rc = -ENOMEM;
    constexpr size_t kChunk = 256 * 1024;
    uint8_t *bounce = rc ? nullptr : static_cast<uint8_t *>(IOMallocData(kChunk));
    if (!rc && !bounce) rc = -ENOMEM;
    for (unsigned i = 0; !rc && i < image->count; ++i) {
        const QcomMdtSegment &s = image->segment[i];
        uint64_t at = 0;
        if (!s.load) continue;
        if (qcom_mdt_place(image, i, kCarveout, kCarveoutSize, &at)) {rc = -EINVAL; break;}
        uint8_t *to = const_cast<uint8_t *>(region.va) + at;
        for (uint64_t done = 0; !rc && done < s.file_size;) {
            const size_t n = s.file_size - done < kChunk ? (size_t)(s.file_size - done) : kChunk;
            if (sheng_fw_read(file, s.file_offset + done, bounce, n)) {rc = -EIO; break;}
            memcpy(to + done, bounce, n);
            done += n;
        }
        if (!rc && s.memory_size > s.file_size) bzero(to + s.file_size, (size_t)(s.memory_size - s.file_size));
    }
    barrier();
    if (bounce) IOFreeData(bounce, kChunk);
    unmap(region);
    if (!rc && !scmOk(scm(QCOM_SCM_SVC_PIL, QCOM_SCM_PAS_AUTH_AND_RESET, 1, QCOM_IRIS_PAS_ID, 0, 0, 0))) rc = -EIO;
    // tz_cp_config_vpu3
    if (!rc && !scmOk(scm(kSvcMp, kMpVideoVar, 4, 0, 0x25800000, 0x01000000, 0x24800000))) {
        scm(QCOM_SCM_SVC_PIL, QCOM_SCM_PAS_SHUTDOWN, 1, QCOM_IRIS_PAS_ID, 0, 0, 0);
        rc = -EIO;
    } else if (rc && initialized) {
        scm(QCOM_SCM_SVC_PIL, QCOM_SCM_PAS_SHUTDOWN, 1, QCOM_IRIS_PAS_ID, 0, 0, 0);
    }
    if (meta) {meta->complete(); meta->release();}
    IOFreeType(image, QcomMdtImage);
    sheng_fw_close(file);
    return rc;
}
// With the lock held throughout, as iris_core_init holds core->lock: no session sees an initializing core half loaded.
int loadFirmware(void *)
{
    native_liuqin_pas_lock();   // the sound's and the GPU's images go the same way
    const int rc = loadFirmwareImage();
    native_liuqin_pas_unlock();
    native_video_stats[10] = rc;
    return rc;
}
void unloadFirmware(void *) {scm(QCOM_SCM_SVC_PIL, QCOM_SCM_PAS_SHUTDOWN, 1, QCOM_IRIS_PAS_ID, 0, 0, 0);}
int setRemoteState(void *, bool resume) {return scmOk(scm(kSvcBoot, kBootSetRemoteState, 2, resume ? 1 : 0, 0, 0, 0)) ? 0 : -EIO;}

// The line's disable depth, as enable_irq / disable_irq count it: masked while it is above zero.
void irqDepth(int change)
{
    const IOInterruptState state = IOSimpleLockLockDisableInterrupt(v.irqLock);
    const unsigned before = v.irqDepth;
    v.irqDepth = change > 0 ? before + 1 : before ? before - 1 : 0;
    if (!before && v.irqDepth) armcpu_spi_mask(kIntid, true);
    else if (before && !v.irqDepth) armcpu_spi_mask(kIntid, false);
    IOSimpleLockUnlockEnableInterrupt(v.irqLock, state);
}
void enableIrq(void *) {irqDepth(-1);}
void disableIrq(void *) {irqDepth(1);}
// iris_hfi_isr: disable_irq_nosync, then the thread
void primary(void *)
{
    irqDepth(1);
    native_video_stats[3] = native_video_stats[3] + 1;
    __atomic_store_n(&v.irqPending, 1u, __ATOMIC_RELEASE);
    thread_wakeup((event_t)&v.irqPending);
}
bool waitInit(void *, unsigned ms)
{
    uint64_t deadline;
    clock_interval_to_deadline(ms, kMillisecondScale, &deadline);
    while (!v.initSignalled && mach_absolute_time() < deadline) IOLockSleepDeadline(v.lock, &v.initSignalled, deadline, THREAD_UNINT);
    const bool signalled = v.initSignalled;
    v.initSignalled = false;
    return signalled;
}
void signalInit(void *) {v.initSignalled = true; IOLockWakeup(v.lock, &v.initSignalled, false);}
void scheduleWork(uint64_t *slot, unsigned ms)
{
    *slot = nowMs() + ms;
    if (!*slot) *slot = 1;
    __atomic_store_n(&v.workPending, 1u, __ATOMIC_RELEASE);
    thread_wakeup((event_t)&v.workPending);
}
void scheduleRecovery(void *, unsigned ms) {scheduleWork(&v.recoveryAt, ms);}
void scheduleSuspend(void *, unsigned ms) {scheduleWork(&v.suspendAt, ms);}
uint64_t nowOp(void *) {return nowMs();}
/* The newest messages of the firmware and the driver, for kern.hwvideo_diag; all under v.lock. */
constexpr unsigned TalkLines = 96;
char talk[TalkLines][120];
uint32_t talkLines;
/* The faults of both translations in one line, before anything longer: a bus error can stop the chip a moment after its message. */
void noteFaults()
{
    char line[112];
    const size_t one = ((size_t)v.domain.pages + v.domain.bank) << 12, two = ((size_t)v.secure.domain.pages + v.secure.domain.bank) << 12;
    const bool both = v.secure.step >= SecureProgrammed;
    snprintf(line, sizeof line, "iris: faults %x %x%08x %x secure %d %x %x%08x %x", rd(v.smmu, one + 0x58), rd(v.smmu, one + 0x64),
             rd(v.smmu, one + 0x60), rd(v.smmu, one + 0x68), v.secure.step, both ? rd(v.smmu, two + 0x58) : 0,
             both ? rd(v.smmu, two + 0x64) : 0, both ? rd(v.smmu, two + 0x60) : 0, both ? rd(v.smmu, two + 0x68) : 0);
    IOLog("[video] %s\n", line);
    if (&boot_log_step) boot_log_step(line);
}
void logText(void *, const char *text)
{
    if (!strncmp(text, "video-firmware", 14) || !strncmp(text, "vfw", 3)) strlcpy(native_video_text, text, sizeof native_video_text);
    else {
        const uint32_t n = native_video_fw_lines;
        strlcpy(native_video_fw_text[n & 3], text, sizeof native_video_fw_text[0]);
        native_video_fw_lines = n + 1;
        if (!strncmp(text, "<VFW_E", 6) && !strnstr(text, "ParseC2SysPacket", 120)) {   /* not its version and licence lines */
            const uint32_t e = native_video_fw_errors;
            strlcpy(native_video_fw_error[e < 2 ? e : 2 + (e & 3)], text, sizeof native_video_fw_error[0]);
            native_video_fw_errors = e + 1;
        }
        const bool own = !strncmp(text, "iris:", 5);   /* the driver's line, not one of the firmware's many */
        if (own || !(encoderBits & EncTalk)) IOLog("[video] %s\n", text);
        if (own && encoderBits && &boot_log_step) boot_log_step(text);
        strlcpy(talk[talkLines % TalkLines], text, sizeof talk[0]);
        talkLines = talkLines + 1;
        if (own && !strncmp(text, "iris: system error", 18)) noteFaults();
    }
}

/* What a stuck video processor looks like, written while it is: the registers it can be asked for without waiting on its own clocks, the
 * faults of its translation, then who said what last. */
struct Text {
    char *out; size_t capacity, at;
    void add(const char *format, ...) __attribute__((format(printf, 2, 3)))
    {
        if (at + 1 >= capacity) return;
        va_list arguments;
        va_start(arguments, format);
        const int n = vsnprintf(out + at, capacity - at, format, arguments);
        va_end(arguments);
        if (n > 0) at = at + (size_t)n < capacity ? at + (size_t)n : capacity - 1;
    }
};
size_t contextBank() {return ((size_t)v.domain.pages + v.domain.bank) << 12;}
void describe(Text &t)
{
    const struct qcom_iris_core &c = v.core;
    t.add("core state %d powered %d suspended %d usage %u skips %u error %x recoveries %u interrupts %d\n", (int)c.state, c.powered,
          c.suspended, c.usage, c.skips, c.last_error, c.recoveries, native_video_stats[3]);
    if (c.powered) {
        const uint32_t power = rd(v.vpu, 0xb0080);
        t.add("status %x init %x interrupt %x power %x cpu %x clock %x\n", rd(v.vpu, 0xa004c), rd(v.vpu, 0xa0048), rd(v.vpu, 0xb000c), power,
              rd(v.vpu, 0xc0010), rd(v.vpu, 0xb0088));
        /* the pipes' own registers answer only with the pipes on, which the firmware switches unless their power is held */
        if (power & 2 && encoderBits & EncPowerHeld) {
            t.add("pipes %x %x %x %x\n", rd(v.vpu, 0x70), rd(v.vpu, 0x74), rd(v.vpu, 0x78), rd(v.vpu, 0x7c));
            t.add("bus error valid %x log %x %x %x %x %x %x %x %x\n", rd(v.vpu, 0x11210), rd(v.vpu, 0x11220), rd(v.vpu, 0x11224), rd(v.vpu, 0x11228),
                  rd(v.vpu, 0x1122c), rd(v.vpu, 0x11230), rd(v.vpu, 0x11234), rd(v.vpu, 0x11238), rd(v.vpu, 0x1123c));
        }
    }
    const size_t cb = contextBank();
    t.add("translation bank %u control %x fault %x address %x%08x syndrome %x %x\n", v.domain.bank, rd(v.smmu, cb), rd(v.smmu, cb + 0x58),
          rd(v.smmu, cb + 0x64), rd(v.smmu, cb + 0x60), rd(v.smmu, cb + 0x68), rd(v.smmu, cb + 0x6c));
    t.add("secure memory step %d result %d taken %x", v.secure.step, v.secure.result, v.secure.taken);
    if (v.secure.step >= SecureProgrammed) {
        const size_t s = ((size_t)v.secure.domain.pages + v.secure.domain.bank) << 12;
        t.add("; bank %u control %x fault %x address %x%08x syndrome %x %x", v.secure.domain.bank, rd(v.smmu, s), rd(v.smmu, s + 0x58),
              rd(v.smmu, s + 0x64), rd(v.smmu, s + 0x60), rd(v.smmu, s + 0x68), rd(v.smmu, s + 0x6c));
    }
    t.add("\n");
    if (v.core.sfr) {
        char reason[120];
        const volatile char *from = reinterpret_cast<const volatile char *>(v.core.sfr + 1);
        unsigned n = 0;
        for (; n < sizeof reason - 1 && from[n]; ++n) reason[n] = from[n] >= ' ' && from[n] <= '~' ? from[n] : ' ';
        reason[n] = 0;
        if (n) t.add("reason: %s\n", reason);
    }
    for (size_t i = 0, runs = 0; v.mmu.ranges && i < v.mmu.count && runs < 48; ++runs) {   /* neighbours as one */
        const uint64_t first = v.mmu.ranges[i].iova;
        uint64_t end = first;
        for (; i < v.mmu.count && v.mmu.ranges[i].iova == end; ++i) end += v.mmu.ranges[i].bytes;
        t.add("mapped %llx to %llx\n", (unsigned long long)first, (unsigned long long)end);
    }
    const unsigned moves = sizeof c.moves / sizeof c.moves[0], trail = sizeof c.trail / sizeof c.trail[0];
    for (unsigned i = c.trail_at > trail ? c.trail_at - trail : 0; i < c.trail_at; ++i)
        t.add("%s %x %08x %x\n", c.trail[i % trail].received ? "from" : "to  ", c.trail[i % trail].session_id, c.trail[i % trail].type, c.trail[i % trail].flags);
    for (unsigned i = c.moves_at > moves ? c.moves_at - moves : 0; i < c.moves_at; ++i) {
        const auto &m = c.moves[i % moves];
        t.add("%s buffer type %u index %u at %x size %x data %x flags %x\n", m.received ? "back" : "give", m.type, m.index, m.address, m.size, m.data_size, m.flags);
    }
    for (uint32_t i = talkLines > TalkLines ? talkLines - TalkLines : 0; i < talkLines; ++i) {
        const char *line = talk[i % TalkLines];
        const size_t n = strnlen(line, sizeof talk[0]);
        t.add("says %s%s", line, n && line[n - 1] == '\n' ? "" : "\n");
    }
}
/* The state just before a stuck processor was reset, kept for kern.hwvideo_diag. */
constexpr size_t kStuckText = 14000;
char *stuckText;
void stuck(void *)
{
    if (!stuckText) stuckText = static_cast<char *>(IOMallocData(kStuckText));
    if (!stuckText) return;
    Text t = {stuckText, kStuckText, 0};
    stuckText[0] = 0;
    describe(t);
}
const struct qcom_iris_core_ops kOps = {nullptr, powerOnController, powerOnHardware, setHwmode, powerOffHardware, powerOffController,
    loadFirmware, unloadFirmware, setRemoteState, enableIrq, disableIrq, waitInit, signalInit, scheduleRecovery, scheduleSuspend, nowOp,
    logText, stuck};

void note()
{
    native_video_stats[5] = (int32_t)v.core.state;
    native_video_stats[6] = (int32_t)v.core.last_error;
    native_video_stats[7] = (int32_t)v.core.recoveries;
    native_video_stats[15] = (int32_t)v.mmu.last_status;
    native_video_stats[16] = (int32_t)(v.mmu.iova.allocated / 4096);
}

// iris_hfi_isr_handler
void irqThread(void *, wait_result_t)
{
    thread_set_thread_name(current_thread(), "liuqin-video-irq");
    for (;;) {
        assert_wait((event_t)&v.irqPending, THREAD_UNINT);
        if (__atomic_exchange_n(&v.irqPending, 0u, __ATOMIC_ACQ_REL)) clear_wait(current_thread(), THREAD_AWAKENED);
        else {thread_block(THREAD_CONTINUE_NULL); __atomic_store_n(&v.irqPending, 0u, __ATOMIC_RELEASE);}
        IOLockLock(v.lock);
        const bool enable = qcom_iris_core_thread(&v.core);
        native_video_stats[4] = native_video_stats[4] + 1;
        note();
        IOLockUnlock(v.lock);
        if (enable) irqDepth(-1);
    }
}
// the deferred work: autosuspend (pm_runtime) and the system error handler
void workThread(void *, wait_result_t)
{
    thread_set_thread_name(current_thread(), "liuqin-video-work");
    for (;;) {
        IOLockLock(v.lock);
        const uint64_t now = nowMs();
        if (v.recoveryAt && now >= v.recoveryAt) {
            v.recoveryAt = 0;
            qcom_iris_core_recover(&v.core);
        }
        if (v.suspendAt && nowMs() >= v.suspendAt) {
            v.suspendAt = 0;
            const bool was = v.core.suspended;
            qcom_iris_core_autosuspend(&v.core);
            if (!was && v.core.suspended) native_video_stats[8] = native_video_stats[8] + 1;
        }
        note();
        uint64_t next = UINT64_MAX;
        if (v.recoveryAt && v.recoveryAt < next) next = v.recoveryAt;
        if (v.suspendAt && v.suspendAt < next) next = v.suspendAt;
        IOLockUnlock(v.lock);
        if (next == UINT64_MAX) assert_wait((event_t)&v.workPending, THREAD_UNINT);
        else {
            const uint64_t t = nowMs();
            uint64_t deadline;
            clock_interval_to_deadline(next > t ? (uint32_t)(next - t) : 0, kMillisecondScale, &deadline);
            assert_wait_deadline((event_t)&v.workPending, THREAD_UNINT, deadline);
        }
        if (__atomic_exchange_n(&v.workPending, 0u, __ATOMIC_ACQ_REL)) clear_wait(current_thread(), THREAD_AWAKENED);
        else {thread_block(THREAD_CONTINUE_NULL); __atomic_store_n(&v.workPending, 0u, __ATOMIC_RELEASE);}
    }
}

// ---- memory for the VPU ----
void *hostAllocate(void *, size_t bytes) {return IOMallocData(bytes);}
void hostRelease(void *, void *memory, size_t bytes) {IOFreeData(memory, bytes);}

int mapPrepared(IOMemoryDescriptor *memory, uint64_t first, uint64_t end, uint32_t align, uint32_t *iova)
{
    size_t count = 0;
    for (uint64_t at = first; at < end;) {
        IOByteCount length = 0;
        const addr64_t pa = memory->getPhysicalSegment(at, &length, kIOMemoryMapperNone);
        if (!pa || (pa & 4095) || !length) return -EFAULT;
        if (pa + length > (UINT64_C(1) << v.mmu.arena.config.output_bits)) return -EFAULT;   /* past what the VPU's table reaches */
        at += length > end - at ? end - at : length;
        ++count;
    }
    struct qcom_iris_segment *segments = IONewData(struct qcom_iris_segment, count);
    if (!segments) return -ENOMEM;
    size_t n = 0;
    for (uint64_t at = first; at < end; ++n) {
        IOByteCount length = 0;
        const addr64_t pa = memory->getPhysicalSegment(at, &length, kIOMemoryMapperNone);
        const uint64_t take = length > end - at ? end - at : length;
        segments[n] = {pa, (take + 4095) & ~UINT64_C(4095)};
        at += take;
    }
    const int rc = qcom_iris_mmu_map(&v.mmu, segments, count, align, iova);
    IODeleteData(segments, struct qcom_iris_segment, count);
    return rc;
}
}  // namespace

namespace {
/* Hands memory of this system's to new owners. */
int assign(uint64_t region, uint64_t bytes, const struct liuqin_video_owner *to, unsigned count)
{
    IOBufferMemoryDescriptor *page = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task,
        (IOOptionBits)kIODirectionInOut | (IOOptionBits)kIOMemoryPhysicallyContiguous, 4096, 0xfffffffffffff000ull);
    if (!page) return -ENOMEM;
    int rc = -ENOMEM;
    if (page->prepare() == kIOReturnSuccess) {
        struct liuqin_video_assign call;
        rc = -EINVAL;
        if (liuqin_video_assign_fill(static_cast<uint8_t *>(page->getBytesNoCopy()), page->getPhysicalSegment(0, nullptr, kIOMemoryMapperNone),
                                     region, bytes, to, count, &call)) {
            cleanToPoc(page->getBytesNoCopy(), LIUQIN_VIDEO_ASSIGN_BYTES);
            rc = scmOk(scmCall(kSvcMp, LIUQIN_SCM_MP_ASSIGN, LIUQIN_SCM_ASSIGN_ARGINFO, call.a, call.b, call.c, call.more)) ? 0 : -EPERM;
        }
        page->complete();
    }
    page->release();
    return rc;
}
/* The encoder's domain, at the first encoder session: the second bank translates the region and nothing else, its tables and the region
 * change hands, and only then the stream is routed to it. What has been given away is never touched or given back, so a step that failed
 * is not tried again, and there is no encoder until the next start. With the lock held. */
int secureReady()
{
    auto &s = v.secure;
    if (s.step == SecureReady) return 0;
    if (s.step) return s.result;
    if (!s.memory) return s.result = -ENOMEM;
    const auto step = [&](int which) {
        s.step = which;
        char line[40];
        snprintf(line, sizeof line, "iris: secure memory %d", which);
        if (&boot_log_step) boot_log_step(line);
    };
    AppsSmmuLock guard;
    if (!guard.ready()) return -EBUSY;
    const uint32_t output = v.mmu.arena.config.output_bits, first = LIUQIN_VIDEO_SECURE_END - LIUQIN_VIDEO_SECURE_BYTES;
    const uint16_t sid = LIUQIN_VIDEO_SECURE_SID;
    const struct liuqin_video_smmu_io io = {nullptr, smmuRead, smmuWrite};
    step(SecurePick);
    if ((s.result = liuqin_video_smmu_pick(&io, &sid, 1, kSidMask, &s.domain))) return s.result;
    step(SecurePrepare);
    s.tables.limit = UINT64_C(1) << output;
    s.tables.provider = {&s.tables, TablePages::allocate, TablePages::find, TablePages::overlaps};
    const struct qcom_iris_mmu_memory memory = {nullptr, hostAllocate, hostRelease};
    const ArmSmmu4KLiveVisibility visibility = {nullptr, publishTable};
    if ((s.result = qcom_iris_mmu_prepare(&s.mmu, &memory, &s.tables.provider, &visibility, output))) return s.result;
    qcom_iris_iova_init(&s.mmu.iova, first, LIUQIN_VIDEO_SECURE_END);
    const ArmSmmu4KIo kit = {nullptr, (size_t)LIUQIN_VIDEO_SMMU_SIZE, kitRead32, kitRead64, kitWrite32, kitWrite64, kitBarrier};
    if ((s.result = qcom_iris_mmu_program(&s.mmu, &kit, s.domain.bank, s.domain.asid, kPollBudget))) return s.result;
    step(SecureProgrammed);
    const uint64_t region = s.memory->getPhysicalSegment(0, nullptr, kIOMemoryMapperNone);
    const struct qcom_iris_segment segment = {region, LIUQIN_VIDEO_SECURE_BYTES};
    uint32_t iova = 0;
    step(SecureMap);
    if ((s.result = qcom_iris_mmu_map(&s.mmu, &segment, 1, 4096, &iova))) return s.result;
    if (iova != first) return s.result = -EIO;
    step(SecureTables);
    const struct liuqin_video_owner share[2] = {{LiuqinVmHlos, LiuqinPermRead | LiuqinPermWrite}, {LiuqinVmNonPixel, LiuqinPermRead}};
    for (size_t i = 0; i < s.tables.count; ++i)
        if ((s.result = assign(s.tables.pages[i].physical, 4096, share, 2))) return s.result;
    step(SecureMemory);
    const struct liuqin_video_owner own = {LiuqinVmNonPixel, LiuqinPermRead | LiuqinPermWrite};
    if ((s.result = assign(region, LIUQIN_VIDEO_SECURE_BYTES, &own, 1))) return s.result;
    step(SecureRoute);
    if ((s.result = liuqin_video_smmu_route(&io, &s.domain))) return s.result;
    step(SecureReady);
    return 0;
}
/* The region is taken at the start, while one contiguous piece of its size is to be had, and stays this system's until an encoder runs. */
void secureReserve()
{
    IOBufferMemoryDescriptor *memory = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task,
        (IOOptionBits)kIODirectionInOut | (IOOptionBits)kIOMemoryPhysicallyContiguous, LIUQIN_VIDEO_SECURE_BYTES,
        ((UINT64_C(1) << v.mmu.arena.config.output_bits) - 1) & ~UINT64_C(4095));
    if (!memory) return;
    IOByteCount length = 0;
    if (memory->prepare() != kIOReturnSuccess) {memory->release(); return;}
    const addr64_t at = memory->getPhysicalSegment(0, &length, kIOMemoryMapperNone);
    if (!at || (at & 4095) || length < LIUQIN_VIDEO_SECURE_BYTES) {memory->complete(); memory->release(); return;}
    bzero(memory->getBytesNoCopy(), LIUQIN_VIDEO_SECURE_BYTES);
    cleanToPoc(memory->getBytesNoCopy(), LIUQIN_VIDEO_SECURE_BYTES);
    v.secure.memory = memory;
}
}  // namespace

bool QcomIrisDeviceReady(void) {return __atomic_load_n(&v.ready, __ATOMIC_ACQUIRE);}
IOLock *QcomIrisDeviceLock(void) {return v.lock;}
struct qcom_iris_core *QcomIrisDeviceCore(void) {return QcomIrisDeviceReady() ? &v.core : nullptr;}

int QcomIrisDeviceAllocate(uint64_t bytes, QcomIrisBuffer *b)
{
    *b = {};
    bytes = (bytes + 4095) & ~UINT64_C(4095);
    const uint64_t limit = UINT64_C(1) << v.mmu.arena.config.output_bits;
    /* A physical mask makes the kernel allocate the buffer as one contiguous run, which a 4K stream's buffers (50 to 130 MB each) do not
     * get. The VPU's table reaches at least 64 GiB of physical addresses on this chip, above all of its memory, so the buffer needs no
     * mask and may lie in scattered pages; a smaller reach keeps it. And pageable memory that prepare() wires: wiring waits for pages
     * and reclaims the file cache for them, where a wired allocation is refused at once when the free list is short. Both are what
     * UniXNU-sheng ran into on its tablet. */
    IOBufferMemoryDescriptor *memory = limit >= (UINT64_C(1) << 36)
        ? IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, (IOOptionBits)kIODirectionInOut | (IOOptionBits)kIOMemoryPageable, bytes, 4096)
        : IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task, (IOOptionBits)kIODirectionInOut, bytes, (limit - 1) & ~UINT64_C(4095));
    const auto refused = [&](int step, int result) {
        native_video_alloc[0] = native_video_alloc[0] + 1; native_video_alloc[1] = (int32_t)(bytes >> 12);
        native_video_alloc[2] = step; native_video_alloc[3] = result; native_video_alloc[4] = (int32_t)v.mmu.arena.config.output_bits;
    };
    if (!memory) {refused(1, 0); return -ENOMEM;}
    if (const IOReturn wired = memory->prepare(); wired != kIOReturnSuccess) {refused(2, (int)wired); memory->release(); return -ENOMEM;}
    bzero(memory->getBytesNoCopy(), (size_t)bytes);
    cleanToPoc(memory->getBytesNoCopy(), (size_t)bytes);
    uint32_t iova = 0;
    const int rc = mapPrepared(memory, 0, bytes, 4096, &iova);
    if (rc) {refused(3, rc); memory->complete(); memory->release(); return rc;}
    *b = {memory, iova, 0, bytes, memory->getBytesNoCopy(), nullptr};
    native_video_stats[17] = native_video_stats[17] + 1;
    return 0;
}

int QcomIrisDeviceMap(IOMemoryDescriptor *memory, uint64_t offset, uint64_t length, QcomIrisBuffer *b)
{
    *b = {};
    if (!memory || !length || offset + length > memory->getLength() || offset + length < offset) return -EINVAL;
    const uint64_t first = offset & ~UINT64_C(4095), end = (offset + length + 4095) & ~UINT64_C(4095);
    if (memory->prepare(kIODirectionInOut) != kIOReturnSuccess) return -ENOMEM;
    memory->retain();
    uint32_t iova = 0;
    const int rc = mapPrepared(memory, first, end > memory->getLength() ? memory->getLength() : end, 4096, &iova);
    if (rc) {memory->complete(kIODirectionInOut); memory->release(); return rc;}
    *b = {memory, iova, first, end - first, nullptr, nullptr};
    native_video_stats[17] = native_video_stats[17] + 1;
    return 0;
}

void QcomIrisDeviceRelease(QcomIrisBuffer *b)
{
    if (!b->memory) return;
    // A buffer whose translation could not be removed stays wired and referenced: the VPU may still reach it.
    if (qcom_iris_mmu_unmap(&v.mmu, b->iova, (b->bytes + 4095) & ~UINT64_C(4095))) {*b = {}; return;}
    b->memory->complete(kIODirectionInOut);
    b->memory->release();
    native_video_stats[17] = native_video_stats[17] - 1;
    *b = {};
}

int QcomIrisDeviceSend(const void *message, uint32_t size) {return qcom_iris_core_send(&v.core, message, size);}
bool QcomIrisDeviceWait(struct qcom_iris_session *s, unsigned ms)
{
    uint64_t deadline;
    clock_interval_to_deadline(ms, kMillisecondScale, &deadline);
    while (!s->responded && s->state != QcomIrisError && mach_absolute_time() < deadline)
        IOLockSleepDeadline(v.lock, s, deadline, THREAD_UNINT);
    return s->responded;
}
void QcomIrisDeviceSignal(struct qcom_iris_session *s) {IOLockWakeup(v.lock, s, false);}
int QcomIrisDeviceAllocateInternal(uint32_t type, uint32_t bytes, uint64_t *device_addr, void **handle)
{
    QcomIrisBuffer *b = IOMallocType(QcomIrisBuffer);
    int rc;
    if (type == QcomIrisBufArp) {
        rc = secureReady();
        const uint32_t iova = rc ? 0 : liuqin_video_secure_take(&v.secure.taken, bytes);
        if (!rc && !iova) rc = -ENOSPC;
        *b = {nullptr, iova, 0, bytes, nullptr, nullptr};
    } else rc = QcomIrisDeviceAllocate(bytes, b);
    if (rc) {IOFreeType(b, QcomIrisBuffer); return rc;}
    *device_addr = b->iova;
    *handle = b;
    return 0;
}
void QcomIrisDeviceReleaseInternal(void *handle)
{
    auto *b = static_cast<QcomIrisBuffer *>(handle);
    if (!b) return;
    if (b->memory || !liuqin_video_secure_give(&v.secure.taken, b->iova)) QcomIrisDeviceRelease(b);
    IOFreeType(b, QcomIrisBuffer);
}

namespace {
// iris_probe without the video devices: the registers, the domain, the queues, the interrupt and the threads; the core powers on
// at the first session (iris_core_init).
bool start()
{
    if (!mapWindow(v.vpu, kVpu, QCOM_IRIS_SIZE) || !mapWindow(v.gcc, LIUQIN_GCC_BASE, LIUQIN_GCC_SIZE) ||
        !mapWindow(v.videocc, LIUQIN_VIDEO_CC_BASE, LIUQIN_VIDEO_CC_SIZE) || !mapWindow(v.smmu, LIUQIN_VIDEO_SMMU_BASE, LIUQIN_VIDEO_SMMU_SIZE))
        {fail(StMapped, -ENOMEM); return false;}
    v.lock = IOLockAlloc();
    v.irqLock = IOSimpleLockAlloc();
    if (!v.lock || !v.irqLock) {fail(StMapped, -ENOMEM); return false;}
    v.vpuIo = {nullptr, vpuRead, vpuWrite, delayUs};
    v.ccIo = {nullptr, ccRead, ccWrite, delayUs};
    native_video_stats[0] = StMapped;

    // The domain: bank, ASID and slots picked, the empty table prepared, the bank programmed and enabled, then the streams routed.
    {
        AppsSmmuLock guard;
        if (!guard.ready()) {fail(StDomain, -EBUSY); return false;}
        const struct liuqin_video_smmu_io io = {nullptr, smmuRead, smmuWrite};
        int rc = liuqin_video_smmu_pick(&io, kSids, 2, kSidMask, &v.domain);
        if (rc) {fail(StDomain, rc); return false;}
        static const uint8_t oas[6] = {32, 36, 40, 42, 44, 48};
        const unsigned code = (v.domain.id2 >> 4) & 15, output = code < 6 ? oas[code] : 0;
        if (!output) {fail(StDomain, -ENOTSUP); return false;}
        v.tables.limit = UINT64_C(1) << output;
        v.tables.provider = {&v.tables, TablePages::allocate, TablePages::find, TablePages::overlaps};
        const struct qcom_iris_mmu_memory memory = {nullptr, hostAllocate, hostRelease};
        const ArmSmmu4KLiveVisibility visibility = {nullptr, publishTable};
        rc = qcom_iris_mmu_prepare(&v.mmu, &memory, &v.tables.provider, &visibility, output);
        const ArmSmmu4KIo kit = {nullptr, (size_t)LIUQIN_VIDEO_SMMU_SIZE, kitRead32, kitRead64, kitWrite32, kitWrite64, kitBarrier};
        if (!rc) rc = qcom_iris_mmu_program(&v.mmu, &kit, v.domain.bank, v.domain.asid, kPollBudget);
        if (!rc) rc = liuqin_video_smmu_route(&io, &v.domain);
        native_video_stats[2] = (int32_t)(v.domain.bank | v.domain.asid << 8 | output << 24);
        native_video_stats[15] = (int32_t)v.mmu.last_status;
        if (rc) {fail(StDomain, rc); return false;}
    }
    native_video_stats[0] = StDomain;

    // The UC region: the queue table and queues, then the SFR, in one region of the size the firmware is told (1 MiB aligned).
    const uint32_t region = qcom_iris_uc_region_size();
    {
        IOBufferMemoryDescriptor *memory = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task, (IOOptionBits)kIODirectionInOut,
            region, ((UINT64_C(1) << v.mmu.arena.config.output_bits) - 1) & ~UINT64_C(4095));
        if (!memory || memory->prepare() != kIOReturnSuccess) {if (memory) memory->release(); fail(StQueues, -ENOMEM); return false;}
        bzero(memory->getBytesNoCopy(), region);
        cleanToPoc(memory->getBytesNoCopy(), region);
        uint32_t iova = 0;
        const int rc = mapPrepared(memory, 0, region, 1u << 20, &iova);
        if (rc) {memory->complete(); memory->release(); fail(StQueues, rc); return false;}
        v.uc = {memory, iova, 0, region, memory->getBytesNoCopy(), nullptr};
    }
    secureReserve();
    uint8_t *base = static_cast<uint8_t *>(v.uc.cpu);
    const struct qcom_iris_queues queues = {base, v.uc.iova};
    qcom_iris_core_setup(&v.core, &kOps, &v.vpuIo, &queues, reinterpret_cast<volatile uint32_t *>(base + QCOM_IRIS_QUEUE_BYTES),
                         v.uc.iova + (uint32_t)QCOM_IRIS_QUEUE_BYTES, 4);
    {   /* log-video=1: the firmware writes its error, fatal and high messages to the debug queue ([video fw] rows). */
        uint32_t logging = 0;
        if (PE_parse_boot_argn("log-video", &logging, sizeof logging) && logging) v.core.debug_level = bootDebug = 1 | 2 | 8;
    }
    native_video_stats[0] = StQueues;

    // Requested disabled, as the line stays until the first power-on enables it.
    v.irqDepth = 1;
    if (!armcpu_spi_attach || !armcpu_spi_mask || armcpu_spi_attach(kIntid, false, primary, nullptr, nullptr, nullptr))
        {fail(StInterrupt, -EIO); return false;}
    armcpu_spi_mask(kIntid, true);
    native_video_stats[0] = StInterrupt;

    thread_t thread = nullptr;
    if (kernel_thread_start(irqThread, nullptr, &thread) != KERN_SUCCESS) {fail(StThreads, -ENOMEM); return false;}
    thread_deallocate(thread);
    if (kernel_thread_start(workThread, nullptr, &thread) != KERN_SUCCESS) {fail(StThreads, -ENOMEM); return false;}
    thread_deallocate(thread);
    __atomic_store_n(&v.ready, true, __ATOMIC_RELEASE);
    native_video_stats[0] = StReady;
    return true;
}
}  // namespace

/* set: the new bits, false where the driver has no encoder. They count from the next session on, and for the clock and the power from
 * the next time the VPU is switched on, a moment after its last session. */
extern "C" int liuqin_video_encoder(int set, int value)
{
    if (!&vt_host_encoder || !__atomic_load_n(&v.ready, __ATOMIC_ACQUIRE)) return set ? -1 : 0;
    if (!set) return encoderBits;
    if (value < 0 || value > EncAll || (value && !(value & EncOn))) return -1;
    IOLockLock(v.lock);
    encoderBits = value;
    vt_host_encoder = value & (EncOn | EncKeepBack);
    v.core.encoder_stage = value & EncOneStage ? 1 : 0;
    v.core.encoder_pipes = value & EncOnePipe ? 1 : 0;
    qcom_iris_core_debug(&v.core, value & EncTalk ? 1 | 2 | 4 | 8 | 16 : bootDebug);   /* errors, fatal, speed, high, medium */
    if (value) wr(v.smmu, contextBank() + 0x58, UINT32_MAX);   /* the faults before this do not count */
    IOLockUnlock(v.lock);
    return value;
}

/* kern.hwvideo_diag. Reading it takes what the firmware wrote meanwhile and changes nothing else. */
extern "C" size_t liuqin_video_diag(char *out, size_t capacity)
{
    Text t = {out, capacity, 0};
    if (!capacity) return 0;
    out[0] = 0;
    t.add("stage %d error %d encoder %d firmware %s\n", native_video_stats[0], native_video_stats[1], encoderBits, native_video_text);
    t.add("refused memory %d: %d pages step %d result %d; load %d clock %x\n", native_video_alloc[0], native_video_alloc[1], native_video_alloc[2],
          native_video_alloc[3], native_video_stats[10], native_video_stats[11]);
    if (iris_media_stats) {
        t.add("sessions");
        for (unsigned i = 0; i < 14; ++i) t.add(" %x", iris_media_stats[i]);
        t.add("\n");
    }
    if (&vt_host_trace_count && &vt_host_trace_lines) {
        const uint32_t n = vt_host_trace_count, lines = vt_host_trace_lines;
        for (uint32_t i = n > lines ? n - lines : 0; i < n; ++i) {
            const char *line = vt_host_trace[i % lines];
            const size_t length = strnlen(line, sizeof vt_host_trace[0]);
            t.add("host %.110s%s", line, length && line[length - 1] == '\n' ? "" : "\n");
        }
    }
    if (!__atomic_load_n(&v.ready, __ATOMIC_ACQUIRE)) return t.at + 1;
    IOLockLock(v.lock);
    qcom_iris_core_flush(&v.core);
    if (stuckText && stuckText[0]) t.add("==== before the last reset of a stuck processor\n%s", stuckText);
    t.add("==== now\n");
    describe(t);
    IOLockUnlock(v.lock);
    return t.at + 1;
}

extern "C" void qcom_iris_video_publish(void) __attribute__((weak_import));
extern "C" void liuqin_video_start(void)
{
    unsigned enabled = 1;   /* hw-video=0 leaves the VPU off and VideoToolbox its own codecs */
    PE_parse_boot_argn("hw-video", &enabled, sizeof enabled);
    if (!enabled) return;
    if (&vt_host_encoder) vt_host_encoder = 0;
    if (&vt_host_step && &boot_log_step) vt_host_step = boot_log_step;
    if (!start()) return;
    int encoder = EncOn;   /* hw-encoder=0 leaves it off from the start on; the values are kern.hwencoder's */
    PE_parse_boot_argn("hw-encoder", &encoder, sizeof encoder);
    (void)liuqin_video_encoder(1, encoder);
    if (qcom_iris_video_publish) qcom_iris_video_publish();
}
