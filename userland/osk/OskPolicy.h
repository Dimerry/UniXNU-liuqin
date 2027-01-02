// SPDX-License-Identifier: BSD-2-Clause-Patent
// From yzddmr6/onepluspad-2pro-macos userland/osk (0.16.0, 99d7077).
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

static inline bool osk_streq(const char *a, const char *b) {
    return a && b && strcmp(a, b) == 0;
}

// USB HID Usage Tables 1.4: Generic Desktop Page (0x01), Keyboard (0x06); Keyboard Page (0x07), "a" (0x04).
#define OSK_HID_PAGE_GENERIC_DESKTOP 0x01u
#define OSK_HID_USAGE_GD_MOUSE 0x02u
#define OSK_HID_USAGE_GD_KEYBOARD 0x06u
#define OSK_HID_PAGE_KEYBOARD 0x07u
#define OSK_HID_PAGE_LED 0x08u
#define OSK_HID_USAGE_A 0x04u

// Whether a report descriptor (HID 1.11, 6.2.2) is that of a keyboard one types on: it has an input for the letter "a". A pen's
// button is sent as a key of a keyboard that has no other. A mouse whose buttons can send any key (Logitech's M585) has a whole
// keyboard beside its pointer, but not the lock lights of a real one.
static inline bool osk_types_letters(const uint8_t *d, size_t length) {
    uint32_t page = 0, first = 0, usage = 0;
    bool letter = false, letters = false, lights = false, mouse = false;
    for (size_t i = 0; i < length;) {
        const uint8_t item = d[i++];
        const size_t size = (item & 3u) == 3u ? 4u : item & 3u;
        if (size > length - i) return false;
        uint32_t value = 0;
        for (size_t k = 0; k < size; ++k) value |= (uint32_t)d[i + k] << 8 * k;
        i += size;
        switch (item & 0xfcu) {
            case 0x04: page = value; continue;
            case 0x08: usage = value; letter |= value == OSK_HID_USAGE_A; continue;
            case 0x18: first = value; continue;
            case 0x28: letter |= first <= OSK_HID_USAGE_A && value >= OSK_HID_USAGE_A; continue;
            case 0x80: letters |= letter && page == OSK_HID_PAGE_KEYBOARD; break;
            case 0x90: lights |= page == OSK_HID_PAGE_LED; break;
            case 0xa0: mouse |= page == OSK_HID_PAGE_GENERIC_DESKTOP && usage == OSK_HID_USAGE_GD_MOUSE; break;
            case 0xb0: case 0xc0: break;
            default: continue;
        }
        letter = false;   // a main item ends the local ones
        first = usage = 0;
    }
    return letters && (lights || !mouse);
}

// Classify an IOHIDDevice as an external physical keyboard. The keyboard of the tablet's own cover stays published while the
// cover is off (package/KeyboardCover.cpp) and does not say Built-In, so its class tells it apart; whether the cover is on is its
// property OSK_COVER_KEY instead. Software keyboards must not hide the on-screen keyboard, and composite non-keyboard HID devices
// (BLE styluses, mice, gamepads or consumer remotes, whose PrimaryUsage is not Generic Desktop / Keyboard) must not either just
// because they carry a secondary keyboard collection in DeviceUsagePairs.
#define OSK_COVER_CLASS "ShengKeyboardCover"
#define OSK_COVER_KEY "keyboard-cover-attached"
static inline bool osk_is_external_keyboard(bool builtIn,
                                            const char *ioClass,
                                            const char *transport,
                                            uint32_t primaryUsagePage,
                                            uint32_t primaryUsage,
                                            bool typesLetters) {
    if (builtIn || !typesLetters || osk_streq(ioClass, OSK_COVER_CLASS)) return false;
    if (primaryUsagePage != OSK_HID_PAGE_GENERIC_DESKTOP || primaryUsage != OSK_HID_USAGE_GD_KEYBOARD) return false;
    return !osk_streq(transport, "Virtual");
}

// Xiaomi's pens (package/LiuqinPenButtons.h): Bluetooth keyboards to macOS, for their two side buttons, whatever keys their report map has.
static inline bool osk_is_pen(uint32_t vendor, uint32_t product) {
    return (vendor == 0x1915u && (product == 0xeaeau || product == 0x4d81u)) || (vendor == 0x0022u && (product == 0x4d80u || product == 0x4d81u));
}

// The touch keyboard's HID device says by this property whether the keyboard can be seen on the lock screen.
#define OSK_TOUCH_ON_LOCK_KEY "UnixNUOnLockScreen"
// By the state of this notification the daemon tells it to be there. notify(3) keeps names of that beginning to the user's processes.
static inline void osk_lock_screen_name(char *out, size_t size, unsigned user) {
    snprintf(out, size, "user.uid.%u.org.unixnu.osk.lock-screen", user);
}

// The touch keyboard's application, as far as it has been heard of.
enum OskTouchKeyboard {
    OSK_TOUCH_ABSENT,    // the system starts it only when a text first has the focus, so the daemon does
    OSK_TOUCH_STARTING,
    OSK_TOUCH_THERE,     // its HID device is
    OSK_TOUCH_FAILED,    // until its device is there after all
};

static inline bool osk_starts_touch(enum OskTouchKeyboard *touch, bool wanted) {
    if (!wanted || *touch != OSK_TOUCH_ABSENT) return false;
    *touch = OSK_TOUCH_STARTING;
    return true;
}

// What failed on the lock screen may work on the desktop. DEVICE: its HID device is there.
static inline void osk_unlocked(enum OskTouchKeyboard *touch, bool device) {
    if (*touch == OSK_TOUCH_FAILED) *touch = device ? OSK_TOUCH_THERE : OSK_TOUCH_ABSENT;
}

typedef struct {
    bool switchControl;  // it draws a keyboard of its own
    bool keyboard;       // the cover's or an external one
    bool coverUnknown;   // the cover's service has not said yet whether it is on
    bool loginWindow;    // no user is logged in, so only the system's keyboard runs
    bool locked;
    enum OskTouchKeyboard touchKeyboard;
    bool touchOnLock;    // the touch keyboard can be seen on the lock screen
} OskFacts;

// On the desktop the menu-bar item still raises or hides the touch keyboard while a physical keyboard is present.
static inline bool osk_wants_touch_app(OskFacts now) {
    return !now.switchControl && !now.loginWindow && !now.locked;
}

enum OskState { OSK_LEAVE, OSK_ON, OSK_OFF };

typedef struct {
    enum OskState touch;   // TouchKeyboard.m as the user's input method
    bool lockScreen;       // it stands on the lock screen
    enum OskState system;  // the Accessibility Keyboard
} OskTarget;

static inline OskTarget osk_target(OskFacts now) {
    OskTarget target = {OSK_LEAVE, false, OSK_LEAVE};
    if (now.switchControl || (now.coverUnknown && !now.keyboard)) return target;
    if (now.keyboard) {
        target.touch = target.system = OSK_OFF;
    } else if (now.loginWindow) {
        target.system = OSK_ON;
    } else if (now.locked) {
        // A password can always be typed: the system's stays until ours is there.
        target.lockScreen = now.touchKeyboard == OSK_TOUCH_THERE && now.touchOnLock;
        target.touch = now.touchKeyboard == OSK_TOUCH_THERE ? OSK_LEAVE : OSK_ON;
        target.system = target.lockScreen ? OSK_OFF : OSK_ON;
    } else {
        target.touch = OSK_ON;
        // Not while ours is starting: the system's would stand on the desktop after every login.
        target.system = now.touchKeyboard == OSK_TOUCH_FAILED ? OSK_ON : OSK_OFF;
    }
    return target;
}

// Whether the system's keyboard has to be switched. ENABLED is the setting, RUNNING its process: the setting outlives a restart, the
// process does not (as in the source since 1.0.1). Where it is the only way to type it comes back whenever it is closed; otherwise it
// is closed once and is then the user's to open. LAST is what was wanted before.
static inline bool osk_switches(enum OskState *last, enum OskState wanted, bool enabled, bool running) {
    const bool changed = wanted != *last;
    *last = wanted;
    return wanted == OSK_ON ? !(enabled && running) : wanted == OSK_OFF && (enabled || running) && changed;
}

#ifdef __cplusplus
}
#endif
