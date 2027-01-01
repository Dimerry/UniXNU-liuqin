/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Which role the USB-C port's controller has and when it changes, without hardware: tests/port_role.cpp runs it on a computer.
 * The role follows the port manager's partner as in Linux's ucsi_partner_change; the wait before the host role and the bar after a start
 * that failed are those of drivers/soc/usb/host/Sm8750UsbHost/PortRole.h in yzddmr6/onepluspad-2pro-macos. */
#ifndef QCOM_DWC3_PORT_ROLE_H
#define QCOM_DWC3_PORT_ROLE_H
#include <stdint.h>
enum Role {kRoleNone, kRoleDevice, kRoleHost};
struct QcomPortCable {
    bool vbus;                /* the charger firmware's online value; all there is until the port manager answers */
    bool known;               /* the port manager answered: */
    uint32_t status;          /* the upper 32 bits of UCSI's connector status: bit 19 connected, 20 this side gives the power, 21 the
                               * partner speaks USB, 22 an alternate mode, 31:29 what it is: 1 a host or charger (DFP), 2 a peripheral
                               * (UFP), 4 a peripheral on a powered cable */
};
/* The role for what is on the cable. A partner that gives power and speaks neither USB nor an alternate mode is a charger, also when it
 * took the peripheral's side of the data lines for Xiaomi's handshake (0x400b0000 with the owner's): no role. */
static inline int qcom_port_role(const QcomPortCable &c) {
    if (!c.known) return c.vbus ? kRoleDevice : kRoleNone;
    const uint32_t partner = c.status >> 29;
    const bool usb = c.status >> 21 & 1u, mode = c.status >> 22 & 1u, powered = c.status >> 20 & 1u;
    if (!(c.status >> 19 & 1u)) return kRoleNone;
    if (partner == 2 || partner == 4) return usb || mode || powered ? kRoleHost : kRoleNone;
    return partner == 1 && usb ? kRoleDevice : kRoleNone;
}
struct QcomPortRoles {
    static constexpr uint64_t kSettleMs = 1000;   /* a dock changes sides more than once while it negotiates */
    int rest = kRoleNone;                         /* the role with nothing on the cable */
    int wanted = kRoleNone, applied = kRoleNone;
    uint64_t due = 0;                             /* when the host role may begin */
    bool barred = false;                          /* its start failed: not again until the peripheral is gone */

    void want(int role, uint64_t now) {
        if (role == kRoleNone) role = rest;
        if (role != kRoleHost) barred = false;
        else if (wanted != kRoleHost) due = now + kSettleMs;
        wanted = role;
    }
    /* The role to have now. wait: ask again after so many ms, 0 for not before the next want. */
    int next(uint64_t now, uint64_t *wait) const {
        *wait = 0;
        if (wanted != kRoleHost || applied == kRoleHost) return wanted;
        if (barred) return rest;
        if (now >= due) return kRoleHost;
        *wait = due - now;
        return applied;
    }
};
/* USB 3 in the host role: whether the cable's fast pairs are free for it, and which way the plug is in. The DisplayPort notification says both,
 * but it comes only for a partner with an alternate mode: a disk or a stick has none, and the role tries the plug both ways. A display on all
 * four pairs leaves USB the USB 2 pair alone. To change it the host role starts again, which takes every device off the port
 * for a moment: always when the pairs are taken away, but to gain USB 3 only right after the plug, not under a disk in use. */
struct QcomFastPairs {
    static constexpr uint64_t kSettleMs = 500;    /* an unplugged cable says it here first and to the role a moment later */
    static constexpr uint64_t kGainMs = 5000;
    enum Pairs {kTaken = -1, kUnknown = 0, kFree = 1};
    int pairs = kUnknown;                         /* what the cable says now, since changedAt */
    bool reverse = false;
    uint64_t changedAt = 0;
    bool used = false, usedReverse = false;       /* what the host role runs with, since startedAt */
    uint64_t startedAt = 0;
    bool claimed = false;                         /* the display side waits for the pairs */
    bool failed = false;                          /* the PHY did not start: USB 2 until the peripheral was unplugged */

    bool say(int word, bool isReverse, uint64_t now) {
        if (pairs == word && (word != kFree || reverse == isReverse)) return false;
        pairs = word; reverse = isReverse; changedAt = now;
        return true;
    }
    bool usable() const {return pairs != kTaken && !failed && !claimed;}
    /* Whether the host role has to start again. wait: ask again after so many ms, 0 for not before the next word. */
    bool restart(uint64_t now, uint64_t *wait) const {
        *wait = 0;
        if (used && claimed) return true;
        const bool lost = used && (pairs == kTaken || (pairs == kFree && reverse != usedReverse));
        const bool gain = !used && pairs == kFree && usable();
        if (!lost && !gain) return false;
        if (gain && changedAt > startedAt + kGainMs) return false;
        if (now < changedAt + kSettleMs) {*wait = changedAt + kSettleMs - now; return false;}
        return true;
    }
};
#endif
