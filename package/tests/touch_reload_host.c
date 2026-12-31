// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "../TouchReload.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static const uint8_t none[6] = {0}, finger[6] = {0x09, 1, 2, 3, 4, 5};
static uint8_t watchdog[6] = {0xfd, 0xfe, 0xfd, 0xfd, 0xfe, 0xfe}, reset[6];

static unsigned until(struct touch_reload *r, const uint8_t *frame, enum touch_reload_reason wanted, unsigned most) {
    for (unsigned n = 1; n <= most; ++n) {
        const enum touch_reload_reason why = touch_reload_frame(r, frame, 0);
        if (why == TouchKeep) continue;
        assert(why == wanted);
        return n;
    }
    return 0;
}

int main(void) {
    memset(reset, 0x77, sizeof reset);

    // Only the opening counts, once, and a tablet that starts beneath its cover has one too.
    struct touch_reload r = {0};
    assert(touch_reload_lid(&r, false) == TouchKeep && touch_reload_lid(&r, true) == TouchKeep && touch_reload_lid(&r, true) == TouchKeep);
    assert(touch_reload_lid(&r, false) == TouchReloadLid && touch_reload_lid(&r, false) == TouchKeep);

    // Beneath the cover nothing does, however long.
    assert(touch_reload_lid(&r, true) == TouchKeep);
    assert(!until(&r, none, TouchKeep, 100000) && !until(&r, watchdog, TouchKeep, 100) && !until(&r, reset, TouchKeep, 100));
    assert(touch_reload_lid(&r, false) == TouchReloadLid);

    // The stock driver's two patterns.
    assert(until(&r, reset, TouchReloadReset, 1) == 1);
    assert(until(&r, watchdog, TouchReloadWatchdog, 100) == TOUCH_WATCHDOG_REPORTS);
    for (unsigned i = 1; i < TOUCH_WATCHDOG_REPORTS; ++i) assert(touch_reload_frame(&r, watchdog, 0) == TouchKeep);
    assert(touch_reload_frame(&r, finger, 1) == TouchKeep && touch_reload_frame(&r, watchdog, 0) == TouchKeep);

    // A watchdog that no load helps (144 Hz): rarer and rarer, to a limit, and not as frames without a finger; a finger ends it.
    r = (struct touch_reload){0};
    unsigned reports = TOUCH_WATCHDOG_REPORTS;
    for (unsigned i = 0; i < 12; ++i) {
        assert(until(&r, watchdog, TouchReloadWatchdog, 1u << 20) == reports);
        if (i < TOUCH_WATCHDOG_DOUBLINGS) reports *= 2;
    }
    assert(touch_reload_frame(&r, finger, 1) == TouchKeep && until(&r, watchdog, TouchReloadWatchdog, 100) == TOUCH_WATCHDOG_REPORTS);

    // What start 24 showed: frames without a finger and no end. Every try that does not help makes the next one rarer.
    r = (struct touch_reload){0};
    unsigned wanted = TOUCH_EMPTY_FRAMES;
    for (unsigned i = 0; i < 12; ++i) {
        assert(until(&r, none, TouchReloadEmpty, 1u << 20) == wanted);
        if (i < TOUCH_EMPTY_DOUBLINGS) wanted *= 2;
    }
    assert(TouchReloadWake > TouchReloadEmpty);   // the display woke; firmware check chooses reload
    // A finger shows that the controller sees, and use of the panel never is that long without one.
    assert(touch_reload_frame(&r, finger, 1) == TouchKeep);
    for (unsigned i = 0; i < 100000; ++i) assert(touch_reload_frame(&r, i % 200 ? none : finger, i % 200 ? 0 : 1) == TouchKeep);
    assert(touch_reload_frame(&r, finger, 1) == TouchKeep && until(&r, none, TouchReloadEmpty, 1000) == TOUCH_EMPTY_FRAMES);
    puts("touch reload: all passed");
}
