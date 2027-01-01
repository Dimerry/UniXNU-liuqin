#!/usr/bin/env python3
"""Host checks of package/LiuqinSleep.h (the pins while the system sleeps, the power key's hold) and package/LidClamshell.h's lid messages and backlight."""
import os
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
MAIN = r"""
#include <stdio.h>
#include <stdlib.h>
#include "LiuqinSleep.h"
#include "LidClamshell.h"
static unsigned checks;
static void check(bool ok, const char *what) {++checks; if (!ok) {fprintf(stderr, "FAIL: %s\n", what); exit(1);}}
// The presses macOS sees for a key held from 1000 to `up`, looked at every `step`: how long the reported one lasts, and how many there are.
static void press(uint64_t up, uint64_t step, uint64_t *length, unsigned *count) {
    uint64_t until = 0, began = 0;
    bool reported = false;
    *length = 0; *count = 0;
    for (uint64_t now = 0; now < 5000; now += step) {
        const bool next = lq_power_key_hold(now >= 1000 && now < up, reported, now, 420, &until);
        if (next && !reported) {began = now; ++*count;}
        if (!next && reported) *length = now - began;
        reported = next;
    }
    check(!reported && !until, "the key comes up");
}
// A press from 1000 to `up`, reported as macOS sees it (at least 420): when sleep is asked for, 0 if never. lit: from when the panel is
// lit; answered: when macOS announces a sleep of its own, which it takes back 100 later.
static uint64_t unanswered(uint64_t up, uint64_t lit, uint64_t answered, uint64_t step) {
    struct lq_power_press p = {0};
    uint64_t until = 0, asked = 0;
    bool reported = false;
    unsigned times = 0;
    for (uint64_t now = 0; now < 9000; now += step) {
        reported = lq_power_key_hold(now >= 1000 && now < up, reported, now, 420, &until);
        const bool sleeping = answered && now >= answered && now < answered + 100;
        if (lq_power_press_unanswered(&p, reported, now, now >= lit && !sleeping, answered && now >= answered, 1000, 300)) {asked = now; ++times;}
    }
    check(times <= 1, "asked for once");
    return asked;
}
// The screen is unlocked and the system told to sleep at `base`; it wakes `wake` later (awake time) and draws a frame every 8. The kernel is told of
// the lock `told` after the start (0: never), and the lock screen is up `up` after it. When the panel is lit after the wake, and whether it shows
// the desktop then.
static uint64_t woken(struct lid_backlight_lock *s, uint64_t base, uint64_t wake, uint64_t told, uint64_t up, bool *exposed) {
    uint32_t frames = 0, at_wake = 0;
    lid_backlight_slept(s, base);
    for (uint64_t ms = 1;; ++ms) {
        if (told && ms == told) lid_backlight_session(s, true, true, base + ms);
        if (ms == wake) {lid_backlight_woke(s, base + ms); at_wake = frames;}
        if (ms < wake) continue;
        frames += ms % 8 == 0;
        if (ms % 20 || !lid_backlight_wake_ready(true, at_wake, frames, ms - wake) || !lid_backlight_lock_ready(s, base + ms)) continue;
        *exposed = ms < up;
        return ms - wake;
    }
}
static void unlocked(struct lid_backlight_lock *s, uint64_t t) {lid_backlight_session(s, true, false, t);}
int main(void) {
    unsigned usable = 0;
    for (uint32_t pin = 0; pin < 400; ++pin) {
        const bool secure = (pin >= 28 && pin <= 31) || (pin >= 36 && pin <= 39);
        check(lq_sleep_pin_usable(pin) == (pin < 210 && !secure), "secure and absent pins are never touched");
        usable += lq_sleep_pin_usable(pin);
        for (uint32_t cfg = 0; cfg < 256; ++cfg)
            check(lq_sleep_pin_masked(pin, cfg) == (pin != 10 && pin < 210 && !secure && (cfg & 1) && cfg >> 5 == 3),
                  "enabled interrupts of this processor go off, the lid's stays");
    }
    check(usable == 202, "eight secure pins");
    for (uint32_t cfg = 0; cfg < 4096; ++cfg) {
        const uint32_t shut = lq_sleep_lid_cfg(cfg, true), open = lq_sleep_lid_cfg(cfg, false);
        check((shut & 0xff) == 0x72, "closed: high level, to this processor, not yet enabled");
        check((open & 0xff) == 0x7e, "open: both edges, to this processor, not yet enabled");
        check((shut & ~0xffu) == (cfg & ~0xffu) && (open & ~0xffu) == (cfg & ~0xffu), "the other bits stay");
    }
    // The ninth start: slept by the power key with the lid open, the lid's pin interrupted at once and every wait ended within 1 ms.
    bool was_closed = false;
    for (unsigned i = 0; i < 5; ++i) check(!lq_sleep_lid_wakes(false, &was_closed), "an open lid that did not move wakes nothing");
    check(!lq_sleep_lid_wakes(true, &was_closed) && was_closed, "closing it wakes nothing");
    check(lq_sleep_mean_ma(4720000, 80000, 8400ull * 3600) == 552, "4640 mAh in 8.4 hours are 552 mA");
    check(lq_sleep_mean_ma(988000, 1988000, 1800000) == -2000 && !lq_sleep_mean_ma(2, 1, 0), "charged while asleep, and no time at all");
    check(lq_sleep_lid_wakes(false, &was_closed), "opening it then does");
    was_closed = true;
    check(lq_sleep_lid_wakes(false, &was_closed), "closed as the wait began: opening it wakes");
    for (uint64_t step = 1; step <= 50; ++step)
        for (uint64_t up = 1050; up < 3000; up += 37) {
            uint64_t length; unsigned count;
            press(up, step, &length, &count);
            check(count == 1, "one press is reported once");
            check(length >= 420 && length >= up - 1000 - step, "a short press lasts long enough for loginwindow, a long one as long as it is");
            check(length <= (up - 1000 > 420 ? up - 1000 : 420) + 2 * step, "and not longer");
        }
    struct lid_clamshell lid = LID_CLAMSHELL_INIT;
    check(lid_clamshell_step(&lid, false) == LidClamshellNone, "an open lid at the start is not told");
    check(lid_clamshell_step(&lid, true) == LidClamshellClosed && lid_clamshell_step(&lid, true) == LidClamshellNone, "closed, told once");
    check(lid_clamshell_step(&lid, false) == LidClamshellOpened && lid_clamshell_step(&lid, false) == LidClamshellNone, "opened, told once");
    struct lid_clamshell shut = LID_CLAMSHELL_INIT;
    check(lid_clamshell_step(&shut, true) == LidClamshellClosed, "a closed lid at the start is told");
    for (uint64_t step = 1; step <= 50; step += 7) {
        for (uint64_t up = 1050; up < 1900; up += 50) {
            const uint64_t asked = unanswered(up, 0, 0, step), end = up < 1420 ? 1420 : up;
            check(asked >= end + 300 && asked <= end + 300 + 3 * step, "a press on the locked screen asks for sleep once macOS had its time");
            check(!unanswered(up, 0, end + 20, step), "macOS's own sleep is left alone, taken back or not");
            check(!unanswered(up, 1100, 0, step), "a press that lights the panel asks for nothing");
        }
        check(!unanswered(2100, 0, 0, step) && !unanswered(6000, 0, 0, step), "a long press belongs to the restart dialog");
    }
    // The ninth start: the display asked for darkness and, 3.5 s later, for light, 26 s before the system said that it was awake.
    check(lid_backlight_relit(0, 2047, true, false), "light asked for after darkness ends the hold of a sleep not reached");
    check(!lid_backlight_relit(2047, 1800, true, false), "a level that follows another lit one does not");
    check(!lid_backlight_relit(2047, 0, true, false) && !lid_backlight_relit(0, 0, true, false), "darkness does not");
    check(!lid_backlight_relit(0, 2047, false, false), "nothing is held while the system is awake");
    check(!lid_backlight_relit(0, 2047, true, true), "a wake that waits for the display is left alone");
    struct lid_backlight_lock lock = LID_BACKLIGHT_LOCK_INIT;
    bool exposed = false;
    check(woken(&lock, 0, 500, 0, 0, &exposed) <= 40, "the login page waits for its frames only");
    uint64_t t = 100000;
    for (uint64_t told = 60; told <= 1500; told += 720)   // measured: raised at 60 or told when it is built, up after 1500 at most
        for (uint64_t wake = 100; wake < 9000; wake += 70, t += 30000) {
            unlocked(&lock, t - 20000);
            const uint64_t lit = woken(&lock, t, wake, told, 1500, &exposed);
            check(!exposed, "the desktop is not shown before the lock screen");
            check(wake + lit <= (wake + 40 > 2020 ? wake + 40 : 2020), "and the lock screen is not kept back");
        }
    check(woken(&lock, t, 300, 0, 0, &exposed) <= 40, "locked before the sleep: at once");
    t += 30000; lid_backlight_session(&lock, true, false, t); lid_backlight_session(&lock, true, true, t + 20000);
    check(!lid_backlight_lock_built(&lock, t + 21999) && lid_backlight_lock_built(&lock, t + 22000), "locked by a dark display alone");
    t += 60000; unlocked(&lock, t - 20000);
    check(woken(&lock, t, 1000, 0, 0, &exposed) <= 1040, "no lock at all: the panel comes back in the end");
    check(woken(&lock, t + 5000, 1000, 0, 0, &exposed) >= 1000, "a short time awake says nothing about the setting");
    t += 60000;
    check(woken(&lock, t, 1000, 0, 0, &exposed) <= 40, "somebody without a password after a sleep waits once");
    lid_backlight_session(&lock, true, true, t + 20000); unlocked(&lock, t + 30000);
    check(woken(&lock, t + 60000, 1000, 60, 1500, &exposed) >= 1000 && !exposed, "until the screen is locked again");
    printf("sleep: PASS (%u checks)\n", checks);
    return 0;
}
"""
with tempfile.TemporaryDirectory() as folder:
    source = Path(folder) / 'main.c'
    source.write_text(MAIN)
    subprocess.run([os.environ.get('CC') or 'cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined', '-I',
                    str(ROOT / 'package'), str(source), '-o', folder + '/t'], check=True)
    subprocess.run([folder + '/t'], check=True)
