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

/* What macOS is offered: 60 Hz, and the rate at which the panel really runs when that is higher. More pictures than the panel shows are
 * not offered. Both by the clock when it was read; by the timing alone when the line counter stood still. Ascending; returns how many. */
static inline unsigned lq_panel_offer(uint32_t measured_mhz, uint32_t line, uint32_t frame, unsigned rates[LQ_PANEL_MOST_RATES])
{
    const uint32_t real = measured_mhz ? lq_panel_rate(measured_mhz) : lq_panel_rate_of_timing(line, frame);
    unsigned count = 0;
    rates[count++] = 60u;
    if (real > 60u) rates[count++] = real;
    return count;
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
