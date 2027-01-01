// SPDX-License-Identifier: BSD-2-Clause-Patent
// Pure C/C++17 VFP-only DFPS planner for Xiaomi Pad 6 Pro (liuqin, SM8475 DPU 8.1, M81 NT36532 dual-DSI DSC video panel).
// Timing facts verified from sm8475-liuqin-sde-display.dtsi and 0420-panel-xiaomi-nt36532.patch:
//   - 120 Hz and 60 Hz share the same 785.245 MHz pixel clock and identical pen DCS command (b3 40 / b2 91).
//   - 120 Hz: vdisplay=2880, vfp=26,   vpw=2, vbp=214 -> vtotal=3122.
//   -  60 Hz: vdisplay=2880, vfp=3148, vpw=2, vbp=214 -> vtotal=6244 (= 2 * 3122).
// Because vpw, vbp, vdisplay, and all horizontal timings are identical, (vtotal - vfp) is unchanged (3096).
// Switching between extended-VFP 60 Hz and 120 Hz changes ONLY DSI_TOTAL[31:16] and INTF_VSYNC_PERIOD_F0.
// If the bootloader initialized the panel on a 60 Hz pixel clock (vtotal ~= 3122 at ~60 Hz), this planner
// refuses any register write and reports the mismatch safely.
#ifndef LIUQIN_DFPS_H
#define LIUQIN_DFPS_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define LIUQIN_DFPS_VTOTAL_120  3122u
#define LIUQIN_DFPS_VTOTAL_60   6244u
#define LIUQIN_DFPS_VFP_120     26u
#define LIUQIN_DFPS_VFP_60      3148u
#define LIUQIN_DFPS_VTOTAL_90   4163u

enum liuqin_dfps_action {
    LIUQIN_DFPS_NOOP_DISABLED = 0,
    LIUQIN_DFPS_ALREADY_TARGET = 1,
    LIUQIN_DFPS_SWITCH_VFP = 2,
    LIUQIN_DFPS_REFUSE_CLOCK = 3,
    LIUQIN_DFPS_REFUSE_MISMATCH = 4,
    LIUQIN_DFPS_REFUSE_UNKNOWN = 5,
};

struct liuqin_dfps_plan {
    enum liuqin_dfps_action action;
    uint32_t target_hz;
    uint32_t from_vtotal;
    uint32_t to_vtotal;
    uint32_t htotal;
    uint32_t new_vsync_period;
};

static inline uint32_t liuqin_dfps_dsi_total(uint32_t old_dsi_total, uint32_t new_vtotal) {
    return ((new_vtotal - 1u) << 16) | (old_dsi_total & 0xffffu);
}

static inline struct liuqin_dfps_plan liuqin_dfps_plan_switch(
    uint32_t measured_hz_x1000,
    uint32_t htotal,
    uint32_t intf_vtotal,
    uint32_t dsi0_vtotal,
    uint32_t dsi1_vtotal,
    uint32_t target_hz)
{
    struct liuqin_dfps_plan p = {LIUQIN_DFPS_NOOP_DISABLED, target_hz, intf_vtotal, intf_vtotal, htotal, 0u};
    if (target_hz == 0u) return p;
    if (target_hz != 120u) {
        p.action = LIUQIN_DFPS_REFUSE_UNKNOWN;
        return p;
    }
    if (htotal == 0u || intf_vtotal == 0u || dsi0_vtotal == 0u || dsi1_vtotal == 0u) {
        p.action = LIUQIN_DFPS_REFUSE_UNKNOWN;
        return p;
    }
    if (dsi0_vtotal != intf_vtotal || dsi1_vtotal != intf_vtotal) {
        p.action = LIUQIN_DFPS_REFUSE_MISMATCH;
        return p;
    }
    // Already running near 120 Hz.
    if (measured_hz_x1000 >= 110000u && measured_hz_x1000 <= 130000u) {
        p.action = LIUQIN_DFPS_ALREADY_TARGET;
        return p;
    }
    // Running ~60 Hz with extended VFP on the shared 120 Hz pixel clock (vtotal ~= 6244).
    if (measured_hz_x1000 >= 55000u && measured_hz_x1000 <= 65000u) {
        if (intf_vtotal >= 6200u && intf_vtotal <= 6288u) {
            p.action = LIUQIN_DFPS_SWITCH_VFP;
            p.to_vtotal = LIUQIN_DFPS_VTOTAL_120;
            p.new_vsync_period = p.to_vtotal * htotal;
            return p;
        }
        // Running ~60 Hz with short vtotal (~3122) -> bootloader used a 60 Hz pixel clock, not 120 Hz.
        if (intf_vtotal >= 3060u && intf_vtotal <= 3180u) {
            p.action = LIUQIN_DFPS_REFUSE_CLOCK;
            return p;
        }
    }
    p.action = LIUQIN_DFPS_REFUSE_UNKNOWN;
    return p;
}

static inline const char *liuqin_dfps_action_name(enum liuqin_dfps_action action) {
    switch (action) {
    case LIUQIN_DFPS_NOOP_DISABLED:   return "disabled";
    case LIUQIN_DFPS_ALREADY_TARGET:  return "already-at-target";
    case LIUQIN_DFPS_SWITCH_VFP:      return "switch-vfp";
    case LIUQIN_DFPS_REFUSE_CLOCK:    return "refuse-60hz-clock";
    case LIUQIN_DFPS_REFUSE_MISMATCH: return "refuse-link-mismatch";
    case LIUQIN_DFPS_REFUSE_UNKNOWN:  return "refuse-unknown";
    }
    return "unknown";
}

#ifdef __cplusplus
}
#endif

#endif // LIUQIN_DFPS_H
