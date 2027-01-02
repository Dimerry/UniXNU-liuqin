// SPDX-License-Identifier: BSD-2-Clause-Patent
// liuqin-rotated: automatic display rotation daemon for Xiaomi Pad 6 Pro (macOS 27.3).
// Reads live SLPI gravity orientation from kern.liuqin_slpi_orient / kern.liuqin_slpi_seq,
// rotates WindowServer's built-in display via MonitorPanel (MPDisplay -setOrientation:),
// and publishes the display angle in kern.liuqin_touch_rot. WindowServer itself rotates
// touch/pen positions for the displayUUID-associated digitizer; the sysctl is used for
// stylus tilt, camera preview orientation and other orientation-aware consumers.
#import <Foundation/Foundation.h>
#include <CoreGraphics/CoreGraphics.h>
#include <dispatch/dispatch.h>
#include <dlfcn.h>
#include <math.h>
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

static bool readSysctlString(const char *name, char *out, size_t cap) {
    if (!out || cap == 0) return false;
    size_t size = cap;
    if (sysctlbyname(name, out, &size, NULL, 0) != 0) return false;
    if (size >= cap) size = cap - 1;
    out[size] = 0;
    return true;
}

static bool writeSysctlString(const char *name, const char *value) {
    if (!value) value = "";
    return sysctlbyname(name, NULL, NULL, (void *)value, strlen(value) + 1) == 0;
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

static bool isRefreshRate(CGDisplayModeRef mode, double hz) {
    if (!mode) return false;
    const double d = CGDisplayModeGetRefreshRate(mode) - hz;
    return d > -1.0 && d < 1.0;
}

static double currentDisplayHz(CGDirectDisplayID d) {
    if (!d) return 0.0;
    CGDisplayModeRef m = CGDisplayCopyDisplayMode(d);
    double hz = m ? CGDisplayModeGetRefreshRate(m) : 0.0;
    if (m) CGDisplayModeRelease(m);
    if (hz <= 0.0) hz = (double)readSysctlInt("kern.liuqin_refresh_hz", 0);
    return hz;
}

// Switch the built-in display to `wantHz` (e.g. 60 or 120) while keeping the exact current
// logical/pixel resolution, matching System Settings -> Displays -> Refresh Rate.
static bool setDisplayRefreshRate(CGDirectDisplayID d, double wantHz) {
    if (!d || wantHz < 30.0 || wantHz > 240.0) return false;
    CGDisplayModeRef now = CGDisplayCopyDisplayMode(d);
    if (!now) return false;
    if (isRefreshRate(now, wantHz)) {
        CGDisplayModeRelease(now);
        return true;
    }
    const size_t w = CGDisplayModeGetWidth(now);
    const size_t h = CGDisplayModeGetHeight(now);
    const size_t pw = CGDisplayModeGetPixelWidth(now);
    const size_t ph = CGDisplayModeGetPixelHeight(now);
    CGDisplayModeRelease(now);

    const void *key = kCGDisplayShowDuplicateLowResolutionModes;
    const void *yes = kCFBooleanTrue;
    CFDictionaryRef opts = CFDictionaryCreate(NULL, &key, &yes, 1,
                                              &kCFTypeDictionaryKeyCallBacks,
                                              &kCFTypeDictionaryValueCallBacks);
    CFArrayRef modes = CGDisplayCopyAllDisplayModes(d, opts);
    if (opts) CFRelease(opts);
    if (!modes) return false;

    bool done = false;
    const CFIndex count = CFArrayGetCount(modes);
    for (CFIndex i = 0; i < count && !done; ++i) {
        CGDisplayModeRef m = (CGDisplayModeRef)CFArrayGetValueAtIndex(modes, i);
        if (!isRefreshRate(m, wantHz) ||
            CGDisplayModeGetWidth(m) != w || CGDisplayModeGetHeight(m) != h ||
            CGDisplayModeGetPixelWidth(m) != pw || CGDisplayModeGetPixelHeight(m) != ph) {
            continue;
        }
        CGDisplayConfigRef cfg = NULL;
        if (CGBeginDisplayConfiguration(&cfg) != kCGErrorSuccess) continue;
        if (CGConfigureDisplayWithDisplayMode(cfg, d, m, NULL) != kCGErrorSuccess) {
            CGCancelDisplayConfiguration(cfg);
            continue;
        }
        done = (CGCompleteDisplayConfiguration(cfg, kCGConfigurePermanently) == kCGErrorSuccess);
    }
    CFRelease(modes);
    return done;
}

static void formatAvailableRates(CGDirectDisplayID d, char *out, size_t cap) {
    out[0] = '\0';
    if (!d || cap < 4) return;
    CGDisplayModeRef now = CGDisplayCopyDisplayMode(d);
    if (!now) return;
    const size_t w = CGDisplayModeGetWidth(now), h = CGDisplayModeGetHeight(now);
    const size_t pw = CGDisplayModeGetPixelWidth(now), ph = CGDisplayModeGetPixelHeight(now);
    CGDisplayModeRelease(now);

    const void *key = kCGDisplayShowDuplicateLowResolutionModes;
    const void *yes = kCFBooleanTrue;
    CFDictionaryRef opts = CFDictionaryCreate(NULL, &key, &yes, 1,
                                              &kCFTypeDictionaryKeyCallBacks,
                                              &kCFTypeDictionaryValueCallBacks);
    CFArrayRef modes = CGDisplayCopyAllDisplayModes(d, opts);
    if (opts) CFRelease(opts);
    if (!modes) return;

    int seen[16];
    int nSeen = 0;
    const CFIndex count = CFArrayGetCount(modes);
    for (CFIndex i = 0; i < count && nSeen < 16; ++i) {
        CGDisplayModeRef m = (CGDisplayModeRef)CFArrayGetValueAtIndex(modes, i);
        if (CGDisplayModeGetWidth(m) != w || CGDisplayModeGetHeight(m) != h ||
            CGDisplayModeGetPixelWidth(m) != pw || CGDisplayModeGetPixelHeight(m) != ph) {
            continue;
        }
        int hz = (int)(CGDisplayModeGetRefreshRate(m) + 0.5);
        if (hz <= 0) continue;
        bool dup = false;
        for (int j = 0; j < nSeen; ++j) if (seen[j] == hz) { dup = true; break; }
        if (!dup) seen[nSeen++] = hz;
    }
    CFRelease(modes);

    size_t pos = 0;
    for (int i = 0; i < nSeen && pos + 8 < cap; ++i) {
        int n = snprintf(out + pos, cap - pos, "%s%d", i ? "," : "", seen[i]);
        if (n > 0) pos += (size_t)n;
    }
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

// All rotation settings live in the canonical org.liuqin.rotated domain used by MiPadTools
// (profile.json5 controls) and Liuqin Camera's rotation lock. Older builds wrote the
// standardUserDefaults domain "liuqin-rotated"; read that only as a migration fallback.
#define ROT_DOMAIN CFSTR("org.liuqin.rotated")
#define ROT_LEGACY_DOMAIN CFSTR("liuqin-rotated")

static bool readDomainBool(CFStringRef domain, CFStringRef key, bool *found) {
    CFPreferencesAppSynchronize(domain);
    CFPropertyListRef value = CFPreferencesCopyAppValue(key, domain);
    if (!value) return false;
    bool result = false;
    if (CFGetTypeID(value) == CFBooleanGetTypeID()) {
        result = CFBooleanGetValue((CFBooleanRef)value) ? true : false;
    } else if (CFGetTypeID(value) == CFNumberGetTypeID()) {
        int n = 0;
        if (CFNumberGetValue((CFNumberRef)value, kCFNumberIntType, &n)) result = n != 0;
    } else {
        CFRelease(value);
        return false;
    }
    CFRelease(value);
    *found = true;
    return result;
}

static bool prefBool(CFStringRef key, bool fallback) {
    bool found = false;
    const bool value = readDomainBool(ROT_DOMAIN, key, &found);
    if (found) return value;
    found = false;
    const bool legacy = readDomainBool(ROT_LEGACY_DOMAIN, key, &found);
    if (found) {
        CFPreferencesSetAppValue(key, legacy ? kCFBooleanTrue : kCFBooleanFalse, ROT_DOMAIN);
        CFPreferencesAppSynchronize(ROT_DOMAIN);
        return legacy;
    }
    return fallback;
}

static void prefSetBool(CFStringRef key, bool value) {
    CFPreferencesSetAppValue(key, value ? kCFBooleanTrue : kCFBooleanFalse, ROT_DOMAIN);
    CFPreferencesAppSynchronize(ROT_DOMAIN);
}

static void prefSetString(CFStringRef key, NSString *value) {
    if (value && value.length > 0) CFPreferencesSetAppValue(key, (__bridge CFPropertyListRef)value, ROT_DOMAIN);
    else CFPreferencesSetAppValue(key, NULL, ROT_DOMAIN);
    CFPreferencesAppSynchronize(ROT_DOMAIN);
}

static NSString *prefString(CFStringRef key) {
    CFPreferencesAppSynchronize(ROT_DOMAIN);
    CFPropertyListRef value = CFPreferencesCopyAppValue(key, ROT_DOMAIN);
    if (!value) {
        CFPreferencesAppSynchronize(ROT_LEGACY_DOMAIN);
        value = CFPreferencesCopyAppValue(key, ROT_LEGACY_DOMAIN);
        if (value && CFGetTypeID(value) == CFStringGetTypeID()) {
            CFPreferencesSetAppValue(key, value, ROT_DOMAIN);
            CFPreferencesAppSynchronize(ROT_DOMAIN);
        }
    }
    if (!value) return nil;
    NSString *result = (CFGetTypeID(value) == CFStringGetTypeID()) ? [(__bridge NSString *)value copy] : nil;
    CFRelease(value);
    return result;
}

// Map kernel degrees (0/90/180/270) through optional user preference "Map" (e.g. "0,90,180,270" or "0,270,180,90")
static int mapDegrees(int rawDeg) {
    int idx = rawDeg == 0 ? 0 : rawDeg == 90 ? 1 : rawDeg == 180 ? 2 : rawDeg == 270 ? 3 : -1;
    if (idx < 0) return -1;
    int table[4] = {0, 90, 180, 270};
    NSString *pref = prefString(CFSTR("Map"));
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
    return prefBool(CFSTR("Locked"), false);
}

static bool isAutoBrightnessEnabled(void) {
    return !prefBool(CFSTR("AutoBrightnessOff"), false);
}

static int normalizeRefreshHz(int hz) {
    if (hz == 60 || hz == 120 || hz == 144) return hz;
    if (hz > 0 && hz < 90) return 60;
    if (hz >= 132) return 144;
    if (hz >= 90) return 120;
    return 120;
}

static int prefInt(CFStringRef key, int fallback, bool *foundOut) {
    if (foundOut) *foundOut = false;
    CFPreferencesAppSynchronize(ROT_DOMAIN);
    CFPropertyListRef value = CFPreferencesCopyAppValue(key, ROT_DOMAIN);
    if (!value) {
        CFPreferencesAppSynchronize(ROT_LEGACY_DOMAIN);
        value = CFPreferencesCopyAppValue(key, ROT_LEGACY_DOMAIN);
    }
    if (!value) return fallback;
    int result = fallback;
    bool found = false;
    if (CFGetTypeID(value) == CFNumberGetTypeID()) {
        long long n = 0;
        if (CFNumberGetValue((CFNumberRef)value, kCFNumberLongLongType, &n)) {
            result = (int)n;
            found = true;
        }
    } else if (CFGetTypeID(value) == CFStringGetTypeID()) {
        result = [(__bridge NSString *)value intValue];
        found = true;
    }
    CFRelease(value);
    if (foundOut) *foundOut = found;
    return found ? result : fallback;
}

static void prefSetInt(CFStringRef key, int value) {
    CFNumberRef n = CFNumberCreate(NULL, kCFNumberIntType, &value);
    if (!n) return;
    CFPreferencesSetAppValue(key, n, ROT_DOMAIN);
    CFRelease(n);
    CFPreferencesAppSynchronize(ROT_DOMAIN);
}

static int preferredRefreshHz(void) {
    bool found = false;
    int hz = prefInt(CFSTR("RefreshHz"), 0, &found);
    if (found && (hz == 60 || hz == 120 || hz == 144)) return hz;
    // Legacy bool preference: on => 60 Hz, off => 120 Hz.
    bool legacyFound = false;
    bool legacy60 = readDomainBool(ROT_DOMAIN, CFSTR("Refresh60Hz"), &legacyFound);
    if (!legacyFound) legacy60 = readDomainBool(ROT_LEGACY_DOMAIN, CFSTR("Refresh60Hz"), &legacyFound);
    if (legacyFound) return legacy60 ? 60 : 120;
    return 120;
}

static void setPreferredRefreshHz(int hz) {
    hz = normalizeRefreshHz(hz);
    prefSetInt(CFSTR("RefreshHz"), hz);
    prefSetBool(CFSTR("Refresh60Hz"), hz == 60);
}

static bool hasBootArg(const char *wanted) {
    char args[2048] = {};
    size_t n = sizeof args - 1;
    if (sysctlbyname("kern.bootargs", args, &n, NULL, 0) != 0) return false;
    const size_t len = strlen(wanted);
    for (const char *p = args; *p;) {
        while (*p == ' ') ++p;
        const char *end = p;
        while (*end && *end != ' ') ++end;
        if ((size_t)(end - p) == len && !strncmp(p, wanted, len)) return true;
        p = end;
    }
    return false;
}

static bool isDisabledByBootArg(void) {
    return hasBootArg("liuqin-rotate=0");
}

static void syncAlsCalibrationFromKernel(void) {
    char current[192] = {};
    if (!readSysctlString("kern.liuqin_als_cal", current, sizeof current)) return;
    if (!current[0]) return;
    NSString *kernel = [NSString stringWithUTF8String:current];
    if (!kernel || kernel.length == 0) return;
    NSString *saved = prefString(CFSTR("AutoBrightnessCalibration"));
    if (saved && [saved isEqualToString:kernel]) return;
    prefSetString(CFSTR("AutoBrightnessCalibration"), kernel);
    note("saved auto-brightness calibration: %s", kernel.UTF8String);
}

static void syncAutoBrightness(int *lastApplied) {
    if (hasBootArg("als-auto=0")) {
        *lastApplied = 0;
        return;
    }
    const int want = isAutoBrightnessEnabled() ? 1 : 0;
    if (*lastApplied == want) {
        if (want == 1) syncAlsCalibrationFromKernel();
        return;
    }
    if (!writeSysctlInt("kern.liuqin_als_auto", want)) return;
    *lastApplied = want;
    if (want == 0) {
        prefSetString(CFSTR("AutoBrightnessCalibration"), nil);
        writeSysctlString("kern.liuqin_als_cal", "");
        note("auto-brightness -> 0 (calibration reset)");
    } else {
        NSString *saved = prefString(CFSTR("AutoBrightnessCalibration"));
        writeSysctlString("kern.liuqin_als_cal", saved ? saved.UTF8String : "");
        note("auto-brightness -> 1");
    }
}

static bool displaySupportsRefreshRate(CGDirectDisplayID d, int hz) {
    if (!d || hz <= 0) return false;
    CGDisplayModeRef now = CGDisplayCopyDisplayMode(d);
    if (!now) return false;
    const size_t w = CGDisplayModeGetWidth(now), h = CGDisplayModeGetHeight(now);
    const size_t pw = CGDisplayModeGetPixelWidth(now), ph = CGDisplayModeGetPixelHeight(now);
    CGDisplayModeRelease(now);

    const void *key = kCGDisplayShowDuplicateLowResolutionModes;
    const void *yes = kCFBooleanTrue;
    CFDictionaryRef opts = CFDictionaryCreate(NULL, &key, &yes, 1,
                                              &kCFTypeDictionaryKeyCallBacks,
                                              &kCFTypeDictionaryValueCallBacks);
    CFArrayRef modes = CGDisplayCopyAllDisplayModes(d, opts);
    if (opts) CFRelease(opts);
    if (!modes) return false;
    bool ok = false;
    const CFIndex count = CFArrayGetCount(modes);
    for (CFIndex i = 0; i < count && !ok; ++i) {
        CGDisplayModeRef m = (CGDisplayModeRef)CFArrayGetValueAtIndex(modes, i);
        ok = CGDisplayModeGetWidth(m) == w && CGDisplayModeGetHeight(m) == h &&
             CGDisplayModeGetPixelWidth(m) == pw && CGDisplayModeGetPixelHeight(m) == ph &&
             isRefreshRate(m, (double)hz);
    }
    CFRelease(modes);
    return ok;
}

// Bidirectional sync between MiPadTools's refresh-rate preference and System Settings -> Displays -> Refresh Rate.
// Preference: RefreshHz = 60/120/144 (legacy Refresh60Hz bool still accepted).
// - On MiPadTools notify / startup / wake: apply the preference.
// - While awake with no pref change: if the user switched rates directly in System Settings,
//   mirror that choice back into the preference instead of fighting it.
static void syncRefreshRate(CGDirectDisplayID d, bool fromNotify, bool justWoke,
                            int *lastPrefHz, int *lastObservedHz) {
    if (!d || CGDisplayIsAsleep(d)) return;
    int prefHz = normalizeRefreshHz(preferredRefreshHz());
    if (prefHz == 144 && !displaySupportsRefreshRate(d, 144)) prefHz = 120;
    const int curHz = (int)(currentDisplayHz(d) + 0.5);
    if (curHz <= 0) return;

    const int wantHz = prefHz;
    if (*lastPrefHz == -1 || fromNotify || prefHz != *lastPrefHz || justWoke) {
        *lastPrefHz = prefHz;
        if (abs(curHz - wantHz) >= 5) {
            if (setDisplayRefreshRate(d, (double)wantHz)) {
                const int nowHz = (int)(currentDisplayHz(d) + 0.5);
                *lastObservedHz = nowHz > 0 ? nowHz : wantHz;
                note("refresh rate -> %d Hz (pref=%d Hz, actual=%d Hz)", wantHz, prefHz, *lastObservedHz);
            } else if (wantHz == 144 && displaySupportsRefreshRate(d, 120) && setDisplayRefreshRate(d, 120.0)) {
                setPreferredRefreshHz(120);
                *lastPrefHz = 120;
                const int nowHz = (int)(currentDisplayHz(d) + 0.5);
                *lastObservedHz = nowHz > 0 ? nowHz : 120;
                note("refresh rate 144 Hz unavailable, fell back to 120 Hz");
            } else {
                *lastObservedHz = curHz;
                note("refresh rate switch to %d Hz failed (still %d Hz)", wantHz, curHz);
            }
        } else {
            *lastObservedHz = curHz;
        }
        return;
    }

    if (*lastObservedHz > 0 && abs(curHz - *lastObservedHz) >= 5) {
        const int newPrefHz = normalizeRefreshHz(curHz);
        *lastObservedHz = curHz;
        if (newPrefHz != prefHz) {
            setPreferredRefreshHz(newPrefHz);
            *lastPrefHz = newPrefHz;
            note("refresh rate changed externally to %d Hz (synced pref=%d Hz)", curHz, newPrefHz);
        }
    }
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
                int kernHz = readSysctlInt("kern.liuqin_refresh_hz", 0);
                double dispHz = currentDisplayHz(d);
                char avail[64];
                formatAvailableRates(d, avail, sizeof avail);
                printf("display=%#x disp_deg=%d slpi_deg=%d slpi_seq=%d touch_rot=%d kbd=%d mp_ready=%d locked=%d als_auto=%d hz=%.0f kern_hz=%d pref_hz=%d avail=[%s]\n",
                       d, dispDeg, slpiDeg, slpiSeq, touchRot, kbd, gMp.ready ? 1 : 0,
                       isLocked() ? 1 : 0, alsAuto, dispHz, kernHz, preferredRefreshHz(), avail);
                return 0;
            } else if (!strcmp(argv[i], "--hz") && i + 1 < argc) {
                gStderr = true;
                int hz = atoi(argv[++i]);
                if (hz != 60 && hz != 120 && hz != 144) {
                    fprintf(stderr, "invalid hz: %d (expected 60, 120, or 144)\n", hz);
                    return 2;
                }
                CGDirectDisplayID d = builtinDisplay();
                bool ok = setDisplayRefreshRate(d, (double)hz);
                if (ok) {
                    setPreferredRefreshHz(hz);
                    notify_post("org.liuqin.rotated.changed");
                }
                printf("set hz=%d ok=%d now=%.0f kern_hz=%d\n",
                       hz, ok ? 1 : 0, currentDisplayHz(d), readSysctlInt("kern.liuqin_refresh_hz", 0));
                return ok ? 0 : 1;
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
                if (okDisp) notify_post("org.liuqin.rotated.orientation");
                printf("set deg=%d display=%d touch_rot=%d now=%d\n", deg, okDisp ? 1 : 0, okTouch ? 1 : 0, currentDisplayDeg(d));
                return okDisp ? 0 : 1;
            }
        }

        const bool rotationDisabled = isDisabledByBootArg();
        if (rotationDisabled) note("rotation disabled by boot-arg liuqin-rotate=0");
        else note("started (mp_ready=%d)", gMp.ready ? 1 : 0);
        __block int pendingDeg = -1;
        __block uint64_t pendingSince = 0;
        __block uint64_t lastApply = 0;
        __block int lastShownDeg = -1;
        __block bool orientationResolved = false;
        __block int lastAlsAuto = -1;
        __block int lastPrefHz = -1;
        __block int lastObservedHz = 0;
        __block bool wasAsleep = false;

        int notifyTok = NOTIFY_TOKEN_INVALID;
        notify_register_dispatch("org.liuqin.rotated.changed", &notifyTok, dispatch_get_main_queue(), ^(int tok) {
            (void)tok;
            syncAutoBrightness(&lastAlsAuto);
            syncRefreshRate(builtinDisplay(), true, false, &lastPrefHz, &lastObservedHz);
        });

        dispatch_source_t timer = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, dispatch_get_main_queue());
        dispatch_source_set_timer(timer, dispatch_time(DISPATCH_TIME_NOW, 500 * NSEC_PER_MSEC),
                                  250 * NSEC_PER_MSEC, 50 * NSEC_PER_MSEC);
        dispatch_source_set_event_handler(timer, ^{
            bool locked = isLocked();
            syncAutoBrightness(&lastAlsAuto);

            CGDirectDisplayID d = builtinDisplay();
            if (!d || CGDisplayIsAsleep(d)) {
                wasAsleep = true;
                return;
            }
            const bool justWoke = wasAsleep;
            wasAsleep = false;
            syncRefreshRate(d, false, justWoke, &lastPrefHz, &lastObservedHz);

            int shown = currentDisplayDeg(d);
            if (validDeg(shown) && shown != readSysctlInt("kern.liuqin_touch_rot", -1)) {
                writeSysctlInt("kern.liuqin_touch_rot", shown);
            }
            if (validDeg(shown) && shown != lastShownDeg) {
                lastShownDeg = shown;
                notify_post("org.liuqin.rotated.orientation");
            }

            if (rotationDisabled || locked) {
                pendingDeg = -1;
                return;
            }

            int want = -1;
            if (readSysctlInt("kern.liuqin_kbd_attached", 0) != 0) {
                want = 0; // hold landscape while keyboard folio is docked
            } else {
                const int raw = readSysctlInt("kern.liuqin_slpi_orient", -1);
                if (raw == -2) {
                    /* Flat on a table: never rotate because of transient tilt. At boot the
                     * default flat orientation is untouched landscape (0 degrees); after the
                     * first resolved orientation, flat simply holds whatever is shown. */
                    if (!orientationResolved) {
                        want = 0;
                    } else {
                        pendingDeg = -1;
                        return;
                    }
                } else if (raw == -1) {
                    if (!orientationResolved) {
                        want = 0; // boot before the first stable sample: default landscape
                    } else {
                        pendingDeg = -1; // shake / no valid gravity vector: hold current orientation
                        return;
                    }
                } else {
                    want = mapDegrees(raw);
                }
            }

            if (!validDeg(want)) {
                pendingDeg = -1;
                return;
            }
            if (want == shown) {
                orientationResolved = true;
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
                orientationResolved = true;
                lastShownDeg = want;
                notify_post("org.liuqin.rotated.orientation");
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
