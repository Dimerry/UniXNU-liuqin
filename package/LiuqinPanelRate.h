/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The refresh rates of the built-in panel (LiuqinPanelRate.cpp). Pure C, tested by scripts/check-panel-rate.py.
 *
 * The NT36532 panel (M81, both makers) takes a picture over two DSI links in video mode. The vendor's device tree has one timing, 120 Hz,
 * and the vendor's driver a table for the others (dsi_display_get_dfps_timing for m81_42_02_0b). The link clock is the same in all of them:
 * 60 Hz has more lines under the picture, 90 and 144 Hz have longer and shorter lines. In the display controller's interface a line has
 * 300 clocks of compressed picture and 48 of sync and back porch, and then the front porch. */
#ifndef LIUQIN_PANEL_RATE_H
#define LIUQIN_PANEL_RATE_H
#include <stdint.h>

#define LQ_PANEL_MOST_RATES 4u

static inline unsigned lq_panel_near(uint32_t millihertz, uint32_t hz)
{
    const uint32_t want = hz * 1000u, off = millihertz > want ? millihertz - want : want - millihertz;
    return off <= want / 40u;
}

/* The rate that a measurement in thousandths of a hertz stands for, 0 when it is none of the panel's. */
static inline uint32_t lq_panel_rate(uint32_t millihertz)
{
    if (lq_panel_near(millihertz, 60u)) return 60u;
    if (lq_panel_near(millihertz, 90u)) return 90u;
    if (lq_panel_near(millihertz, 120u)) return 120u;
    if (lq_panel_near(millihertz, 144u)) return 144u;
    return 0u;
}

/* The rate by the interface's own numbers: clocks in a line, clocks in a frame. 0 when they are none of the vendor's timings. */
static inline uint32_t lq_panel_rate_of_timing(uint32_t line, uint32_t frame)
{
    if (line == 448u && frame == 448u * 3122u) return 120u;
    if (line == 448u && frame == 448u * 6244u) return 60u;
    if (line == 598u && frame == 598u * 3122u) return 90u;
    if (line == 374u && frame == 374u * 3122u) return 144u;
    return 0u;
}

/* What macOS is offered: 60 Hz, the rate at which the panel really runs when that is higher, and 144 Hz when the panel runs at 120 Hz and
 * can be switched. More pictures than the panel shows are not offered. Both by the clock when it was read; by the timing alone when the line counter stood still. Ascending; returns how many. */
static inline unsigned lq_panel_offer(uint32_t measured_mhz, uint32_t line, uint32_t frame, unsigned can_144,
                                      unsigned rates[LQ_PANEL_MOST_RATES])
{
    const uint32_t real = measured_mhz ? lq_panel_rate(measured_mhz) : lq_panel_rate_of_timing(line, frame);
    unsigned count = 0;
    rates[count++] = 60u;
    if (real > 60u) rates[count++] = real;
    if (real == 120u && can_144) rates[count++] = 144u;
    return count;
}

/* ---- The panel at 144 Hz ----
 * The vendor's driver changes the front porch in the display controller's two interfaces and in the two DSI controllers, all taken over at
 * the next frame, and nothing at the link. From 120 Hz only the line gets shorter. It also sends the panel a setting for the new rate
 * (qcom,mdss-dsi-dispparam-pen-144hz-command and its like). The picture does without it, but the touch controller is part of the same chip:
 * without the setting its firmware's watchdog ran out 0.3 s after the change, and no touch came until the end (0.5.10). */
#define LQ_PANEL_LINE_120 448u
#define LQ_PANEL_LINE_144 374u
#define LQ_PANEL_LINES 3122u

/* The interface's registers that count in clocks: line and sync pulse; frame; vertical sync; first and last clock of the picture, twice;
 * where the fetch for the next picture begins. */
#define LQ_PANEL_INTF_REGS 8u
static const uint16_t lq_panel_intf_offset[LQ_PANEL_INTF_REGS] = {0x008, 0x00c, 0x014, 0x01c, 0x024, 0x02c, 0x034, 0x170};

/* The setting for 144 Hz, or for 120 and 60 Hz: three long DCS writes of two bytes, the same for both makers' panels, each with the DSI
 * controller's header (length, type 0x39, 0x40 long, 0x80 the last; dsi_message_tx). */
#define LQ_PANEL_SETTING_WORDS 6u
static inline void lq_panel_setting(unsigned fast, uint32_t out[LQ_PANEL_SETTING_WORDS])
{
    const uint8_t bytes[3][2] = {{0xff, 0x10}, {0xb3, (uint8_t)(fast ? 0x00 : 0x40)}, {0xb2, (uint8_t)(fast ? 0x00 : 0x91)}};
    unsigned i;
    for (i = 0; i < 3u; ++i) {
        out[2u * i] = 2u | 0x39u << 16 | (i == 2u ? 0xc0u : 0x40u) << 24;
        out[2u * i + 1u] = bytes[i][0] | (uint32_t)bytes[i][1] << 8 | 0xffff0000u;
    }
}

/* The values for 144 Hz from those of 120 Hz. Returns 0, or 1 + the index of the register that is not what the vendor's formulas give. */
static inline unsigned lq_panel_intf_144(const uint32_t in[LQ_PANEL_INTF_REGS], uint32_t out[LQ_PANEL_INTF_REGS])
{
    unsigned i;
    if (in[0] >> 16 != LQ_PANEL_LINE_120 || (in[0] & 0xffffu) > 40u) return 1;
    out[0] = LQ_PANEL_LINE_144 << 16 | (in[0] & 0xffffu);
    if (in[1] != LQ_PANEL_LINE_120 * LQ_PANEL_LINES) return 2;
    for (i = 1; i < LQ_PANEL_INTF_REGS; ++i) {
        const uint32_t last = i == 4u || i == 6u;   /* the last clock of a line: one before the next */
        const uint32_t clocks = in[i] + last, more = i == 7u;   /* the fetch begins at a line's second clock */
        if (!in[i] && i >= 5u) {out[i] = 0; continue;}   /* not in use */
        if (!in[i] || clocks % LQ_PANEL_LINE_120 != more || clocks / LQ_PANEL_LINE_120 > LQ_PANEL_LINES) return 1u + i;
        out[i] = clocks / LQ_PANEL_LINE_120 * LQ_PANEL_LINE_144 + more - last;
    }
    return 0;
}

/* DSI_VIDEO_MODE_TOTAL for 144 Hz, 0 when the present one is not that of 120 Hz. */
static inline uint32_t lq_panel_dsi_144(uint32_t total)
{
    return total == ((LQ_PANEL_LINES - 1u) << 16 | (LQ_PANEL_LINE_120 - 1u)) ? (LQ_PANEL_LINES - 1u) << 16 | (LQ_PANEL_LINE_144 - 1u) : 0u;
}

/* The display controller's clock. Each half of the picture goes through it at a pixel a clock: 900 a line, 3122 lines, 143.74 times a second,
 * and 5 % as the vendor reckons. It may run at 500 MHz at most, at the supply's nominal level. The clock is PLL0 by a divider in halves;
 * the PLL is left alone. Returns the RCG's configuration for 144 Hz, the present one when it is fast enough, 0 when there is none. */
#define LQ_PANEL_MDP_KHZ 424500u
#define LQ_PANEL_MDP_MOST_KHZ 500100u
static inline uint32_t lq_panel_mdp_khz(uint32_t pll_khz, uint32_t cfg)
{
    const uint32_t div = cfg & 31u;
    return pll_khz * 2u / (div ? div + 1u : 2u);
}
static inline uint32_t lq_panel_pll_khz(uint32_t l, uint32_t alpha)
{
    return (uint32_t)((19200ull * (((uint64_t)(l & 0xffffu) << 16) | (alpha & 0xffffu))) >> 16);
}
static inline uint32_t lq_panel_mdp_144(uint32_t pll_khz, uint32_t cfg)
{
    uint32_t div;
    if (((cfg >> 8) & 7u) != 1u || pll_khz > 2000000u) return 0;
    if (lq_panel_mdp_khz(pll_khz, cfg) >= LQ_PANEL_MDP_KHZ) return cfg;
    for (div = 31u; div; --div) {
        const uint32_t khz = lq_panel_mdp_khz(pll_khz, div);
        if (khz >= LQ_PANEL_MDP_KHZ) return khz <= LQ_PANEL_MDP_MOST_KHZ ? (cfg & ~31u) | div : 0u;
    }
    return 0;
}

/* The frame's time from looks at the interface's counters: the shortest time between two wraps. A look has the time before and after its reading.
 * A wrap counts only when it lies between two looks close together: the thread may have been off the processor in between, and a wrap
 * seen late would make the next frame look shorter, 120 Hz like 144. The frame counter tells how many frames went by since the last one
 * that counted. */
#define LQ_PANEL_CLOSE_NS 100000u
struct lq_panel_watch {
    uint64_t wrap_ns, before_ns;
    uint32_t line, frame, best_ns, seen;
};
static inline void lq_panel_look(struct lq_panel_watch *w, uint32_t line, uint32_t frame, uint64_t before_ns, uint64_t after_ns)
{
    if (w->seen && line < w->line / 2u && after_ns - w->before_ns <= LQ_PANEL_CLOSE_NS) {
        const uint32_t frames = frame - w->frame;
        const uint64_t gap = (after_ns - w->wrap_ns) / (frames ? frames : 1u);
        if (w->wrap_ns && gap < 1000000000u && (!w->best_ns || gap < w->best_ns)) w->best_ns = (uint32_t)gap;
        w->wrap_ns = after_ns;
        w->frame = frame;
    }
    w->line = line;
    w->before_ns = before_ns;
    w->seen = 1u;
}
static inline uint32_t lq_panel_millihertz(uint32_t frame_ns)
{
    return frame_ns ? (uint32_t)((1000000000000ull + frame_ns / 2u) / frame_ns) : 0u;
}
#endif
