/* SPDX-License-Identifier: GPL-2.0-only
 * DisplayPort PLL settings per link rate for the SM8475's 4 nm combo PHY (Xiaomi Pad 6 Pro). Every other table is the SM8550's in
 * ShengQmpDpTables.h. From yzddmr6/linux-sm8450-liuqin, drivers/phy/qualcomm/phy-qcom-qmp-combo.c (sm8475_dp_serdes_tbl_*), which took
 * them from the stock driver's dp_config_vco_rate_4nm().
 */
#ifndef LIUQIN_QMP_DP_TABLES_H
#define LIUQIN_QMP_DP_TABLES_H
#include "ShengQmpDpTables.h"
// HSCLK_SEL_1, DEC_START, DIV_FRAC_START1-3, LOCK_CMP1-2, LOCK_CMP_EN of QSERDES_V6_COM.
#define LIUQIN_QMP_DP_RATE(name, hsclk, dec, frac2, frac3, cmp1, cmp2, cmpen) \
    static const struct ShengQmpDpRegPair name[8] SHENG_QMP_DP_RO = { \
        {0x03cu, hsclk}, {0x088u, dec}, {0x090u, 0x00u}, {0x094u, frac2}, {0x098u, frac3}, {0x080u, cmp1}, {0x084u, cmp2}, {0x120u, cmpen}}
LIUQIN_QMP_DP_RATE(kLiuqinDpSerdesRbr,  0x05u, 0x69u, 0x80u, 0x07u, 0x6fu, 0x08u, 0x04u);
LIUQIN_QMP_DP_RATE(kLiuqinDpSerdesHbr,  0x03u, 0x69u, 0x80u, 0x07u, 0x0fu, 0x0eu, 0x08u);
LIUQIN_QMP_DP_RATE(kLiuqinDpSerdesHbr2, 0x01u, 0x8cu, 0x00u, 0x0au, 0x1fu, 0x1cu, 0x08u);
LIUQIN_QMP_DP_RATE(kLiuqinDpSerdesHbr3, 0x00u, 0x69u, 0x80u, 0x07u, 0x2fu, 0x2au, 0x08u);
#endif
