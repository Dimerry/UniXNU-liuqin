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
#endif
