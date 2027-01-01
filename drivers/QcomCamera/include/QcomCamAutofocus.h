/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Contrast autofocus (CDAF) for liuqin rear camera, ported/adapted from
 * onepluspad-2pro-macos drivers/soc/camera/ErhaiCameraFocus.h (Leo Zhang).
 * Measures RAW10 sharpness and chooses next GT9764 VCM lens position. */
#ifndef QCOM_CAM_AUTOFOCUS_H
#define QCOM_CAM_AUTOFOCUS_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum { QCOM_AF_OFF=0, QCOM_AF_WAIT=1, QCOM_AF_COARSE=2, QCOM_AF_CHECK=3, QCOM_AF_FINE=4, QCOM_AF_HELD=5 };
enum { QCOM_AF_COARSE_STEPS = 9 };

typedef struct { float sharpness, light, mean, clipped; } QcomAfSample;
typedef struct {
    uint32_t state, want;
    uint32_t infinity, coarse;
    uint32_t first, step, count, n;
    float s[QCOM_AF_COARSE_STEPS];
    float ref, light, last;
    uint32_t waited, odd, calm, again;
    uint32_t scans;
    float sharpness;
} QcomAf;

/* Bayer channel for (x,y): 0=R,1=G,2=B. */
static inline uint32_t qcom_af_bayer_ch(uint32_t fmt, uint32_t x, uint32_t y)
{
    /* fmt: 0=RGGB,1=GRBG,2=GBRG,3=BGGR */
    static const uint8_t t[4][4] = {{0,1,1,2},{1,0,2,1},{1,2,0,1},{2,1,1,0}};
    return t[fmt & 3u][((y & 1u) << 1) | (x & 1u)];
}

static inline uint16_t qcom_af_raw10(const uint8_t *row, uint32_t x)
{
    const uint32_t g = (x / 4u) * 5u;
    const uint32_t i = x & 3u;
    return (uint16_t)(((uint16_t)row[g + i] << 2) | ((row[g + 4] >> (2u * i)) & 3u));
}

static inline QcomAfSample qcom_af_measure(const uint8_t *raw, uint32_t width, uint32_t height,
                                           uint32_t stride, uint32_t bayer_fmt,
                                           uint32_t black, uint32_t gain, uint32_t exposure)
{
    enum { kMax = 256, kSpan = 4, kRows = 3, kStretch = 16 };
    QcomAfSample z = {0,0,0,1.0f};
    if (!raw || width < 64u || height < 64u) return z;
    const uint32_t groups = width / 8u < kMax / 2u ? width / 8u : kMax / 2u;
    const uint32_t cols = groups * 2u;
    const uint32_t x0 = ((width / 4u - groups) / 2u) * 5u;
    const uint32_t y0 = (height / 4u) & ~1u;
    const uint32_t rows = height / 8u;
    const uint32_t p = qcom_af_bayer_ch(bayer_fmt, 0, 0) == 1 ? 0u : 1u;
    const uint32_t q = 1u - p;
    const int32_t blk2 = 2 * (int32_t)black;
    const int32_t clip = 2 * 1000 - blk2;
    static int32_t ring[kRows][kMax];
    int64_t energy = 0, noise = 0, sum = 0;
    uint32_t used = 0, all = 0;
    for (uint32_t y = 0; y < rows; ++y) {
        const uint8_t *a = raw + (size_t)(y0 + 4u * y) * stride + x0;
        const uint8_t *b = a + stride;
        int32_t *g = ring[y % kRows];
        for (uint32_t i = 0; i < groups; ++i, a += 5, b += 5) {
            g[2 * i] = (int32_t)((a[p] << 2 | (a[4] >> (2 * p) & 3)) + (b[q] << 2 | (b[4] >> (2 * q) & 3))) - blk2;
            g[2 * i + 1] = (int32_t)((a[p + 2] << 2 | (a[4] >> ((2 * p + 4) & 3))) + (b[q + 2] << 2 | (b[4] >> ((2 * q + 4) & 3)))) - blk2;
        }
        if (y < 2u) continue;
        const int32_t *up = ring[(y + 1u) % kRows];
        const int32_t *mid = ring[(y + 2u) % kRows];
        const int32_t *dn = g;
        for (uint32_t x = kSpan; x + kStretch + kSpan <= cols; x += kStretch, ++all) {
            int32_t e = 0, n = 0, ssum = 0, top = 0;
            for (uint32_t i = x; i < x + kStretch; ++i) {
                const int32_t c = mid[i], l = mid[i - kSpan], r = mid[i + kSpan], u = up[i], d = dn[i];
                const int32_t across = l > r ? l : r, along = u > d ? u : d, most = across > along ? across : along;
                const int32_t h = 2 * c - l - r, v = 2 * c - u - d, kk = 2 * c - mid[i - 1] - mid[i + 1];
                e += h * h + v * v; n += kk * kk; ssum += c; top = most > top ? most : top;
            }
            if (top >= clip) continue;
            energy += e; noise += n; sum += ssum; ++used;
        }
    }
    if (!used) return z;
    const double gainf = (double)gain / 256.0;
    const double pixels = used * (double)kStretch;
    const double mean = (double)sum / pixels;
    const double grain = (double)noise / pixels;
    double e = (double)energy / (2.0 * pixels) - grain;
    if (e < grain / 32.0) e = grain / 32.0;
    const double m = mean > 1.0 ? mean : 1.0;
    QcomAfSample out;
    out.sharpness = (float)(e / (m * m));
    out.light = (float)(m / ((gainf > 0 ? gainf : 1.0) * (exposure ? exposure : 1u)));
    out.mean = (float)(mean / 2.0);
    out.clipped = 1.0f - (float)used / (float)all;
    return out;
}

static inline int qcom_af_differs(float a, float b, float by) { return a > b * by || b > a * by; }

static inline void qcom_af_scan(QcomAf *f, uint32_t state, uint32_t first, uint32_t step, uint32_t count)
{ f->state=state; f->want=f->first=first; f->step=step; f->count=count; f->n=f->waited=0; }

static inline void qcom_af_restart(QcomAf *f)
{ qcom_af_scan(f, QCOM_AF_WAIT, f->infinity - f->coarse, f->coarse, QCOM_AF_COARSE_STEPS); }

static inline void qcom_af_hold(QcomAf *f, uint32_t position, float ref)
{ f->state=QCOM_AF_HELD; f->want=position; f->ref=ref; f->light=f->last=0.f; f->odd=f->calm=0; ++f->scans; }

static inline uint32_t qcom_af_peak(const QcomAf *f, uint32_t best)
{
    const uint32_t mid = best < 1u ? 1u : (best > f->n - 2u ? f->n - 2u : best);
    const float *s = f->s + mid - 1u;
    float at = (float)best - (float)mid;
    if (best == mid && s[0] > 0.f && s[2] > 0.f) {
        /* Parabolic peak on linear sharpness (no libm dependency). */
        const float a = s[0], b = s[1], c = s[2], bend = a - 2.f*b + c;
        if (bend < -0.000001f) at = 0.5f * (a - c) / bend;
    }
    if (at < -1.f) at = -1.f; if (at > 1.f) at = 1.f;
    return f->first + (uint32_t)(((float)mid + at) * (float)f->step);
}

static inline void qcom_af_next(QcomAf *f, const QcomAfSample *m)
{
    enum { PEAK_NUM = 115, PEAK_DEN = 100, ENOUGH_NUM = 95, ENOUGH_DEN = 100, CHANGE_NUM = 135, CHANGE_DEN = 100 };
    f->sharpness = m->sharpness;
    if (m->mean < 16.f) return;
    uint32_t best = 0, least = 0;
    switch (f->state) {
    case QCOM_AF_WAIT:
        if (m->clipped > .5f && ++f->waited < 15u) return;
        f->state = QCOM_AF_COARSE; /* fallthrough */
    case QCOM_AF_COARSE:
    case QCOM_AF_FINE:
        f->s[f->n++] = m->sharpness;
        for (uint32_t i = 1; i < f->n; ++i) { if (f->s[i] > f->s[best]) best = i; if (f->s[i] < f->s[least]) least = i; }
        if (f->n < f->count && (f->n < 3u || f->s[f->n - 1u] * PEAK_NUM >= f->s[best] * PEAK_DEN)) {
            f->want = f->first + f->n * f->step;
        } else if (f->state == QCOM_AF_FINE) {
            if (f->s[1] * ENOUGH_DEN >= f->s[best] * ENOUGH_NUM || f->again >= 2u) qcom_af_hold(f, qcom_af_peak(f,best), f->s[best]);
            else { ++f->again; qcom_af_restart(f); }
        } else if (f->s[least] * PEAK_NUM < f->s[best] * PEAK_DEN) {
            f->state = QCOM_AF_CHECK; f->want = qcom_af_peak(f, best); f->ref = f->s[best];
        } else {
            qcom_af_hold(f, f->infinity, 0.f);
        }
        return;
    case QCOM_AF_CHECK:
        if (m->sharpness * ENOUGH_DEN < f->ref * ENOUGH_NUM && !qcom_af_differs(m->sharpness, f->ref, (float)CHANGE_NUM/CHANGE_DEN))
            qcom_af_scan(f, QCOM_AF_FINE, f->want - f->coarse / 2u, f->coarse / 2u, 3u);
        else qcom_af_hold(f, f->want, f->again < 2u ? f->ref : 0.f);
        return;
    case QCOM_AF_HELD: {
        if (f->ref == 0.f) f->ref = m->sharpness;
        if (f->light == 0.f) f->light = m->light;
        const int moving = qcom_af_differs(m->sharpness, f->last, 1.1f);
        const int other = qcom_af_differs(m->sharpness, f->ref, (float)CHANGE_NUM/CHANGE_DEN) ||
                          qcom_af_differs(m->light, f->light, (float)CHANGE_NUM/CHANGE_DEN);
        f->last = m->sharpness;
        f->odd = other && !moving ? f->odd + 1u : 0u;
        if (!other && ++f->calm >= 30u) f->again = 0;
        if (f->odd < 8u) return;
        ++f->again; qcom_af_restart(f);
        return;
    }
    }
}

#ifdef __cplusplus
}
#endif
#endif
