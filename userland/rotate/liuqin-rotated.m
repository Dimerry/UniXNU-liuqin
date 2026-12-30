// SPDX-License-Identifier: BSD-2-Clause-Patent
// liuqin-rotated: automatic display + touch/stylus rotation daemon for Xiaomi Pad 6 Pro (macOS 27.3).
// Reads live SLPI gravity orientation from kern.liuqin_slpi_orient / kern.liuqin_slpi_seq,
// rotates WindowServer's built-in display via MonitorPanel (MPDisplay -setOrientation:),
// and updates kern.liuqin_touch_rot so touch and stylus coordinates match all four orientations.
#import <Foundation/Foundation.h>
#include <CoreGraphics/CoreGraphics.h>
#include <dispatch/dispatch.h>
#include <dlfcn.h>
#include <notify.h>
#include <objc/message.h>
#include <objc/runtime.h>
#include <os/log.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysctl.h>
#include <time.h>

#define APP_ID "org.liuqin.rotated"

static os_log_t gLog;
static bool gStderr = false;

static void note(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void note(const char *fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    os_log(gLog, "%{public}s", buf);
    if (gStderr) fprintf(stderr, "liuqin-rotated: %s\n", buf);
}

static uint64_t nowMs(void) {
    return clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1000000ULL;
}

static bool validDeg(int d) {
    return d == 0 || d == 90 || d == 180 || d == 270;
}

static int readSysctlInt(const char *name, int fallback) {
    int v = fallback;
    size_t sz = sizeof v;
    if (sysctlbyname(name, &v, &sz, NULL, 0) != 0) return fallback;
    return v;
}

static bool writeSysctlInt(const char *name, int v) {
    return sysctlbyname(name, NULL, NULL, &v, sizeof v) == 0;
}

static CGDirectDisplayID builtinDisplay(void) {
    CGDirectDisplayID ids[8];
    uint32_t n = 0;
    if (CGGetOnlineDisplayList(8, ids, &n) != kCGErrorSuccess) return kCGNullDirectDisplay;
    for (uint32_t i = 0; i < n; ++i) {
        if (CGDisplayIsBuiltin(ids[i])) return ids[i];
    }
    return kCGNullDirectDisplay;
}

static int currentDisplayDeg(CGDirectDisplayID d) {
    if (!d) return -1;
    int deg = ((int)(CGDisplayRotation(d) + 0.5) % 360 + 360) % 360;
    return validDeg(deg) ? deg : -1;
}

// MonitorPanel.framework runtime bridge (same method verified in yzddmr6/onepluspad-2pro-macos)
static struct {
    bool ready;
    Class mgr, display;
    SEL shared, withID, can, get, set;
} gMp;

static void initMonitorPanel(void) {
    if (!dlopen("/System/Library/PrivateFrameworks/MonitorPanel.framework/MonitorPanel", RTLD_LAZY)) {
        note("MonitorPanel load failed: %s", dlerror());
        return;
    }
    gMp.mgr = objc_getClass("MPDisplayMgr");
    gMp.display = objc_getClass("MPDisplay");
    gMp.shared = sel_registerName("sharedMgr");
    gMp.withID = sel_registerName("displayWithID:");
    gMp.can = sel_registerName("canChangeOrientation");
    gMp.get = sel_registerName("orientation");
    gMp.set = sel_registerName("setOrientation:");
    if (!gMp.mgr || !gMp.display) {
        note("MonitorPanel missing MPDisplayMgr/MPDisplay");
        return;
    }
    gMp.ready = true;
}

static bool applyDisplayRotation(CGDirectDisplayID d, int deg) {
    if (!gMp.ready || !d || !validDeg(deg)) return false;
    id mgr = ((id (*)(Class, SEL))objc_msgSend)(gMp.mgr, gMp.shared);
    if (!mgr) return false;
    id disp = ((id (*)(id, SEL, int))objc_msgSend)(mgr, gMp.withID, (int)d);
    if (!disp) return false;
    BOOL can = ((BOOL (*)(id, SEL))objc_msgSend)(disp, gMp.can);
    if (!can) {
        note("MPDisplay canChangeOrientation=NO for display %#x", d);
        return false;
    }
    ((void (*)(id, SEL, int))objc_msgSend)(disp, gMp.set, deg);
    return true;
}

// Map kernel degrees (0/90/180/270) through optional user preference "Map" (e.g. "0,90,180,270" or "0,270,180,90")
static int mapDegrees(int rawDeg) {
    int idx = rawDeg == 0 ? 0 : rawDeg == 90 ? 1 : rawDeg == 180 ? 2 : rawDeg == 270 ? 3 : -1;
    if (idx < 0) return -1;
    int table[4] = {0, 90, 180, 270};
    NSString *pref = [NSUserDefaults.standardUserDefaults stringForKey:@"Map"];
    if (pref.length > 0) {
        NSArray<NSString *> *parts = [pref componentsSeparatedByString:@","];
        if (parts.count == 4) {
            int tmp[4];
            bool ok = true;
            for (int i = 0; i < 4; ++i) {
                tmp[i] = parts[i].intValue;
                if (!validDeg(tmp[i])) ok = false;
            }
            if (ok) memcpy(table, tmp, sizeof table);
        }
    }
    return table[idx];
}

static bool isLocked(void) {
    [NSUserDefaults.standardUserDefaults synchronize];
    return [NSUserDefaults.standardUserDefaults boolForKey:@"Locked"];
}

static bool isAutoBrightnessEnabled(void) {
    return ![NSUserDefaults.standardUserDefaults boolForKey:@"AutoBrightnessOff"];
}

static void syncAutoBrightness(int *lastApplied) {
    int want = isAutoBrightnessEnabled() ? 1 : 0;
    if (*lastApplied == want) return;
    if (writeSysctlInt("kern.liuqin_als_auto", want)) {
        *lastApplied = want;
        note("auto-brightness -> %d", want);
    }
}

static bool isDisabledByBootArg(void) {
    char args[2048] = {};
    size_t n = sizeof args - 1;
    if (sysctlbyname("kern.bootargs", args, &n, NULL, 0) != 0) return false;
    return strstr(args, "liuqin-rotate=0") != NULL;
}

int main(int argc, char **argv) {
    @autoreleasepool {
        gLog = os_log_create(APP_ID, "daemon");
        initMonitorPanel();

        for (int i = 1; i < argc; ++i) {
            if (!strcmp(argv[i], "--stderr")) {
                gStderr = true;
            } else if (!strcmp(argv[i], "--probe")) {
                gStderr = true;
                CGDirectDisplayID d = builtinDisplay();
                int dispDeg = currentDisplayDeg(d);
                int slpiDeg = readSysctlInt("kern.liuqin_slpi_orient", -1);
                int slpiSeq = readSysctlInt("kern.liuqin_slpi_seq", 0);
                int touchRot = readSysctlInt("kern.liuqin_touch_rot", -1);
                int kbd = readSysctlInt("kern.liuqin_kbd_attached", 0);
                int alsAuto = readSysctlInt("kern.liuqin_als_auto", -1);
                printf("display=%#x disp_deg=%d slpi_deg=%d slpi_seq=%d touch_rot=%d kbd=%d mp_ready=%d locked=%d als_auto=%d\n",
                       d, dispDeg, slpiDeg, slpiSeq, touchRot, kbd, gMp.ready ? 1 : 0, isLocked() ? 1 : 0, alsAuto);
                return 0;
            } else if (!strcmp(argv[i], "--set") && i + 1 < argc) {
                gStderr = true;
                int deg = atoi(argv[++i]);
                if (!validDeg(deg)) {
                    fprintf(stderr, "invalid degrees: %d (expected 0/90/180/270)\n", deg);
                    return 2;
                }
                CGDirectDisplayID d = builtinDisplay();
                bool okDisp = applyDisplayRotation(d, deg);
                bool okTouch = writeSysctlInt("kern.liuqin_touch_rot", deg);
                printf("set deg=%d display=%d touch_rot=%d now=%d\n", deg, okDisp ? 1 : 0, okTouch ? 1 : 0, currentDisplayDeg(d));
                return okDisp ? 0 : 1;
            }
        }

        if (isDisabledByBootArg()) {
            note("disabled by boot-arg liuqin-rotate=0");
            return 0;
        }

        note("started (mp_ready=%d)", gMp.ready ? 1 : 0);
        __block int pendingDeg = -1;
        __block uint64_t pendingSince = 0;
        __block uint64_t lastApply = 0;
        __block int lastAlsAuto = -1;

        int notifyTok = NOTIFY_TOKEN_INVALID;
        notify_register_dispatch("org.liuqin.rotated.changed", &notifyTok, dispatch_get_main_queue(), ^(int tok) {
            (void)tok;
            [NSUserDefaults.standardUserDefaults synchronize];
            syncAutoBrightness(&lastAlsAuto);
        });

        dispatch_source_t timer = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, dispatch_get_main_queue());
        dispatch_source_set_timer(timer, dispatch_time(DISPATCH_TIME_NOW, 500 * NSEC_PER_MSEC),
                                  250 * NSEC_PER_MSEC, 50 * NSEC_PER_MSEC);
        dispatch_source_set_event_handler(timer, ^{
            bool locked = isLocked();
            syncAutoBrightness(&lastAlsAuto);

            CGDirectDisplayID d = builtinDisplay();
            if (!d || CGDisplayIsAsleep(d)) return;

            int shown = currentDisplayDeg(d);
            if (validDeg(shown) && shown != readSysctlInt("kern.liuqin_touch_rot", -1)) {
                writeSysctlInt("kern.liuqin_touch_rot", shown);
            }

            if (locked) {
                pendingDeg = -1;
                return;
            }

            int want = -1;
            if (readSysctlInt("kern.liuqin_kbd_attached", 0) != 0) {
                want = 0; // hold landscape while keyboard folio is docked
            } else {
                int raw = readSysctlInt("kern.liuqin_slpi_orient", -1);
                want = mapDegrees(raw);
            }

            if (!validDeg(want)) {
                pendingDeg = -1;
                return;
            }
            if (want == shown) {
                pendingDeg = -1;
                return;
            }

            uint64_t now = nowMs();
            if (want != pendingDeg) {
                pendingDeg = want;
                pendingSince = now;
                return;
            }
            if (now - pendingSince < 600) return;          // 600 ms settle debounce
            if (lastApply && now - lastApply < 1000) return; // 1 s minimum interval

            if (applyDisplayRotation(d, want)) {
                writeSysctlInt("kern.liuqin_touch_rot", want);
                lastApply = now;
                pendingDeg = -1;
                note("rotated display + touch to %d degrees", want);
            }
        });
        dispatch_resume(timer);
        dispatch_main();
    }
    return 0;
}
