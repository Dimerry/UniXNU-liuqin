// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host test of PortRole.h.
// Build: clang++ -std=c++17 -Wall -Wextra -Werror -fsanitize=address,undefined -I.. port_role.cpp && ./a.out
#include "PortRole.h"
#include <stdio.h>
#include <stdlib.h>

static unsigned checks;
#define CHECK(v) do {++checks; if (!(v)) {fprintf(stderr, "FAIL %d: %s\n", __LINE__, #v); exit(1);}} while (0)

enum : uint32_t {Connected = 1u << 19, Source = 1u << 20, Usb = 1u << 21, Mode = 1u << 22, Dfp = 1u << 29, Ufp = 2u << 29, Cable = 3u << 29, CableUfp = 4u << 29};
static void roles_of_what_is_on_the_cable() {
    CHECK(qcom_port_role({false, false, 0}) == kRoleNone);
    CHECK(qcom_port_role({true, false, 0}) == kRoleDevice);                       // no port manager yet: power means a computer or a charger
    CHECK(qcom_port_role({true, true, Connected | Usb | Dfp}) == kRoleDevice);    // a computer
    CHECK(qcom_port_role({true, true, Connected | Dfp}) == kRoleNone);            // a charger
    CHECK(qcom_port_role({true, true, 0x400b0000}) == kRoleNone);                 // the owner's charger after its handshake asked for the host side
    CHECK(qcom_port_role({false, true, Connected | Source | Usb | Ufp}) == kRoleHost);   // a mouse, or a dock without power of its own
    CHECK(qcom_port_role({false, true, Connected | Source | Ufp}) == kRoleHost);
    CHECK(qcom_port_role({true, true, Connected | Usb | Ufp}) == kRoleHost);      // a dock with a power supply
    CHECK(qcom_port_role({true, true, Connected | Mode | Ufp}) == kRoleHost);     // one that names its display output alone
    CHECK(qcom_port_role({true, true, Connected | Usb | CableUfp}) == kRoleHost);
    CHECK(qcom_port_role({true, true, Connected | Source | Usb | Cable}) == kRoleNone);  // a powered cable with nothing at its end
    CHECK(qcom_port_role({true, true, Source | Usb | Ufp}) == kRoleNone);         // unplugged; the rest of the status is the last partner's
}

static int step(QcomPortRoles &r, uint64_t now, uint64_t *wait) {
    const int role = r.next(now, wait);
    r.applied = role;
    return role;
}

// The log port stands whenever no peripheral is there.
static void a_dock_beside_the_log_port() {
    uint64_t wait = 0;
    QcomPortRoles r;
    r.rest = r.wanted = r.applied = kRoleDevice;
    r.want(kRoleNone, 0);
    CHECK(step(r, 0, &wait) == kRoleDevice && !wait);
    r.want(kRoleHost, 5000);
    CHECK(step(r, 5000, &wait) == kRoleDevice && wait == 1000);
    CHECK(step(r, 5400, &wait) == kRoleDevice && wait == 600);
    r.want(kRoleHost, 5500);                                                     // the same status again does not start the wait anew
    CHECK(step(r, 5999, &wait) == kRoleDevice && wait == 1);
    CHECK(step(r, 6000, &wait) == kRoleHost && !wait);
    r.want(kRoleHost, 9000);
    CHECK(step(r, 9000, &wait) == kRoleHost && !wait);
    r.want(kRoleNone, 9500);                                                     // unplugged: at once
    CHECK(step(r, 9500, &wait) == kRoleDevice && !wait);
}

static void a_dock_that_changes_sides() {
    uint64_t wait = 0;
    QcomPortRoles r;
    r.rest = r.wanted = r.applied = kRoleDevice;
    r.want(kRoleHost, 100);
    CHECK(step(r, 100, &wait) == kRoleDevice);
    r.want(kRoleDevice, 600);
    CHECK(step(r, 600, &wait) == kRoleDevice && !wait);
    r.want(kRoleHost, 900);                                                      // the wait counts from the last change
    CHECK(step(r, 1200, &wait) == kRoleDevice && wait == 700);
    CHECK(step(r, 1900, &wait) == kRoleHost);
}

static void a_start_that_failed() {
    uint64_t wait = 0;
    QcomPortRoles r;
    r.rest = r.wanted = r.applied = kRoleDevice;
    r.want(kRoleHost, 0);
    CHECK(r.next(1000, &wait) == kRoleHost);
    r.barred = true;                                                             // the driver could not start: back at rest, and no loop
    CHECK(step(r, 1000, &wait) == kRoleDevice && !wait);
    r.want(kRoleHost, 2000);
    CHECK(step(r, 9000, &wait) == kRoleDevice && !wait);
    r.want(kRoleNone, 10000);
    r.want(kRoleHost, 11000);
    CHECK(step(r, 11000, &wait) == kRoleDevice && wait == 1000);
    CHECK(step(r, 12000, &wait) == kRoleHost);
}

// Apple's device stack: off the bus with nothing on the cable.
static void without_the_log_port() {
    uint64_t wait = 0;
    QcomPortRoles r;
    r.want(kRoleDevice, 0);
    CHECK(step(r, 0, &wait) == kRoleDevice);
    r.want(kRoleNone, 10);
    CHECK(step(r, 10, &wait) == kRoleNone && !wait);
    r.want(kRoleHost, 20);
    CHECK(step(r, 20, &wait) == kRoleNone && wait == 1000);
    CHECK(step(r, 1020, &wait) == kRoleHost);
    r.want(kRoleDevice, 2000);
    CHECK(step(r, 2000, &wait) == kRoleDevice);
}

// USB 3's pairs: a stick, a dock that turns to a display, the display that asks, a PHY that does not start.
static void the_fast_pairs() {
    uint64_t wait = 0;
    QcomFastPairs p;
    const auto start = [&](uint64_t now) {p.used = p.usable(); p.usedReverse = p.reverse; p.startedAt = now;};
    CHECK(p.usable());                                                             // nothing said: the plug is tried both ways
    CHECK(p.say(p.kFree, true, 100) && !p.say(p.kFree, true, 200) && p.changedAt == 100);
    start(1100);
    CHECK(p.used && p.usedReverse && !p.restart(1200, &wait) && !wait);
    CHECK(p.say(p.kTaken, false, 5000) && !p.restart(5000, &wait) && wait == 500);
    CHECK(p.restart(5500, &wait));
    start(5500);
    CHECK(!p.used && !p.restart(6000, &wait) && !wait);
    CHECK(p.say(p.kFree, false, 9000) && !p.restart(9100, &wait) && wait == 400 && p.restart(9500, &wait));   // word that came late
    start(9500);
    p.say(p.kTaken, false, 20000); start(20500);
    CHECK(p.say(p.kFree, false, 30000) && !p.restart(40000, &wait) && !wait);         // not under a disk in use
    start(41000);
    CHECK(p.used && p.say(p.kUnknown, false, 41000) && !p.restart(50000, &wait));  // unplugged: the role ends by itself
    p.claimed = true;
    CHECK(p.restart(41001, &wait));                                                // the display waits: at once
    start(41100);
    CHECK(!p.used && !p.restart(60000, &wait));
    p.claimed = false; p.failed = true; p.changedAt = p.startedAt;
    CHECK(!p.restart(60000, &wait) && !p.usable());
}

int main() {
    the_fast_pairs();
    roles_of_what_is_on_the_cable();
    a_dock_beside_the_log_port();
    a_dock_that_changes_sides();
    a_start_that_failed();
    without_the_log_port();
    printf("PASS port role: %u checks\n", checks);
}
