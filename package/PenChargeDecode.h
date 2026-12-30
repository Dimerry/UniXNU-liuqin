/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Pure-C decoder for Xiaomi Pad 6 Pro (liuqin / m81) wireless pen charger telemetry over ADSP PMIC GLINK
 * (qti_battery_charger_main_m81.ko, channel PMIC_RTR_ADSP_APPS, owner 32778, opcode 0x50 BOARD_GET).
 *
 * Verified XM_PROP_* IDs on m81:
 *   57 (0x39) XM_PROP_PEN_SOC           - 0..99 => 1..100%, 100 => 100%, 255 (0xff) or <0 => unknown
 *   58 (0x3a) XM_PROP_PEN_HALL3         - active-low magnetic dock Hall sensor 3 (0 = magnet present, 1 = absent)
 *   59 (0x3b) XM_PROP_PEN_HALL4         - active-low magnetic dock Hall sensor 4 (0 = magnet present, 1 = absent)
 *   64 (0x40) XM_PROP_REVERSE_CHG_MODE  - 1 = wireless reverse charging active, 0 = off
 *   65 (0x41) XM_PROP_REVERSE_CHG_STATE - wireless reverse charging state code
 */
#ifndef LIUQIN_PEN_CHARGE_DECODE_H
#define LIUQIN_PEN_CHARGE_DECODE_H
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define LIUQIN_XM_PROP_PEN_SOC           57u
#define LIUQIN_XM_PROP_PEN_HALL3         58u
#define LIUQIN_XM_PROP_PEN_HALL4         59u
#define LIUQIN_XM_PROP_REVERSE_CHG_MODE  64u
#define LIUQIN_XM_PROP_REVERSE_CHG_STATE 65u

static inline void liuqin_pen_charge_decode(int32_t hall3, int32_t hall4, int32_t mode, int32_t raw_soc,
                                            int32_t *out_attached, int32_t *out_charging, int32_t *out_soc)
{
    const int32_t charging = (mode > 0) ? 1 : 0;
    const int32_t hall_present = (hall3 == 0 || hall4 == 0) ? 1 : 0;
    const int32_t attached = (hall_present || charging) ? 1 : 0;
    int32_t soc = -1;
    if (attached) {
        if (raw_soc >= 0 && raw_soc <= 99) soc = raw_soc + 1;
        else if (raw_soc == 100) soc = 100;
    }
    if (out_attached) *out_attached = attached;
    if (out_charging) *out_charging = charging;
    if (out_soc) *out_soc = soc;
}

#ifdef __cplusplus
}
#endif
#endif
