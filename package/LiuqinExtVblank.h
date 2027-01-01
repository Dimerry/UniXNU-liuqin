/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* When the external display's frame began and when to look again, from the interface's frame and line counters (LiuqinExtVblank.cpp). */
#ifndef LIUQIN_EXT_VBLANK_H
#define LIUQIN_EXT_VBLANK_H
#include <stdint.h>

/* A little after the frame's start, so that one look finds the counter moved. */
#define LQ_EXT_VBLANK_LATE_NS 80000u
#define LQ_EXT_VBLANK_MIN_NS  50000u

/* How long ago the frame began that the interface is in: the line counter starts at the vertical sync. */
static inline uint32_t lq_ext_since_vsync_ns(uint32_t line, uint32_t lines, uint32_t frame_ns)
{
    if (!lines) return 0u;
    if (line >= lines) line = lines - 1u;
    return (uint32_t)((uint64_t)frame_ns * line / lines);
}

/* How long to wait before the next look. */
static inline uint32_t lq_ext_wait_ns(uint32_t since_ns, uint32_t frame_ns)
{
    const uint32_t left = since_ns < frame_ns ? frame_ns - since_ns : 0u;
    const uint32_t wait = left + LQ_EXT_VBLANK_LATE_NS;
    return wait < LQ_EXT_VBLANK_MIN_NS ? LQ_EXT_VBLANK_MIN_NS : wait;
}

/* The time of a frame in nanoseconds, from the clocks in it and their rate; 16.7 ms when there is no rate. */
static inline uint32_t lq_ext_frame_ns(uint64_t clocks, uint32_t khz)
{
    const uint64_t ns = khz ? clocks * 1000000u / khz : 0u;
    return ns >= 1000000u && ns <= 100000000u ? (uint32_t)ns : 16666667u;
}

/* Total vertical lines of the internal panel from INTF_HSYNC_CTL (htotal in bits 31:16) and INTF_VSYNC_PERIOD_F0. */
static inline uint32_t lq_int_vtotal(uint32_t hsync_ctl, uint32_t vsync_period)
{
    const uint32_t htotal = hsync_ctl >> 16;
    if (!htotal || !vsync_period) return 0u;
    const uint32_t vtotal = vsync_period / htotal;
    return (vtotal >= 600u && vtotal <= 16384u) ? vtotal : 0u;
}

/* Frame period in nanoseconds for the internal panel refresh rate; 16.7 ms when out of range. */
static inline uint32_t lq_int_frame_ns_from_hz(uint32_t hz)
{
    if (hz < 24u || hz > 240u) return 16666667u;
    return (uint32_t)(1000000000ull / hz);
}
#endif
