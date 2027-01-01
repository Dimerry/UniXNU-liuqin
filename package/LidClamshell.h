// SPDX-License-Identifier: BSD-2-Clause-Patent
// macOS's power manager follows the keyboard cover's lid (KeyboardProbe.cpp publishLid). Told that the clamshell closed, the root
// domain notifies its interest clients, and WindowServer turns the built-in display off. It also sleeps the system when sleep is allowed:
// the board's device tree sets /defaults sleep-disabled, which only platform sleep (boot-arg platform-sleep=1, ShengSleep.cpp) lifts.
// Told that it opened (as user input, which turns a dark wake full), the display comes back. Only changes are told: the hall sensor is
// also polled once a second, and the root domain takes the lid as open until told otherwise, so an open lid at start is not told.
// Host-tested by tests/lid_clamshell_host.c.
#ifndef SHENG_LID_CLAMSHELL_H
#define SHENG_LID_CLAMSHELL_H
#include <stdint.h>
#ifndef __cplusplus
#include <stdbool.h>
#endif

enum lid_clamshell_message {LidClamshellNone, LidClamshellClosed, LidClamshellOpened};
struct lid_clamshell {int8_t told;};   // what the power manager was last told: -1 nothing, 0 open, 1 closed
#define LID_CLAMSHELL_INIT {-1}

// The message for the lid as read now, if any.
static inline enum lid_clamshell_message lid_clamshell_step(struct lid_clamshell *s, bool closed)
{
    const int8_t now = closed ? 1 : 0;
    if (s->told == now) return LidClamshellNone;
    if (s->told < 0 && !closed) {s->told = 0; return LidClamshellNone;}
    s->told = now;
    return closed ? LidClamshellClosed : LidClamshellOpened;
}

// The backlight level written to the panel (AppleARMBacklight.cpp sheng_backlight_lid): none while the lid is closed. Told the clamshell
// closed, macOS's WindowServer passes it to the framebuffer (logged "clamshell state:2 sent to IOMFB") and leaves the panel to the
// system sleep that follows on a Mac; the panel has no power switch of its own, so the backlight driver darkens it itself, with or
// without that sleep. The level the system asked for is kept and published, and comes back when the lid opens.
static inline uint32_t lid_backlight_level(uint32_t level, bool closed)
{
    return closed ? 0 : level;
}

// Whether the panel is dark: the lid closed, or the system asleep (platform sleep: the panel has no power switch of its own, so its
// backlight is what goes off while the system sleeps, and stays off after the wake until lid_backlight_wake_ready).
static inline bool lid_backlight_dark(bool lid_closed, bool asleep) {return lid_closed || asleep;}

// Whether macOS took a sleep back before the system slept: it asks for light again (goal) after it asked for none (last), while the
// panel is held dark for the sleep and no wake has been told. A press of the power key or the lid opening does that at once, but the
// has-powered-on notification, which ends the hold, comes only when every program has answered the will-sleep one: up to 30 s later when
// one of them hangs (Music and TV here), with the panel dark until then.
static inline bool lid_backlight_relit(uint32_t last, uint32_t goal, bool asleep, bool waking)
{
    return asleep && !waking && last == 0 && goal != 0;
}

// Woken from platform sleep, the panel stays dark until the compositor presents again. The system's has-powered-on notification comes
// before WindowServer turns the display on (about 25 ms) and before its first frames (about 0.25 s): lit then, the panel showed the
// framebuffer as the display pipeline found it, black and then colour bars for under a second. The frames are those the display shows
// (NativeLegacyDisplay native_legacy_swapstat: copies, flips and latches); LID_BACKLIGHT_WAKE_FRAMES new ones light it, and so does
// LID_BACKLIGHT_WAKE_TIMEOUT_MS without any, so that a screen with nothing to redraw is never left dark. Without those counts
// (counted false), a fixed LID_BACKLIGHT_WAKE_BLIND_MS.
#define LID_BACKLIGHT_WAKE_FRAMES 2u
#define LID_BACKLIGHT_WAKE_TIMEOUT_MS 1500u
#define LID_BACKLIGHT_WAKE_BLIND_MS 600u
static inline bool lid_backlight_wake_ready(bool counted, uint32_t frames_at_wake, uint32_t frames_now, uint64_t ms_since_wake)
{
    if (!counted) return ms_since_wake >= LID_BACKLIGHT_WAKE_BLIND_MS;
    return (uint32_t)(frames_now - frames_at_wake) >= LID_BACKLIGHT_WAKE_FRAMES || ms_since_wake >= LID_BACKLIGHT_WAKE_TIMEOUT_MS;
}

// And it stays dark until the lock screen is there, so that nobody sees the desktop without the password. macOS locks when the display goes to
// sleep, but its loginwindow then builds the lock screen; without a usable Metal cache that took 4-5 s (shaders compiled anew each time) and
// has it up after 4.7 s. With the root cache directory usable by the console user (org.unixnu.loginwindow-cache) it is up after 1.5 s.
// Nothing tells the kernel when the lock screen is up, so the panel waits LOCK_BUILD_MS from the lock's start, 2 s now with margin for the cached
// build. The clock stands still while the processor sleeps, as loginwindow does. The start is the sleep's announcement, or what the kernel is told
// of the session (IOConsoleUsers, CGSSessionScreenIsLocked). Somebody who wants no password after a sleep is not kept waiting for ever: a time awake
// without a lock (LOCK_AWAKE_MS or longer) says so, until the screen locks.
#define LID_BACKLIGHT_LOCK_BUILD_MS 2000u
#define LID_BACKLIGHT_LOCK_TIMEOUT_MS 5000u   // from the wake, whatever is missing
#define LID_BACKLIGHT_LOCK_AWAKE_MS 10000u
struct lid_backlight_lock {
    bool signed_in, locked;       // as macOS says it now
    bool wanted;                  // a password after a sleep, as far as seen
    bool woke, seen;              // since the last sleep: there was a wake; the screen was locked at some time
    uint64_t start_ms, wake_ms;   // the lock's start, and the last wake
};
#define LID_BACKLIGHT_LOCK_INIT {false, false, true, false, false, 0, 0}

// What macOS says about the session, whenever it says it.
static inline void lid_backlight_session(struct lid_backlight_lock *s, bool signed_in, bool locked, uint64_t now_ms)
{
    if (signed_in && locked && !s->locked) {
        if (now_ms - s->start_ms >= LID_BACKLIGHT_LOCK_BUILD_MS) s->start_ms = now_ms;   // else it is the lock of the sleep just announced
        s->seen = s->wanted = true;
    }
    s->signed_in = signed_in;
    s->locked = signed_in && locked;
}
static inline void lid_backlight_slept(struct lid_backlight_lock *s, uint64_t now_ms)
{
    if (s->signed_in && s->woke && !s->seen && now_ms - s->wake_ms >= LID_BACKLIGHT_LOCK_AWAKE_MS) s->wanted = false;
    if (!s->locked) s->start_ms = now_ms;
    s->woke = false;
    s->seen = s->locked;
}
static inline void lid_backlight_woke(struct lid_backlight_lock *s, uint64_t now_ms) {s->woke = true; s->wake_ms = now_ms;}

// Whether the lock screen, if there is to be one, had its time.
static inline bool lid_backlight_lock_built(const struct lid_backlight_lock *s, uint64_t now_ms)
{
    return !s->signed_in || !(s->locked || s->wanted) || now_ms - s->start_ms >= LID_BACKLIGHT_LOCK_BUILD_MS;
}
// Whether the lock allows the light, once lid_backlight_wake_ready does.
static inline bool lid_backlight_lock_ready(const struct lid_backlight_lock *s, uint64_t now_ms)
{
    return lid_backlight_lock_built(s, now_ms) || now_ms - s->wake_ms >= LID_BACKLIGHT_LOCK_TIMEOUT_MS;
}

#endif
