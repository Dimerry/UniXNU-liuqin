// SPDX-License-Identifier: BSD-2-Clause-Patent
// What wakes the tablet from macOS's system sleep, and what macOS is told about the power key: the logic LiuqinSleep.cpp and
// ButtonProbe.cpp apply. No register access here: scripts/check-sleep.py compiles it on a host.
// The tablet's facts (its own Android devicetree, sm8475-xiaomi-liuqin.dts, and jcs66/unixnu-liuqin-ipados27, whose power key wake ran
// on this model): the lid's hall sensor is TLMM GPIO 10, low while the cover is closed; pins 28-31 and 36-39 belong to secure software
// and any access to them aborts; the pins share SPI 208 and the power key arrives on the SPMI arbiter's SPI 481.
#ifndef LIUQIN_SLEEP_H
#define LIUQIN_SLEEP_H
#include <stdint.h>
#ifndef __cplusplus
#include <stdbool.h>
#endif

#define LQ_SLEEP_PINS 210u
#define LQ_SLEEP_LID_PIN 10u
#define LQ_SLEEP_PIN_INTID (32u + 208u)
#define LQ_SLEEP_POWER_INTID (32u + 481u)
// A pin's INTR_CFG: bit 0 enable, 1 polarity high, 3:2 detection (0 level, 3 both edges), 4 raw status, 7:5 target (3 this processor).
#define LQ_SLEEP_CFG_MASK 0xffu
#define LQ_SLEEP_CFG_LID (3u << 5 | 1u << 4 | 1u << 1)

static inline bool lq_sleep_pin_usable(uint32_t pin)
{
    return pin < LQ_SLEEP_PINS && !(pin >= 28 && pin <= 31) && !(pin >= 36 && pin <= 39);
}

// Whether the pin's interrupt is turned off while asleep: every enabled one of this processor, so that only the lid raises the line.
static inline bool lq_sleep_pin_masked(uint32_t pin, uint32_t cfg)
{
    return pin != LQ_SLEEP_LID_PIN && lq_sleep_pin_usable(pin) && (cfg & 1u) && ((cfg >> 5) & 7u) == 3u;
}

// The lid pin's INTR_CFG while asleep, still disabled (bit 0). Closed: high level, so that a lid opened before the wait began counts.
// Open: both edges, so that it wakes when it is opened after being closed.
static inline uint32_t lq_sleep_lid_cfg(uint32_t cfg, bool closed)
{
    return (cfg & ~LQ_SLEEP_CFG_MASK) | LQ_SLEEP_CFG_LID | (closed ? 0u : 3u << 2);
}

// Whether the lid wakes the tablet when its pin interrupts: open after it was seen closed, which *was_closed keeps through the wait. A
// pin can also interrupt without having moved (turning its raw status on latches an edge): with the lid open all along that is no wake.
static inline bool lq_sleep_lid_wakes(bool closed, bool *was_closed)
{
    if (closed) {*was_closed = true; return false;}
    return *was_closed;
}

// The mean current out of the battery between two sums of its gauges, in mA; below zero when it was charged. 0 without a time.
static inline int32_t lq_sleep_mean_ma(int64_t before_uah, int64_t after_uah, uint64_t ms)
{
    return ms ? (int32_t)((before_uah - after_uah) * 3600 / (int64_t)ms) : 0;
}

// The power key as reported to macOS. Its loginwindow ignores a press shorter than 350 ms, so a short one is held for `hold` ticks.
// *until: when the reported press may end, 0 without one.
static inline bool lq_power_key_hold(bool pressed, bool reported, uint64_t now, uint64_t hold, uint64_t *until)
{
    if (pressed) {
        if (!reported) *until = now + hold;
        return true;
    }
    if (*until && now < *until) return true;
    *until = 0;
    return false;
}

// A short press that macOS leaves without an answer: its loginwindow sleeps the system for one on the desktop, within 0.2 s of the
// release, but does nothing while the screen is locked. Such a press asks for the sleep itself.
struct lq_power_press {bool held, counts; uint32_t sleeps; uint64_t since, due;};

// Once per look at the key as it is reported to macOS. awake: the panel is lit and no sleep is under way, so that a press that lights
// the panel or takes a sleep back never counts. sleeps: the sleeps announced so far. A press of `longest` ticks or more belongs to
// macOS's restart dialog. True once, `wait` ticks after the release, when nothing came of the press.
static inline bool lq_power_press_unanswered(struct lq_power_press *p, bool pressed, uint64_t now, bool awake, uint32_t sleeps,
                                             uint64_t longest, uint64_t wait)
{
    if (pressed) {
        if (!p->held) {p->held = true; p->counts = awake; p->sleeps = sleeps; p->since = now;}
        p->due = 0;
        return false;
    }
    if (p->held) {
        p->held = false;
        p->due = p->counts && now - p->since < longest ? now + wait : 0;
        return false;
    }
    if (!p->due || now < p->due) return false;
    p->due = 0;
    return awake && sleeps == p->sleeps;
}
#endif
