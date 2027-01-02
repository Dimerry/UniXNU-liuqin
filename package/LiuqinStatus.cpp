// SPDX-License-Identifier: BSD-2-Clause-Patent
// The tablet's own readings for a status display (MiPadTools in the menu bar, status/profile.json5), which macOS has no interface
// for on this board: an IOService without hardware of its own. Nothing here runs on a timer: a read of a property brings all of them
// up to date first, at most twice a second, so that it costs nothing while nobody looks.
//
// Properties:
//   cpu<i>-mhz, cpu<i>-max-mhz       the clock of cluster i (0 the four small cores, 1 the three middle ones, 2 the big one): the mean
//                                    since the read before, and the highest the governor uses (CpuFreqProbe.cpp)
//   cpu-temp-mc, gpu-temp-mc         the hottest sensor of the processor and of the GPU, in thousandths of a degree (ThermalProbe.cpp)
//   cpu-limit-pct                    how much of its highest clock the hottest cluster may use (HeatLimit.h), 100 while nothing is hot
//   gpu-mhz, gpu-max-mhz             the GPU's clock, the mean of the last two seconds, and its highest (PongAdrenoPlatform.cpp)
//   refresh-hz                       the rate macOS makes its pictures at: the one chosen, or the panel's own when that is slower
//                                    (patches/gopframebuffer/0005)
//   refresh-held                     why the panel is slower than the choice: 0 it is not, 1 for the pen, 2 it did not last (LiuqinPanelRate.cpp)
//   pending-next                     "fastboot" or "update" while the next restart goes there
// Settable by root and by the user at the screen:
//   request-next = "fastboot"        the next restart goes to fastboot: the reboot reason in the power chip (BootReset.c), the same cell
//                                    the USB log's command writes. Nothing restarts by it.
//   request-next = "update"          the next restart goes to the installer behind the start page, which looks for a new version: a mark in
//                                    the same memory (NextStart.h), which the start page takes away when it follows it
//   request-next = "none"            takes both back
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <libkern/OSKextLib.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSString.h>
#include <mach/kmod.h>
#include <mach/mach_time.h>
#include <pexpert/pexpert.h>
#include "LiuqinStatus.h"
#include "ThermalProbe.h"

extern kmod_info_t g_kernel_kmod_info;
extern "C" {
// CpuFreqProbe.cpp: per cluster the sum of MHz x ns since the governor started, the ns it covers, and the highest level in MHz
extern volatile uint64_t native_cpufreq_sum[3], native_cpufreq_sum_ns;
extern volatile uint32_t native_cpufreq_max[3];
// ThermalProbe.cpp: the hottest sensor of each group at the last sample; [0] is 2 once there was one
extern volatile int32_t native_thermal_now[THERMAL_GROUPS];
extern volatile uint32_t native_thermal_info[9];
extern volatile uint32_t native_heat_limit_pm[4];
void sheng_thermal_sample(void);
// PongAdrenoPlatform.cpp: [4] the GPU's level in MHz; [5] its mean over two seconds, [6] the highest level
extern volatile uint32_t native_liuqin_gpu_stats[8], native_gpu_dcvs[15];
unsigned native_legacy_refresh_hz(void);   // NativeLegacyDisplay.cpp
unsigned liuqin_panel_held(void) __attribute__((weak_import));   // LiuqinPanelRate.cpp
void sheng_battery_watch(void);   // ShengBattery.cpp: someone looks at the power figures
int boot_reset_next(int where, char *text, unsigned cap);   // BootReset.c
bool liuqin_pen_choose(uint32_t choices) __attribute__((weak_import));   // LiuqinPen.cpp: what the pen's side buttons do
extern volatile uint32_t native_pen_actions[4] __attribute__((weak_import));
void liuqin_status_static_init(void) __asm__("__GLOBAL__sub_I_LiuqinStatus.cpp");
void liuqin_status_probe(void);
}

class LiuqinStatus : public IOService {
    OSDeclareDefaultStructors(LiuqinStatus)
    IOLock *lock = nullptr;
    uint64_t last = 0, interval = 0, sums[3] = {}, sumNs = 0;

    void number(const char *key, int64_t value) {setProperty(key, static_cast<unsigned long long>(value), 32);}
    void update() {
        if (!lock) return;   // read while it is being attached, before begin()
        IOLockLock(lock);
        const uint64_t now = mach_absolute_time();
        if (last && now - last < interval) {IOLockUnlock(lock); return;}
        last = now;
        const uint64_t ns = __atomic_load_n(&native_cpufreq_sum_ns, __ATOMIC_ACQUIRE);
        for (unsigned d = 0; d < 3; ++d) {
            const uint64_t sum = __atomic_load_n(&native_cpufreq_sum[d], __ATOMIC_RELAXED);
            const uint32_t mhz = lq_mean_mhz(sums[d], sum, sumNs, ns);
            sums[d] = sum;
            char key[24];
            if (mhz) {snprintf(key, sizeof key, "cpu%u-mhz", d); number(key, mhz);}
            if (native_cpufreq_max[d]) {snprintf(key, sizeof key, "cpu%u-max-mhz", d); number(key, native_cpufreq_max[d]);}
        }
        sumNs = ns;
        sheng_thermal_sample();
        if (native_thermal_info[0] == 2) {
            int32_t cpu = THERMAL_NONE;
            for (unsigned g = THERMAL_GROUP_CPU_D0; g <= THERMAL_GROUP_CPUSS; ++g) {
                const int32_t mc = native_thermal_now[g];
                if (mc != THERMAL_NONE && (cpu == THERMAL_NONE || mc > cpu)) cpu = mc;
            }
            const int32_t gpu = native_thermal_now[THERMAL_GROUP_GPU];
            if (cpu != THERMAL_NONE) number("cpu-temp-mc", cpu);
            if (gpu != THERMAL_NONE) number("gpu-temp-mc", gpu);
            uint32_t limit = native_heat_limit_pm[0];
            for (unsigned d = 1; d < 3; ++d)
                if (native_heat_limit_pm[d] < limit) limit = native_heat_limit_pm[d];
            number("cpu-limit-pct", limit / 10);
        }
        const uint32_t gpu = native_gpu_dcvs[5] ? native_gpu_dcvs[5] : native_liuqin_gpu_stats[4];
        if (gpu) number("gpu-mhz", gpu);
        if (native_gpu_dcvs[6]) number("gpu-max-mhz", native_gpu_dcvs[6]);
        const uint32_t hz = native_legacy_refresh_hz();
        if (hz) number("refresh-hz", hz);
        if (&liuqin_panel_held) number("refresh-held", liuqin_panel_held());
        IOLockUnlock(lock);
        sheng_battery_watch();
    }

    static bool mayChange() {
        return IOUserClient::clientHasPrivilege(current_task(), kIOClientPrivilegeAdministrator) == kIOReturnSuccess ||
               IOUserClient::clientHasPrivilege(current_task(), "console") == kIOReturnSuccess;
    }

public:
    using IOService::copyProperty;
    bool begin() {
        lock = IOLockAlloc();
        if (!lock) return false;
        nanoseconds_to_absolutetime(500 * 1000 * 1000ull, &interval);
        if (&native_pen_actions) number("pen-buttons", native_pen_actions[0]);
        update();
        return true;
    }
    // The two ways a process reads: one property by its name, or all of them.
    OSObject *copyProperty(const char *key) const override {
        const_cast<LiuqinStatus *>(this)->update();
        return IOService::copyProperty(key);
    }
    bool serializeProperties(OSSerialize *s) const override {
        const_cast<LiuqinStatus *>(this)->update();
        return IOService::serializeProperties(s);
    }
    // Called in the calling process's thread.
    IOReturn setProperties(OSObject *properties) override {
        OSDictionary *dict = OSDynamicCast(OSDictionary, properties);
        if (const OSNumber *choices = dict && dict->getCount() == 1 ? OSDynamicCast(OSNumber, dict->getObject("pen-buttons")) : nullptr) {
            if (!mayChange()) return kIOReturnNotPrivileged;
            if (!&liuqin_pen_choose) return kIOReturnUnsupported;
            if (!liuqin_pen_choose(choices->unsigned32BitValue())) return kIOReturnBadArgument;
            number("pen-buttons", choices->unsigned32BitValue());
            return kIOReturnSuccess;
        }
        OSString *name = dict && dict->getCount() == 1 ? OSDynamicCast(OSString, dict->getObject("request-next")) : nullptr;
        const int target = name ? lq_restart_target(name->getCStringNoCopy()) : -1;
        if (target < 0) return kIOReturnBadArgument;
        if (!mayChange()) return kIOReturnNotPrivileged;
        char text[96];
        IOLockLock(lock);
        const int refused = boot_reset_next(target, text, sizeof text);
        if (!refused) {
            if (target) setProperty("pending-next", name);
            else removeProperty("pending-next");
        }
        IOLockUnlock(lock);
        IOLog("liuqin status: next restart: %s, %s, refused=%d\n", name->getCStringNoCopy(), text, refused);
        return refused ? kIOReturnIOError : kIOReturnSuccess;
    }
};
OSDefineMetaClassAndStructors(LiuqinStatus, IOService)

extern "C" void liuqin_status_probe(void) {
    static bool started;
    if (started) return;
    started = true;
    void *handle = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
    if (!handle) return;
    liuqin_status_static_init();   // this file's class: the build takes the initializer out of __mod_init_func
    if (OSMetaClass::postModLoad(handle)) return;
    LiuqinStatus *service = OSTypeAlloc(LiuqinStatus);
    if (!service || !service->init() || !service->attach(IOService::getPlatform())) {OSSafeReleaseNULL(service); return;}
    if (service->begin()) service->registerService();
}
