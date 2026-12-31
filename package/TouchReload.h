// SPDX-License-Identifier: BSD-2-Clause-Patent
// When the touch controller has to be given its firmware again (TouchProbe.cpp). Host-tested by tests/touch_reload_host.c.
//
// - The keyboard cover was opened. The controller goes on scanning beneath a closed cover and takes that for the untouched panel. In start 24
//   it announced 140 frames a second without a finger from the moment the lid opened, and no touch arrived any more. The stock driver loads the
//   firmware whenever the panel comes on, the OnePlus port after every wake; this panel's supply stays on, so the lid is what tells.
// - Six bytes of 0x77: the controller was reset, by static electricity for one (nt36xxx.c, nvt_fw_recovery).
// - Six bytes of 0xfd or 0xfe, several times: the firmware's watchdog ran out, and it says so until it is loaded again
//   (nvt_wdt_fw_recovery; the count is that of the OnePlus port's Nt36536Protocol.h). If loading does not help, every further try waits
//   twice as many of them, up to some four seconds, until a finger is seen: with the panel at 144 Hz (0.5.10) it was loaded four times a
//   second for good, 209 ms of polling each.
// - Nothing but frames without a finger for three seconds. This firmware is silent while nobody touches the panel (start 22: 1470 frames in all,
//   each after a touch), so whatever they hold, the controller does not see the panel as it is. If loading does not help, or a hand
//   rests there, every further try waits twice as long, until a finger is seen again.
// - The display came back after sleeping. The controller was parked while the display was dark; if its firmware no longer answers, it is
//   loaded again before frames are read.
#ifndef LIUQIN_TOUCH_RELOAD_H
#define LIUQIN_TOUCH_RELOAD_H
#include <stdint.h>
#ifndef __cplusplus
#include <stdbool.h>
#endif

#define TOUCH_WATCHDOG_REPORTS 4u
#define TOUCH_WATCHDOG_DOUBLINGS 7u
#define TOUCH_EMPTY_FRAMES 420u          // three seconds at the 140 frames a second it announces
#define TOUCH_EMPTY_DOUBLINGS 8u

enum touch_reload_reason {TouchKeep, TouchReloadLid, TouchReloadReset, TouchReloadWatchdog, TouchReloadEmpty, TouchReloadWake};
struct touch_reload {bool closed; unsigned watchdog, empty, doublings, watchdogDoublings;};

// At every wake of the thread, before it reads a frame.
static inline enum touch_reload_reason touch_reload_lid(struct touch_reload *r, bool closed)
{
    const bool opened = r->closed && !closed;
    r->closed = closed;
    if (!opened) return TouchKeep;
    r->watchdog = r->empty = r->doublings = r->watchdogDoublings = 0;
    return TouchReloadLid;
}

// For every frame: its first six bytes and the fingers in it.
static inline enum touch_reload_reason touch_reload_frame(struct touch_reload *r, const uint8_t *frame, unsigned fingers)
{
    if (r->closed) {                     // opening it loads the firmware anyway
        r->watchdog = r->empty = 0;
        return TouchKeep;
    }
    bool reset = true, watchdog = true;
    for (unsigned i = 0; i < 6; ++i) {
        reset &= frame[i] == 0x77;
        watchdog &= frame[i] == 0xfd || frame[i] == 0xfe;
    }
    r->watchdog = watchdog ? r->watchdog + 1 : 0;
    if (fingers) r->empty = r->doublings = r->watchdogDoublings = 0;
    else if (!watchdog) ++r->empty;
    enum touch_reload_reason why = TouchKeep;
    if (reset) why = TouchReloadReset;
    else if (r->watchdog >= TOUCH_WATCHDOG_REPORTS << r->watchdogDoublings) {
        why = TouchReloadWatchdog;
        if (r->watchdogDoublings < TOUCH_WATCHDOG_DOUBLINGS) ++r->watchdogDoublings;
    }
    else if (r->empty >= TOUCH_EMPTY_FRAMES << r->doublings) {
        why = TouchReloadEmpty;
        if (r->doublings < TOUCH_EMPTY_DOUBLINGS) ++r->doublings;
    }
    if (why != TouchKeep) r->watchdog = r->empty = 0;
    return why;
}

#endif
