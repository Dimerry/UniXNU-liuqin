// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host tests for the choice of the on-screen keyboard and HID keyboard classification.
#include "../OskPolicy.h"
#include <cassert>
#include <cstdio>
#include <initializer_list>
#include <vector>

static void testDeviceClassification() {
    const char *const usb = "AppleUserHIDDevice";
    // Non-keyboard HID devices and boundary usages are ignored.
    assert(!osk_is_external_keyboard(false, usb, "USB", 1u, 2u, true));
    assert(!osk_is_external_keyboard(false, usb, "USB", 0u, 0u, true));
    assert(!osk_is_external_keyboard(false, usb, "USB", 0u, 6u, true));
    assert(!osk_is_external_keyboard(false, usb, "USB", 1u, 0u, true));
    assert(!osk_is_external_keyboard(false, usb, "USB", 1u, 7u, true));   // Keypad (not Keyboard)
    assert(!osk_is_external_keyboard(false, usb, "USB", 2u, 6u, true));   // Non-Generic-Desktop page
    assert(!osk_is_external_keyboard(false, usb, "USB", 6u, 1u, true));   // Swapped page/usage

    // The tablet's own cover, published whether it is on or off and without Built-In, never counts as external.
    assert(!osk_is_external_keyboard(false, "ShengKeyboardCover", "I2C", 1u, 6u, true));
    assert(!osk_is_external_keyboard(false, "ShengKeyboardCover", "", 1u, 6u, true));
    // Built-In wins over transport.
    assert(!osk_is_external_keyboard(true, usb, "SPI", 1u, 6u, true));
    assert(!osk_is_external_keyboard(true, usb, "Bluetooth", 1u, 6u, true));
    // Software/virtual keyboards never suppress OSK.
    assert(!osk_is_external_keyboard(false, usb, "Virtual", 1u, 6u, true));

    // Mice, pointers, gamepads, consumer remotes, digitizers.
    assert(!osk_is_external_keyboard(false, usb, "Bluetooth Low Energy", 1u, 2u, true));
    assert(!osk_is_external_keyboard(false, usb, "Bluetooth Low Energy", 1u, 1u, true));
    assert(!osk_is_external_keyboard(false, usb, "Bluetooth", 1u, 5u, true));
    assert(!osk_is_external_keyboard(false, usb, "Bluetooth Low Energy", 12u, 1u, true));
    assert(!osk_is_external_keyboard(false, usb, "USB", 13u, 2u, true));

    // A device that calls itself a keyboard but has no letter keys is a pen's button or a mouse's macro pad.
    assert(!osk_is_external_keyboard(false, usb, "Bluetooth Low Energy", 1u, 6u, false));
    assert(!osk_is_external_keyboard(false, usb, "USB", 1u, 6u, false));

    // Real external USB and Bluetooth keyboards count; a missing class name or transport does not hide them.
    assert(osk_is_external_keyboard(false, usb, "USB", 1u, 6u, true));
    assert(osk_is_external_keyboard(false, usb, "Bluetooth Low Energy", 1u, 6u, true));
    assert(osk_is_external_keyboard(false, "", "", 1u, 6u, true));
}

static void testPens() {
    assert(osk_is_pen(0x1915, 0xeaea) && osk_is_pen(0x1915, 0x4d81) && osk_is_pen(0x0022, 0x4d80) && osk_is_pen(0x0022, 0x4d81));
    assert(!osk_is_pen(0x1915, 0x4d80) && !osk_is_pen(0x0022, 0xeaea) && !osk_is_pen(0, 0) && !osk_is_pen(0x046d, 0x4d81));
}

static void testLetters() {
    const auto types = [](std::initializer_list<uint8_t> d) { return osk_types_letters(d.begin(), d.size()); };
    // The first OnePlus Pencil: five slots for F21 alone.
    assert(!types({0x05, 1, 0x09, 6, 0xa1, 1, 0x85, 2, 0x95, 5, 0x75, 8, 0x15, 0, 0x25, 0x70, 0x05, 7, 0x19, 0x70, 0x29, 0x70, 0x81, 0, 0xc0}));
    // The boot keyboard of HID 1.11, appendix E.6: modifiers, LEDs, then six slots for the keys 0 to 101.
    assert(types({0x05, 1, 0x09, 6, 0xa1, 1, 0x05, 7, 0x19, 0xe0, 0x29, 0xe7, 0x15, 0, 0x25, 1, 0x75, 1, 0x95, 8, 0x81, 2,
                  0x95, 5, 0x05, 8, 0x19, 1, 0x29, 5, 0x91, 2, 0x95, 6, 0x75, 8, 0x25, 0x65, 0x05, 7, 0x19, 0, 0x29, 0x65, 0x81, 0, 0xc0}));
    assert(types({0x05, 7, 0x19, 4, 0x2a, 0xff, 0, 0x81, 2}));     // a bit for each key, two-byte maximum
    assert(types({0x05, 7, 0x09, 4, 0x81, 2}));
    assert(!types({0x05, 7, 0x19, 0, 0x29, 0x65, 0x91, 0}));       // an output is not a key
    assert(!types({0x05, 9, 0x19, 1, 0x29, 5, 0x81, 2}));          // mouse buttons 1 to 5
    assert(!types({0x05, 7, 0x19, 0, 0x2a, 0xff}));                // cut short
    assert(!types({}));
    // Logitech's M585 mouse: keys 0 to 164 and no light. With lights it is a keyboard that has a touchpad.
    std::vector<uint8_t> m585 = {
        5, 1, 9, 6, 0xa1, 1, 0x85, 1, 5, 7, 0x19, 0xe0, 0x29, 0xe7, 0x15, 0, 0x25, 1, 0x75, 1,
        0x95, 8, 0x81, 2, 0x95, 6, 0x75, 8, 0x15, 0, 0x26, 0xa4, 0, 5, 7, 0x19, 0, 0x2a, 0xa4, 0,
        0x81, 0, 0xc0, 5, 1, 9, 2, 0xa1, 1, 0x85, 2, 9, 1, 0xa1, 0, 0x95, 0x10, 0x75, 1, 0x15,
        0, 0x25, 1, 5, 9, 0x19, 1, 0x29, 0x10, 0x81, 2, 5, 1, 0x16, 1, 0xf8, 0x26, 0xff, 7, 0x75,
        0x0c, 0x95, 2, 9, 0x30, 9, 0x31, 0x81, 6, 0x15, 0x81, 0x25, 0x7f, 0x75, 8, 0x95, 1, 9, 0x38, 0x81,
        6, 0x95, 1, 5, 0x0c, 0x0a, 0x38, 2, 0x81, 6, 0xc0, 0xc0, 6, 0x43, 0xff, 0x0a, 2, 2, 0xa1, 1,
        0x85, 0x11, 0x75, 8, 0x95, 0x13, 0x15, 0, 0x26, 0xff, 0, 9, 2, 0x81, 0, 9, 2, 0x91, 0, 0xc0};
    assert(!osk_types_letters(m585.data(), m585.size()));
    for (const uint8_t b : {0x05, 8, 0x19, 1, 0x29, 5, 0x91, 2}) m585.push_back(b);
    assert(osk_types_letters(m585.data(), m585.size()));
}

static void testRules() {
    // Every row of the rules, with each of the facts a row does not look at both ways.
    for (unsigned bits = 0; bits < 64; ++bits) {
        for (const auto touchKeyboard : {OSK_TOUCH_ABSENT, OSK_TOUCH_STARTING, OSK_TOUCH_THERE, OSK_TOUCH_FAILED}) {
            const bool switchControl = bits & 1, keyboard = bits & 2, coverUnknown = bits & 4, loginWindow = bits & 8,
                       locked = bits & 16, touchOnLock = bits & 32;
            OskTarget want;
            if (switchControl || (coverUnknown && !keyboard)) want = {OSK_LEAVE, false, OSK_LEAVE};
            else if (keyboard) want = {OSK_OFF, false, OSK_OFF};
            else if (loginWindow) want = {OSK_LEAVE, false, OSK_ON};
            else if (locked && touchKeyboard != OSK_TOUCH_THERE) want = {OSK_ON, false, OSK_ON};
            else if (locked && touchOnLock) want = {OSK_LEAVE, true, OSK_OFF};
            else if (locked) want = {OSK_LEAVE, false, OSK_ON};
            else if (touchKeyboard == OSK_TOUCH_FAILED) want = {OSK_ON, false, OSK_ON};
            else want = {OSK_ON, false, OSK_OFF};
            const OskTarget target = osk_target({switchControl, keyboard, coverUnknown, loginWindow, locked, touchKeyboard, touchOnLock});
            assert(target.touch == want.touch && target.lockScreen == want.lockScreen && target.system == want.system);
            // Without a keyboard there is always one on the screen when a password is to be typed, and never both.
            if (!switchControl && !keyboard && !coverUnknown && (loginWindow || locked)) {
                assert(target.lockScreen != (target.system == OSK_ON));
            }
        }
    }
}

// The daemon starts the touch keyboard once, and only where it is wanted: after a failure the system does.
static void testStart() {
    OskTouchKeyboard touch = OSK_TOUCH_ABSENT;
    assert(!osk_starts_touch(&touch, false) && touch == OSK_TOUCH_ABSENT);
    assert(osk_starts_touch(&touch, true) && touch == OSK_TOUCH_STARTING);
    for (const auto state : {OSK_TOUCH_STARTING, OSK_TOUCH_THERE, OSK_TOUCH_FAILED}) {
        touch = state;
        assert(!osk_starts_touch(&touch, true) && touch == state);
    }
    // Unlocking gives a failed one another start, and leaves the others alone.
    for (const auto state : {OSK_TOUCH_ABSENT, OSK_TOUCH_STARTING, OSK_TOUCH_THERE, OSK_TOUCH_FAILED}) {
        touch = state;
        osk_unlocked(&touch, false);
        assert(touch == (state == OSK_TOUCH_FAILED ? OSK_TOUCH_ABSENT : state));
        touch = state;
        osk_unlocked(&touch, true);
        assert(touch == (state == OSK_TOUCH_FAILED ? OSK_TOUCH_THERE : state));
    }
}

// On the desktop, the menu-bar toggle still needs TouchKeyboard running while a physical keyboard is present.
static void testTouchApp() {
    for (unsigned bits = 0; bits < 64; ++bits) {
        for (const auto touchKeyboard : {OSK_TOUCH_ABSENT, OSK_TOUCH_STARTING, OSK_TOUCH_THERE, OSK_TOUCH_FAILED}) {
            const bool switchControl = bits & 1, keyboard = bits & 2, coverUnknown = bits & 4, loginWindow = bits & 8,
                       locked = bits & 16, touchOnLock = bits & 32;
            const OskFacts now = {switchControl, keyboard, coverUnknown, loginWindow, locked, touchKeyboard, touchOnLock};
            const bool wantApp = !switchControl && !loginWindow && !locked;
            assert(osk_wants_touch_app(now) == wantApp);
            OskTouchKeyboard state = OSK_TOUCH_ABSENT;
            assert(osk_starts_touch(&state, osk_wants_touch_app(now)) == wantApp);
            assert(state == (wantApp ? OSK_TOUCH_STARTING : OSK_TOUCH_ABSENT));
        }
    }
    // Physical keyboard attached on the desktop: start the app for its menu-bar icon, keep auto-raise and fallback off.
    for (const auto state : {OSK_TOUCH_ABSENT, OSK_TOUCH_STARTING, OSK_TOUCH_THERE, OSK_TOUCH_FAILED}) {
        const OskFacts now = {false, true, false, false, false, state, false};
        const OskTarget target = osk_target(now);
        assert(osk_wants_touch_app(now));
        assert(target.touch == OSK_OFF && target.system == OSK_OFF);
    }
}

// The system's keyboard through SEQUENCE: what is wanted, whether the setting is on and the program runs, whether it has to be switched.
struct Step {
    OskState wanted;
    bool enabled, running, switches;
};

static void testSystemKeyboard() {
    const Step sequence[] = {
        {OSK_OFF, true, true, true},       // at startup with a keyboard attached, still on from the last session
        {OSK_OFF, true, true, false},      // the user opened it
        {OSK_OFF, false, false, false},    // and closed it
        {OSK_ON, false, false, true},      // the only way to type
        {OSK_ON, true, true, false},
        {OSK_ON, false, false, true},      // the user closed it: it comes back
        {OSK_ON, true, false, true},       // its program ended, or never started
        {OSK_OFF, true, true, true},       // the touch keyboard or a real one is there
        {OSK_LEAVE, false, false, false},  // Switch Control is on
        {OSK_LEAVE, true, true, false},
        {OSK_ON, false, true, true},
        {OSK_OFF, false, true, true},      // the program without the setting goes too
    };
    OskState last = OSK_LEAVE;
    for (const Step &step : sequence) assert(osk_switches(&last, step.wanted, step.enabled, step.running) == step.switches);
    // The login page after a restart: the setting is still on from the time before, and nothing runs yet (start 35).
    last = OSK_LEAVE;
    assert(osk_switches(&last, OSK_ON, true, false));
}

int main() {
    testDeviceClassification();
    testPens();
    testLetters();
    testRules();
    testStart();
    testTouchApp();
    testSystemKeyboard();
    std::puts("osk policy PASS");
    return 0;
}
