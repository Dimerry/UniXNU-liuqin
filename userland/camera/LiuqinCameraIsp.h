// SPDX-License-Identifier: BSD-2-Clause-Patent
// Ported for liuqin from onepluspad-2pro-macos drivers/soc/camera/ErhaiCameraIsp.h.
// Steady-state zero-per-frame-allocation RAW10 Bayer ISP shared by the Liuqin camera app, CLI, and CoreMediaIO extension:
// sensor-indexed mounting rotation, lens shading and row-normalized gain-adaptive 3x3 linear CCM,
// gain-adaptive 5x5 Malvar-He-Cutler / 3x3 bilinear demosaic, Q20 divide-free scaling,
// warm-preserving neutral-midtone AWB, C1 filmic highlight shoulder + sRGB S-curve LUT,
// edge-preserving 2D spatial and linear motion-adaptive 3D temporal denoising, and BT.709 420v / 32BGRA output.
#pragma once

#include "CameraIsp.h"
#include "Sm8475CameraABI.h"

#include <math.h>
#include <pthread.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#ifdef __APPLE__
#include <dispatch/dispatch.h>
#endif

typedef struct {
  float gainR;
  float gainB;
  float digital;
  float missing; // gain the picture still lacks to its brightness target, without the limits of `digital`
  int initialized;
} LiuqinIspAwbState;

static inline float liuqinIspSensorGain(uint32_t gain, uint32_t gainUnit)
{
  return (float)gain / (float)(gainUnit ? gainUnit : 1024u);
}

typedef struct {
  uint8_t *tmpY;
  uint8_t *tmpUV;
  uint8_t *prevY;
  uint8_t *prevUV;
  size_t capY;
  size_t capUV;
  uint32_t prevW;
  uint32_t prevH;
  int prevValid;
} LiuqinIspDenoiseBuf;

static inline void liuqinIspDenoiseReset(LiuqinIspDenoiseBuf *dn)
{
  if (!dn) return;
  dn->prevValid = 0;
  dn->prevW = 0;
  dn->prevH = 0;
}

static inline void liuqinIspDenoiseFree(LiuqinIspDenoiseBuf *dn)
{
  if (!dn) return;
  free(dn->tmpY);
  free(dn->tmpUV);
  free(dn->prevY);
  free(dn->prevUV);
  memset(dn, 0, sizeof(*dn));
}

static inline int liuqinIspDenoiseEnsure(LiuqinIspDenoiseBuf *dn, uint32_t dstW, uint32_t dstH)
{
  if (!dn || dstW < 4 || dstH < 4 || (dstW & 1u) || (dstH & 1u)) return -1;
  const size_t needY = (size_t)dstW * dstH;
  const size_t needUV = (size_t)dstW * (dstH / 2u);
  if (needY > dn->capY) {
    uint8_t *ty = (uint8_t *)malloc(needY);
    uint8_t *py = (uint8_t *)malloc(needY);
    if (!ty || !py) {
      free(ty);
      free(py);
      return -1;
    }
    free(dn->tmpY);
    free(dn->prevY);
    dn->tmpY = ty;
    dn->prevY = py;
    dn->capY = needY;
    dn->prevValid = 0;
  }
  if (needUV > dn->capUV) {
    uint8_t *tuv = (uint8_t *)malloc(needUV);
    uint8_t *puv = (uint8_t *)malloc(needUV);
    if (!tuv || !puv) {
      free(tuv);
      free(puv);
      return -1;
    }
    free(dn->tmpUV);
    free(dn->prevUV);
    dn->tmpUV = tuv;
    dn->prevUV = puv;
    dn->capUV = needUV;
    dn->prevValid = 0;
  }
  if (dn->prevW != dstW || dn->prevH != dstH) {
    dn->prevValid = 0;
    dn->prevW = dstW;
    dn->prevH = dstH;
  }
  return 0;
}

// Linear domain mapped into the 4096-entry tone LUT: [0.0 .. LIUQIN_ISP_LUT_HEADROOM].
// Headroom > 1.0 preserves bright specular highlights through the C1 filmic shoulder.
#define LIUQIN_ISP_LUT_HEADROOM 1.50f

// Neutral row-normalized Q8 linear Color Correction Matrix (each row sums strictly to 256 so
// neutral gray is invariant). The S5KJN1 has no measured colour matrix yet, so the base is the
// identity and the AWB alone balances the channels. At high ISO gain, off-diagonals soften up to
// 25% while keeping every row sum strictly equal to 256.
#define LIUQIN_CCM_RR 256
#define LIUQIN_CCM_RG 0
#define LIUQIN_CCM_RB 0
#define LIUQIN_CCM_GR 0
#define LIUQIN_CCM_GG 256
#define LIUQIN_CCM_GB 0
#define LIUQIN_CCM_BR 0
#define LIUQIN_CCM_BG 0
#define LIUQIN_CCM_BB 256

typedef struct {
  int32_t rr, rg, rb;
  int32_t gr, gg, gb;
  int32_t br, bg, bb;
} LiuqinIspCcm;

// User-tunable look controls.  exposure_ev is applied in linear light before the tone LUT;
// black/white levels, contrast and saturation are applied after tone mapping.
typedef struct {
  float exposure_ev;   // stops, 0 neutral
  float contrast;      // 1.0 neutral
  float saturation;    // 1.0 neutral
  float black_level;   // 0..127 output level
  float white_level;   // 128..255 output level
  float wb_auto;       // 1.0 auto white balance; 0.0 manual (wb_balance/wb_green_red offsets on top of AWB)
  float wb_balance;    // -1..1 manual blue (-) to red (+) balance
  float wb_green_red;  // -1..1 manual green (-) to red (+) balance
  float flip_h;        // 1.0 mirror horizontally in the shared ISP (cancels macOS's front-camera mirror)
} LiuqinIspTuning;

typedef struct {
  uint32_t ev_q10;         // 1024 = 1.0
  uint8_t curve[256];      // black/white levels + soft highlight-preserving contrast
  int32_t saturation_q8;   // 256 = 1.0
} LiuqinIspPost;

static inline LiuqinIspTuning liuqinIspDefaultTuning(void)
{
  LiuqinIspTuning t = {
      kSm8475CameraDefaultExposureEV, kSm8475CameraDefaultContrast,
      kSm8475CameraDefaultSaturation, kSm8475CameraDefaultBlackLevel,
      kSm8475CameraDefaultWhiteLevel,
      kSm8475CameraDefaultWBAuto, kSm8475CameraDefaultWBBalance,
      kSm8475CameraDefaultWBGreenRed, kSm8475CameraDefaultFlipH,
  };
  return t;
}

static inline LiuqinIspTuning liuqinIspDefaultTuningForSensor(uint32_t sensor)
{
  LiuqinIspTuning t = liuqinIspDefaultTuning();
  if (sensor == kSm8475CameraFront) {
    t.exposure_ev = kSm8475CameraFrontDefaultExposureEV;
    t.saturation = kSm8475CameraFrontDefaultSaturation;
  }
  return t;
}

static inline LiuqinIspPost liuqinIspIdentityPost(void)
{
  LiuqinIspPost p;
  p.ev_q10 = 1024u;
  p.saturation_q8 = 256;
  for (unsigned i = 0; i < 256u; ++i) p.curve[i] = (uint8_t)i;
  return p;
}

static inline LiuqinIspPost liuqinIspPostFromTuning(const LiuqinIspTuning *t)
{
  const LiuqinIspTuning defaults = liuqinIspDefaultTuning();
  if (!t) t = &defaults;
  LiuqinIspPost p = liuqinIspIdentityPost();
  float ev = isfinite(t->exposure_ev) ? t->exposure_ev : 0.0f;
  if (ev < -4.0f) ev = -4.0f;
  if (ev > 4.0f) ev = 4.0f;
  p.ev_q10 = (uint32_t)lrintf(exp2f(ev) * 1024.0f);

  float contrast = isfinite(t->contrast) ? t->contrast : 1.0f;
  if (contrast < 0.25f) contrast = 0.25f;
  if (contrast > 4.0f) contrast = 4.0f;

  float sat = isfinite(t->saturation) ? t->saturation : 1.0f;
  if (sat < 0.0f) sat = 0.0f;
  if (sat > 3.0f) sat = 3.0f;
  p.saturation_q8 = (int32_t)lrintf(sat * 256.0f);

  float black = isfinite(t->black_level) ? t->black_level : 0.0f;
  float white = isfinite(t->white_level) ? t->white_level : 255.0f;
  if (black < 0.0f) black = 0.0f;
  if (black > 240.0f) black = 240.0f;
  if (white < 16.0f) white = 16.0f;
  if (white > 255.0f) white = 255.0f;
  if (white <= black + 1.0f) white = black + 1.0f;
  if (white > 255.0f) {white = 255.0f; black = 254.0f;}
  const float range = white - black;

  // One 8-bit curve combines black/white levels and contrast. For contrast > 1 a
  // rational shoulder keeps slope=contrast at mid-grey but saturates at 0 and 255
  // instead of clipping: 255 maps to 255, 240 maps to ~242 rather than 255.
  for (unsigned i = 0; i < 256u; ++i) {
    float x = ((float)i - black) * 255.0f / range;
    if (x < 0.0f) x = 0.0f;
    if (x > 255.0f) x = 255.0f;
    float out;
    if (contrast >= 1.0f) {
      const float u = (x - 127.5f) / 127.5f;
      const float a = contrast - 1.0f;
      const float au = u < 0.0f ? -u : u;
      out = 127.5f + 127.5f * (contrast * u / (1.0f + a * au));
    } else {
      out = 127.5f + (x - 127.5f) * contrast;
    }
    int v = (int)lrintf(out);
    if (v < 0) v = 0;
    if (v > 255) v = 255;
    p.curve[i] = (uint8_t)v;
  }
  return p;
}

static inline LiuqinIspCcm liuqinIspAdaptCcm(LiuqinIspCcm base, uint32_t noiseLevel)
{
  // noiseLevel in [0..256]: soften off-diagonals up to 25% at max gain to curb chroma noise
  // while guaranteeing every row sum == 256 exactly.
  if (noiseLevel > 256u) noiseLevel = 256u;
  const int32_t s = 256 - (int32_t)(noiseLevel >> 2); // 256 .. 192
  LiuqinIspCcm m;
  m.rg = (base.rg * s) / 256;
  m.rb = (base.rb * s) / 256;
  m.rr = 256 - m.rg - m.rb;
  m.gr = (base.gr * s) / 256;
  m.gb = (base.gb * s) / 256;
  m.gg = 256 - m.gr - m.gb;
  m.br = (base.br * s) / 256;
  m.bg = (base.bg * s) / 256;
  m.bb = 256 - m.br - m.bg;
  return m;
}

#define LIUQIN_ISP_DEFAULT_CCM                                                 \
  {                                                                           \
      LIUQIN_CCM_RR, LIUQIN_CCM_RG, LIUQIN_CCM_RB,                               \
      LIUQIN_CCM_GR, LIUQIN_CCM_GG, LIUQIN_CCM_GB,                               \
      LIUQIN_CCM_BR, LIUQIN_CCM_BG, LIUQIN_CCM_BB,                               \
  }

static inline LiuqinIspCcm liuqinIspBuildCcm(uint32_t noiseLevel)
{
  const LiuqinIspCcm base = LIUQIN_ISP_DEFAULT_CCM;
  return liuqinIspAdaptCcm(base, noiseLevel);
}

typedef struct {
  const float (*gains)[13][17];
  const float (*warm)[13][17]; // under incandescent light, NULL when the stock tuning has one table for every light
  const float (*lux)[2];
  uint32_t luxCount;
  float lineNs;
  float outside; // share of the binned readout's columns on each side that the full-size mode, and so the table, leaves out
} LiuqinIspShadingTable;

typedef struct {
  int rotate180;
  int flipH;              // mirror left-to-right after rotation: cancels the mirror macOS applies to camera streams
  LiuqinIspCcm ccm;
  LiuqinIspShadingTable shading;
} LiuqinIspSensorParams;

#if defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L
_Static_assert(kSm8475CameraRear == 1, "sensor table index");
#endif

// Per-sensor parameters outside Sm8475CameraLiveFrame. The rear S5KJN1's device-tree node
// (camera@10 in sm8475-xiaomi-liuqin.dts) specifies orientation = <1> and rotation = <180>
// with the sensor's native readout. macOS camera clients mirror their preview as a front
// camera, so the stream is mirrored once here; LiuqinCamera mirrors its own copy to match.
static inline const LiuqinIspSensorParams *liuqinIspSensorParams(uint32_t sensor)
{
  // Rear S5KJN1 (GRBG) and front IMX596/OV32D40 (BGGR). The current user-space renderer applies
  // the mounting/mirror flips explicitly (liuqinIspRenderSensorEx), so these defaults are only
  // used for validation and for the legacy tuned entry point. Neither sensor has a shading table.
  static const LiuqinIspSensorParams kParams = {
      1, 1, LIUQIN_ISP_DEFAULT_CCM, {NULL, NULL, NULL, 0u, 0.0f, 0.0f}};
  static const LiuqinIspSensorParams kFrontParams = {
      0, 0, LIUQIN_ISP_DEFAULT_CCM, {NULL, NULL, NULL, 0u, 0.0f, 0.0f}};
  if (sensor == kSm8475CameraRear) return &kParams;
  if (sensor == kSm8475CameraFront) return &kFrontParams;
  return NULL;
}

static inline void liuqinIspInitToneLut4096(uint8_t lut[4096])
{
  const double headroom = (double)LIUQIN_ISP_LUT_HEADROOM;
  const double knee = 0.72;
  const double span = headroom - knee; // 0.64
  const double outSpan = 1.0 - knee;   // 0.28 (span <= 3*outSpan -> strictly monotonic)
  for (unsigned i = 0; i < 4096u; ++i) {
    double x = headroom * ((double)i / 4095.0);
    // Subtle flare floor cleanup so indoor shadows stay crisp rather than milky.
    x = x <= 0.003 ? 0.0 : (x - 0.003) / (1.0 - 0.003);
    if (x > headroom) x = headroom;

    // C1-continuous cubic Hermite highlight roll-off above knee into [knee .. 1.0].
    double t;
    if (x <= knee) {
      t = x;
    } else {
      const double u = (x - knee) / span;
      const double h = ((span - 2.0 * outSpan) * u + (3.0 * outSpan - 2.0 * span)) * u * u + span * u;
      t = knee + h;
    }
    if (t < 0.0) t = 0.0;
    if (t > 1.0) t = 1.0;

    // Shared IEC 61966-2-1 sRGB OETF (drivers/soc/camera/CameraIsp.h) + gentle 10% contrast S-curve.
    const double s = (double)liuqinSrgbOetf((float)t);
    const double sc = s * s * (3.0 - 2.0 * s);
    const double y = 0.90 * s + 0.10 * sc;

    int v = (int)lrint(y * 255.0);
    if (v < 0) v = 0;
    if (v > 255) v = 255;
    lut[i] = (uint8_t)v;
  }
}

static uint8_t gLiuqinToneLut4096[4096];
static inline void liuqinIspInitGlobalToneLut(void) { liuqinIspInitToneLut4096(gLiuqinToneLut4096); }

static inline const uint8_t *liuqinIspToneLut4096(void)
{
  // Portable thread-safe one-time initialization (pthread_once_t).
  static pthread_once_t once = PTHREAD_ONCE_INIT;
  pthread_once(&once, liuqinIspInitGlobalToneLut);
  return gLiuqinToneLut4096;
}

static inline uint32_t liuqinIspClampU32(int32_t v, uint32_t lo, uint32_t hi)
{
  if (v < (int32_t)lo) return lo;
  if (v > (int32_t)hi) return hi;
  return (uint32_t)v;
}

static inline int32_t liuqinIspClampI32(int32_t v, int32_t lo, int32_t hi)
{
  if (v < lo) return lo;
  if (v > hi) return hi;
  return v;
}

static inline uint8_t liuqinIspClampU8(int32_t v, int32_t lo, int32_t hi)
{
  if (v < lo) return (uint8_t)lo;
  if (v > hi) return (uint8_t)hi;
  return (uint8_t)v;
}

// Compute an even-aligned centered crop inside (srcW, srcH) matching (dstW, dstH) aspect.
static inline int liuqinIspCropRect(uint32_t srcW, uint32_t srcH, uint32_t dstW, uint32_t dstH,
                                   uint32_t *cropX, uint32_t *cropY, uint32_t *cropW, uint32_t *cropH)
{
  if (srcW < 8 || srcH < 8 || (srcW & 3u) || (srcH & 1u) || dstW < 4 || dstH < 4 || (dstW & 1u) || (dstH & 1u))
    return -1;
  uint32_t cw = srcW;
  uint32_t ch = srcH;
  if ((uint64_t)srcW * dstH > (uint64_t)srcH * dstW) {
    cw = (uint32_t)(((uint64_t)srcH * dstW) / dstH) & ~1u;
    if (cw < 8) cw = 8;
    if (cw > srcW) cw = srcW;
  } else if ((uint64_t)srcW * dstH < (uint64_t)srcH * dstW) {
    ch = (uint32_t)(((uint64_t)srcW * dstH) / dstW) & ~1u;
    if (ch < 8) ch = 8;
    if (ch > srcH) ch = srcH;
  }
  *cropW = cw;
  *cropH = ch;
  *cropX = ((srcW - cw) / 2u) & ~1u;
  *cropY = ((srcH - ch) / 2u) & ~1u;
  return 0;
}

// Lens shading gains for one frame, on a mesh four times as fine as the stock table so that straight steps follow its curve.
enum { kLiuqinShadingCols = 65, kLiuqinShadingRows = 49 };
typedef struct {
  float gain[4][kLiuqinShadingRows][kLiuqinShadingCols]; // by Bayer phase, in the output's orientation
  uint16_t pair[kLiuqinShadingCols];                    // first Bayer pair of each mesh column
  float u0, du;                                        // mesh column of the first pair, and columns per pair
  float rowsPerLine;
} LiuqinIspShading;

// How much of the correction the stock tuning keeps: less in dim light, where it would lift the corners' noise.
// `gain` is the gain that brings the picture to its brightness target at this exposure.
static inline float liuqinIspShadingStrength(const LiuqinIspShadingTable *t, float gain, uint32_t exposure)
{
  if (!t || !t->lux || !t->luxCount) return 0.0f;
  // The stock lux index: log base 1.03 of gain x exposure over the first entry of its exposure table, 10040 ns at 1x.
  const float lux = logf(gain * (float)exposure * t->lineNs / 10040.0f) / logf(1.03f);
  uint32_t i = 0;
  while (i < t->luxCount && lux >= t->lux[i][0]) ++i;
  if (i == 0u) return t->lux[0][1];
  if (i == t->luxCount) return t->lux[i - 1u][1];
  const float f = (lux - t->lux[i - 1u][0]) / (t->lux[i][0] - t->lux[i - 1u][0]);
  return t->lux[i - 1u][1] + f * (t->lux[i][1] - t->lux[i - 1u][1]);
}

// A Catmull-Rom curve through n points, sampled at quarter steps; the ends continue straight.
static inline void liuqinIspRefine4(const float *in, uint32_t n, size_t inStep, float *out, size_t outStep)
{
  static const float kW[4][4] = {
      {0.0f, 1.0f, 0.0f, 0.0f},
      {-0.0703125f, 0.8671875f, 0.2265625f, -0.0234375f},
      {-0.0625f, 0.5625f, 0.5625f, -0.0625f},
      {-0.0234375f, 0.2265625f, 0.8671875f, -0.0703125f},
  };
  for (uint32_t i = 0; i + 1u < n; ++i) {
    const float b = in[i * inStep], c = in[(i + 1u) * inStep];
    const float a = i ? in[(i - 1u) * inStep] : 2.0f * b - c;
    const float d = i + 2u < n ? in[(i + 2u) * inStep] : 2.0f * c - b;
    for (uint32_t k = 0; k < 4u; ++k)
      out[(i * 4u + k) * outStep] = kW[k][0] * a + kW[k][1] * b + kW[k][2] * c + kW[k][3] * d;
  }
  out[(n - 1u) * 4u * outStep] = in[(n - 1u) * inStep];
}

static inline int liuqinIspShadingPrepare(const LiuqinIspShadingTable *t, int flipX, int flipY, uint32_t w, uint32_t h,
                                         float sensorGain, uint32_t exposure, const LiuqinIspAwbState *awb,
                                         LiuqinIspShading *s)
{
  if (!t || !t->gains) return 0;
  const float strength =
      liuqinIspShadingStrength(t, awb->initialized ? sensorGain * awb->missing : sensorGain, exposure);
  if (!(strength > 0.0f)) return 0;
  // The stock tuning's white points at 4000 K and at 2856 K (refPtV1) give 1.1 and 1.9 as this white balance reports them.
  float warm = 0.0f;
  if (t->warm && awb->initialized) warm = (awb->gainB / awb->gainR - 1.1f) / (1.9f - 1.1f);
  if (!(warm > 0.0f)) warm = 0.0f;
  if (warm > 1.0f) warm = 1.0f;

  for (uint32_t c = 0; c < 4u; ++c) {
    float wide[13][kLiuqinShadingCols];
    for (uint32_t j = 0; j < 13u; ++j) {
      float node[17];
      for (uint32_t i = 0; i < 17u; ++i) {
        const uint32_t tj = flipY ? 12u - j : j, ti = flipX ? 16u - i : i;
        float g = t->gains[c][tj][ti];
        if (warm > 0.0f) g += warm * (t->warm[c][tj][ti] - g);
        node[i] = 1.0f + strength * (g - 1.0f);
      }
      liuqinIspRefine4(node, 17u, 1u, wide[j], 1u);
    }
    for (uint32_t i = 0; i < kLiuqinShadingCols; ++i)
      liuqinIspRefine4(&wide[0][i], 13u, kLiuqinShadingCols, &s->gain[c][0][i], kLiuqinShadingCols);
  }

  const float cols = (float)(kLiuqinShadingCols - 1), field = (float)w * (1.0f - 2.0f * t->outside);
  s->u0 = (1.0f - (float)w * t->outside) * cols / field;
  s->du = 2.0f * cols / field;
  s->rowsPerLine = (float)(kLiuqinShadingRows - 1) / (float)h;
  s->pair[0] = 0u;
  for (uint32_t k = 1; k + 1u < kLiuqinShadingCols; ++k)
    s->pair[k] = (uint16_t)ceilf(((float)k - s->u0) / s->du);
  s->pair[kLiuqinShadingCols - 1u] = (uint16_t)(w / 2u);
  return 1;
}

// Apply the gains to output row y, whose first site has this Bayer phase. A clipped site stays at the clipping level.
static inline void liuqinIspShadeRow(const LiuqinIspShading *s, uint32_t y, uint32_t phase, float full, uint16_t *row)
{
  const float v = ((float)y + 0.5f) * s->rowsPerLine;
  const uint32_t j = (uint32_t)v;
  const float fv = v - (float)j;
  float g[2][kLiuqinShadingCols];
  for (uint32_t c = 0; c < 2u; ++c) {
    const float *a = s->gain[phase ^ c][j], *b = s->gain[phase ^ c][j + 1u];
    for (uint32_t i = 0; i < kLiuqinShadingCols; ++i) g[c][i] = a[i] + fv * (b[i] - a[i]);
  }
  for (uint32_t k = 0; k + 1u < kLiuqinShadingCols; ++k) {
    const uint32_t p0 = s->pair[k], n = s->pair[k + 1u] - p0;
    const float fu = s->u0 + s->du * (float)p0 - (float)k;
    const float d0 = g[0][k + 1u] - g[0][k], d1 = g[1][k + 1u] - g[1][k];
    const float g0 = g[0][k] + fu * d0, g1 = g[1][k] + fu * d1;
    const float s0 = d0 * s->du, s1 = d1 * s->du;
    uint16_t *px = row + (size_t)p0 * 2u;
    for (uint32_t i = 0; i < n; ++i) {
      const float x = (float)(int32_t)i;
      const float even = (float)px[i * 2u] * (g0 + s0 * x) + 0.5f;
      const float odd = (float)px[i * 2u + 1u] * (g1 + s1 * x) + 0.5f;
      px[i * 2u] = (uint16_t)(int32_t)(even < full ? even : full);
      px[i * 2u + 1u] = (uint16_t)(int32_t)(odd < full ? odd : full);
    }
  }
}

// Unpack MIPI RAW10 (4 pixels in 5 bytes) into linear uint16_t minus black level, and correct the lens shading.
// When flipX is non-zero, output (dx, dy) receives source (srcW-1-dx, dy); when flipY is non-zero,
// it receives source (flipX ? srcW-1-dx : dx, srcH-1-dy). The effective Bayer order flips by XOR 1 for
// flipX and XOR 2 for flipY (matching the source column/row parity changes).
typedef struct {
  const uint8_t *raw;
  uint16_t *lin;
  uint32_t srcW;
  uint32_t srcH;
  uint32_t stride;
  uint32_t black;
  int flipX, flipY;
  uint32_t effBayer;
  const LiuqinIspShading *shading; // NULL: leave the frame as it is
  uint32_t strips;
} LiuqinIspUnpackJob;

static inline void liuqinIspUnpackRows(const LiuqinIspUnpackJob *job, uint32_t y0, uint32_t y1)
{
  const uint32_t w = job->srcW;
  const uint32_t h = job->srcH;
  const uint32_t groups = w >> 2;
  const uint32_t blk = job->black;
  for (uint32_t dy = y0; dy < y1; ++dy) {
    const uint32_t sy = job->flipY ? (h - 1u - dy) : dy;
    const uint8_t *line = job->raw + (size_t)sy * job->stride;
    uint16_t *dst = job->lin + (size_t)dy * w;
    if (!job->flipX) {
      for (uint32_t g = 0; g < groups; ++g) {
        uint32_t v[4];
        liuqinRaw10Group(line + (size_t)g * 5u, v);
        dst[g * 4u + 0u] = (uint16_t)(v[0] > blk ? v[0] - blk : 0u);
        dst[g * 4u + 1u] = (uint16_t)(v[1] > blk ? v[1] - blk : 0u);
        dst[g * 4u + 2u] = (uint16_t)(v[2] > blk ? v[2] - blk : 0u);
        dst[g * 4u + 3u] = (uint16_t)(v[3] > blk ? v[3] - blk : 0u);
      }
    } else {
      for (uint32_t g = 0; g < groups; ++g) {
        uint32_t v[4];
        liuqinRaw10Group(line + (size_t)g * 5u, v);
        const uint32_t rx = w - 1u - g * 4u;
        dst[rx - 0u] = (uint16_t)(v[0] > blk ? v[0] - blk : 0u);
        dst[rx - 1u] = (uint16_t)(v[1] > blk ? v[1] - blk : 0u);
        dst[rx - 2u] = (uint16_t)(v[2] > blk ? v[2] - blk : 0u);
        dst[rx - 3u] = (uint16_t)(v[3] > blk ? v[3] - blk : 0u);
      }
    }
    if (job->shading)
      liuqinIspShadeRow(job->shading, dy, liuqinBayerPhase(job->effBayer, dy, 0u), (float)(1023u - blk), dst);
  }
}

#ifdef __APPLE__
static inline void liuqinIspUnpackStrip(void *ctx, size_t idx)
{
  const LiuqinIspUnpackJob *job = (const LiuqinIspUnpackJob *)ctx;
  const uint32_t y0 = (uint32_t)((uint64_t)idx * job->srcH / job->strips);
  const uint32_t y1 = (uint32_t)((uint64_t)(idx + 1u) * job->srcH / job->strips);
  liuqinIspUnpackRows(job, y0, y1);
}
#endif

// Estimate AWB gains (R, B relative to G) and center-weighted highlight-safe digital gain.
static inline void liuqinIspUpdateAwb(const uint16_t *lin, uint32_t srcW, uint32_t srcH,
                                     uint32_t effBayer, uint32_t black, float sensorGain,
                                     LiuqinIspAwbState *awb)
{
  const uint32_t full = 1023u - black;
  uint32_t rRow = 0, rCol = 0;
  liuqinBayerRedOffset(effBayer, &rRow, &rCol);
  const uint32_t bRow = rRow ^ 1u;
  const uint32_t bCol = rCol ^ 1u;

  const uint32_t roiX0 = srcW / 4u;
  const uint32_t roiX1 = (srcW * 3u) / 4u;
  const uint32_t roiY0 = (srcH * 3u) / 20u;
  const uint32_t roiY1 = (srcH * 3u) / 4u;

  uint64_t sumR = 0, sumG = 0, sumB = 0;
  uint64_t neutralR = 0, neutralG = 0, neutralB = 0, neutralN = 0;
  uint64_t roiSumY = 0, roiN = 0;
  uint32_t hist[256];
  memset(hist, 0, sizeof(hist));
  uint64_t samples = 0;

  for (uint32_t y = 2; y + 2 < srcH; y += 8) {
    const uint16_t *row0 = lin + (size_t)y * srcW;
    const uint16_t *row1 = row0 + srcW;
    const int inRoiY = (y >= roiY0 && y < roiY1);
    for (uint32_t x = 2; x + 2 < srcW; x += 8) {
      const uint32_t r = (rRow ? row1 : row0)[x + rCol];
      const uint32_t b = (bRow ? row1 : row0)[x + bCol];
      const uint32_t g0 = (rRow ? row1 : row0)[x + (rCol ^ 1u)];
      const uint32_t g1 = (bRow ? row1 : row0)[x + (bCol ^ 1u)];
      const uint32_t g = (g0 + g1) >> 1;

      sumR += r;
      sumG += g;
      sumB += b;

      // Neutral mid-tone filter avoids strong color casts from a single large colored subject,
      // while weighting brighter near-neutral surfaces 2x so the illuminant dominates.
      if (g > full / 16u && g < (full * 7u) / 8u &&
          r * 5u >= g * 2u && r * 2u <= g * 5u &&
          b * 5u >= g * 2u && b * 2u <= g * 5u) {
        const uint64_t w = (g >= full / 3u) ? 2u : 1u;
        neutralR += r * w;
        neutralG += g * w;
        neutralB += b * w;
        neutralN += w;
      }

      const uint32_t yEst = (r * 54u + g * 183u + b * 19u) >> 8;
      if (inRoiY && x >= roiX0 && x < roiX1) {
        roiSumY += yEst;
        ++roiN;
      }
      uint32_t bin = (yEst * 255u) / (full ? full : 1u);
      if (bin > 255u) bin = 255u;
      hist[bin]++;
      ++samples;
    }
  }

  float tR = 1.0f, tB = 1.0f, tDig = 1.0f, tMissing = 1.0f;
  const uint64_t useR = (neutralN * 8u >= samples && neutralR > 0) ? neutralR : sumR;
  const uint64_t useG = (neutralN * 8u >= samples && neutralG > 0) ? neutralG : sumG;
  const uint64_t useB = (neutralN * 8u >= samples && neutralB > 0) ? neutralB : sumB;
  if (useR > 0 && useG > 0) tR = (float)useG / (float)useR;
  if (useB > 0 && useG > 0) tB = (float)useG / (float)useB;

  // Retain ~12% of warm indoor lighting ambience so tungsten/warm-LED rooms stay natural,
  // with a subtle portrait warmth calibration (+3.5% R, -3.5% B).
  if (tB > tR * 1.05f) {
    tB = tR + 0.88f * (tB - tR);
  }
  tR *= 1.035f;
  tB *= 0.965f;
  if (tR < 0.65f) tR = 0.65f;
  if (tR > 3.20f) tR = 3.20f;
  if (tB < 0.65f) tB = 0.65f;
  if (tB > 3.20f) tB = 3.20f;

  // Dual-anchor digital gain: aim center portrait ROI at ~0.19 linear full-scale while
  // capping p98 highlights at 0.82 full so the filmic shoulder keeps highlight detail
  // (the previous 1.18 cap pushed p98 into sensor/LUT clipping). The driver AE already
  // protects the raw p99, so this only fine-tunes midtone brightness.
  if (samples > 0) {
    const uint64_t targetRank = samples - samples / 50u; // p98
    uint64_t acc = 0;
    uint32_t p98 = 255u;
    for (uint32_t i = 0; i < 256u; ++i) {
      acc += hist[i];
      if (acc >= targetRank) {
        p98 = i;
        break;
      }
    }
    const float hiCap = (0.82f * 255.0f) / (float)(p98 + 1u);
    float roiGain = 1.0f;
    if (roiN > 0 && roiSumY > 0) {
      const float roiMean = (float)roiSumY / (float)roiN;
      roiGain = (0.19f * (float)full) / roiMean;
    } else {
      roiGain = hiCap;
    }
    tMissing = roiGain;
    const float maxDig = sensorGain >= 8.0f ? 2.15f : 3.00f;
    tDig = roiGain < hiCap ? roiGain : hiCap;
    if (tDig < 0.50f) tDig = 0.50f;
    if (tDig > maxDig) tDig = maxDig;
  }

  if (!awb->initialized) {
    awb->gainR = tR;
    awb->gainB = tB;
    awb->digital = tDig;
    awb->missing = tMissing;
    awb->initialized = 1;
  } else {
    awb->gainR = 0.85f * awb->gainR + 0.15f * tR;
    awb->gainB = 0.85f * awb->gainB + 0.15f * tB;
    awb->digital = 0.85f * awb->digital + 0.15f * tDig;
    awb->missing = 0.85f * awb->missing + 0.15f * tMissing;
  }
}

// Fast low-noise 3x3 bilinear demosaic used at high ISO (no high-pass Laplacian noise boost).
static inline void liuqinIspSampleRgbBilinear(const uint16_t *lin, uint32_t srcW, uint32_t sx, uint32_t sy,
                                             uint32_t effBayer, uint32_t *outR, uint32_t *outG, uint32_t *outB)
{
  const uint16_t *rM1 = lin + (size_t)(sy - 1u) * srcW + sx;
  const uint16_t *r0 = rM1 + srcW;
  const uint16_t *rP1 = r0 + srcW;
  const uint32_t phase = liuqinBayerPhase(effBayer, sy, sx);
  switch (phase) {
  case 0u: // R site
    *outR = r0[0];
    *outG = ((uint32_t)r0[-1] + r0[1] + rM1[0] + rP1[0] + 2u) >> 2;
    *outB = ((uint32_t)rM1[-1] + rM1[1] + rP1[-1] + rP1[1] + 2u) >> 2;
    break;
  case 1u: // G on R-row
    *outR = ((uint32_t)r0[-1] + r0[1] + 1u) >> 1;
    *outG = r0[0];
    *outB = ((uint32_t)rM1[0] + rP1[0] + 1u) >> 1;
    break;
  case 2u: // G on B-row
    *outR = ((uint32_t)rM1[0] + rP1[0] + 1u) >> 1;
    *outG = r0[0];
    *outB = ((uint32_t)r0[-1] + r0[1] + 1u) >> 1;
    break;
  default: // B site
    *outR = ((uint32_t)rM1[-1] + rM1[1] + rP1[-1] + rP1[1] + 2u) >> 2;
    *outG = ((uint32_t)r0[-1] + r0[1] + rM1[0] + rP1[0] + 2u) >> 2;
    *outB = r0[0];
    break;
  }
}

// Sharp 5x5 Malvar-He-Cutler gradient-corrected demosaic used in well-lit scenes.
// Requires 2 <= sx <= srcW-3 and 2 <= sy <= srcH-3.
static inline void liuqinIspSampleRgb(const uint16_t *lin, uint32_t srcW, uint32_t sx, uint32_t sy,
                                     uint32_t effBayer, uint32_t *outR, uint32_t *outG, uint32_t *outB)
{
  const uint16_t *rM2 = lin + (size_t)(sy - 2u) * srcW + sx;
  const uint16_t *rM1 = rM2 + srcW;
  const uint16_t *r0 = rM1 + srcW;
  const uint16_t *rP1 = r0 + srcW;
  const uint16_t *rP2 = rP1 + srcW;
  const int32_t c0 = (int32_t)r0[0];

  const uint32_t phase = liuqinBayerPhase(effBayer, sy, sx);
  int32_t rv, gv, bv;
  switch (phase) {
  case 0u: { // R site
    rv = c0;
    gv = (4 * c0 + 2 * ((int32_t)r0[-1] + r0[1] + rM1[0] + rP1[0]) -
          ((int32_t)r0[-2] + r0[2] + rM2[0] + rP2[0]) + 4) >> 3;
    bv = (12 * c0 + 4 * ((int32_t)rM1[-1] + rM1[1] + rP1[-1] + rP1[1]) -
          3 * ((int32_t)rM2[0] + rP2[0] + r0[-2] + r0[2]) + 8) >> 4;
    break;
  }
  case 1u: { // G on R-row
    const int32_t diag = (int32_t)rM1[-1] + rM1[1] + rP1[-1] + rP1[1];
    rv = (10 * c0 + 8 * ((int32_t)r0[-1] + r0[1]) - 2 * ((int32_t)r0[-2] + r0[2] + diag) +
          ((int32_t)rM2[0] + rP2[0]) + 8) >> 4;
    gv = c0;
    bv = (10 * c0 + 8 * ((int32_t)rM1[0] + rP1[0]) - 2 * ((int32_t)rM2[0] + rP2[0] + diag) +
          ((int32_t)r0[-2] + r0[2]) + 8) >> 4;
    break;
  }
  case 2u: { // G on B-row
    const int32_t diag = (int32_t)rM1[-1] + rM1[1] + rP1[-1] + rP1[1];
    rv = (10 * c0 + 8 * ((int32_t)rM1[0] + rP1[0]) - 2 * ((int32_t)rM2[0] + rP2[0] + diag) +
          ((int32_t)r0[-2] + r0[2]) + 8) >> 4;
    gv = c0;
    bv = (10 * c0 + 8 * ((int32_t)r0[-1] + r0[1]) - 2 * ((int32_t)r0[-2] + r0[2] + diag) +
          ((int32_t)rM2[0] + rP2[0]) + 8) >> 4;
    break;
  }
  default: { // B site
    rv = (12 * c0 + 4 * ((int32_t)rM1[-1] + rM1[1] + rP1[-1] + rP1[1]) -
          3 * ((int32_t)rM2[0] + rP2[0] + r0[-2] + r0[2]) + 8) >> 4;
    gv = (4 * c0 + 2 * ((int32_t)r0[-1] + r0[1] + rM1[0] + rP1[0]) -
          ((int32_t)r0[-2] + r0[2] + rM2[0] + rP2[0]) + 4) >> 3;
    bv = c0;
    break;
  }
  }
  *outR = liuqinIspClampU32(rv, 0u, 1023u);
  *outG = liuqinIspClampU32(gv, 0u, 1023u);
  *outB = liuqinIspClampU32(bv, 0u, 1023u);
}

// Apply AWB scaling, highlight pre-clamp (prevents magenta clipping under high R/B gains),
// row-normalized 3x3 linear CCM, and tone/OETF LUT lookup.
static inline void liuqinIspShadePixelCcm(uint32_t lr, uint32_t lg, uint32_t lb,
                                         uint32_t mulR, uint32_t mulG, uint32_t mulB,
                                         const LiuqinIspCcm *ccm, const uint8_t *lut,
                                         const LiuqinIspPost *post,
                                         uint8_t *r8, uint8_t *g8, uint8_t *b8)
{
  int64_t ar64 = ((int64_t)((lr * mulR) >> 10) * post->ev_q10) >> 10;
  int64_t ag64 = ((int64_t)((lg * mulG) >> 10) * post->ev_q10) >> 10;
  int64_t ab64 = ((int64_t)((lb * mulB) >> 10) * post->ev_q10) >> 10;
  const int32_t ar = liuqinIspClampI32((int32_t)(ar64 > 4095 ? 4095 : ar64), 0, 4095);
  const int32_t ag = liuqinIspClampI32((int32_t)(ag64 > 4095 ? 4095 : ag64), 0, 4095);
  const int32_t ab = liuqinIspClampI32((int32_t)(ab64 > 4095 ? 4095 : ab64), 0, 4095);

  const int32_t cr = liuqinIspClampI32((ccm->rr * ar + ccm->rg * ag + ccm->rb * ab + 128) >> 8, 0, 4095);
  const int32_t cg = liuqinIspClampI32((ccm->gr * ar + ccm->gg * ag + ccm->gb * ab + 128) >> 8, 0, 4095);
  const int32_t cb = liuqinIspClampI32((ccm->br * ar + ccm->bg * ag + ccm->bb * ab + 128) >> 8, 0, 4095);
  int32_t r = post->curve[lut[cr]], g = post->curve[lut[cg]], b = post->curve[lut[cb]];

  // Saturation around BT.709 luma, then hue/luma-preserving gamut mapping: if a
  // saturated highlight would exceed 255 (or go below 0), scale its chroma about
  // luma just enough to fit instead of hard-clipping a channel.
  if (post->saturation_q8 != 256) {
    const int32_t y = (54 * r + 183 * g + 19 * b + 128) >> 8;
    int32_t rr = y + (((r - y) * post->saturation_q8) >> 8);
    int32_t gg = y + (((g - y) * post->saturation_q8) >> 8);
    int32_t bb = y + (((b - y) * post->saturation_q8) >> 8);
    const int32_t maxc = rr > gg ? (rr > bb ? rr : bb) : (gg > bb ? gg : bb);
    const int32_t minc = rr < gg ? (rr < bb ? rr : bb) : (gg < bb ? gg : bb);
    int32_t s = 256;
    if (maxc > 255 && maxc > y) {
      const int32_t lim = ((255 - y) * 256) / (maxc - y);
      if (lim < s) s = lim;
    }
    if (minc < 0 && minc < y) {
      const int32_t lim = (y * 256) / (y - minc);
      if (lim < s) s = lim;
    }
    if (s < 0) s = 0;
    if (s < 256) {
      rr = y + (((rr - y) * s) >> 8);
      gg = y + (((gg - y) * s) >> 8);
      bb = y + (((bb - y) * s) >> 8);
    }
    r = liuqinIspClampI32(rr, 0, 255);
    g = liuqinIspClampI32(gg, 0, 255);
    b = liuqinIspClampI32(bb, 0, 255);
  }
  // Pull over-exposed pixels toward neutral white: with a neutral CCM the AWB channel gains can
  // clip one channel first and tint bright areas red. Blending to the max channel near 255 keeps
  // clipped highlights white instead.
  {
    const int32_t hi = r > g ? (r > b ? r : b) : (g > b ? g : b);
    const int32_t lo = r < g ? (r < b ? r : b) : (g < b ? g : b);
    if (hi > 205 && lo > 170) {
      int32_t t = ((hi - 205) * 256) / 50;
      if (t > 256) t = 256;
      r += ((hi - r) * t) >> 8;
      g += ((hi - g) * t) >> 8;
      b += ((hi - b) * t) >> 8;
    }
  }
  *r8 = (uint8_t)r;
  *g8 = (uint8_t)g;
  *b8 = (uint8_t)b;
}

static inline void liuqinIspShadePixel(uint32_t lr, uint32_t lg, uint32_t lb,
                                      uint32_t mulR, uint32_t mulG, uint32_t mulB,
                                      const uint8_t *lut,
                                      uint8_t *r8, uint8_t *g8, uint8_t *b8)
{
  const LiuqinIspCcm ccm = liuqinIspBuildCcm(0u);
  const LiuqinIspPost identity = liuqinIspIdentityPost();
  liuqinIspShadePixelCcm(lr, lg, lb, mulR, mulG, mulB, &ccm, lut, &identity, r8, g8, b8);
}

typedef struct {
  const uint16_t *lin;
  const uint8_t *lut;
  uint8_t *plane0;
  uint8_t *plane1; // NULL for BGRA, UV plane for 420v
  size_t stride0;
  size_t stride1;
  uint32_t srcW;
  uint32_t srcH;
  uint32_t cropX;
  uint32_t cropY;
  uint32_t cropW;
  uint32_t cropH;
  uint32_t dstW;
  uint32_t dstH;
  uint32_t effBayer;
  uint32_t mulR; // Q10 -> maps linear [0..full*headroom] to LUT [0..4095]
  uint32_t mulG;
  uint32_t mulB;
  LiuqinIspCcm ccm;
  LiuqinIspPost post;
  uint32_t strips;
  int is420v;
  int useBilinear;
} LiuqinIspRenderJob;

static inline void liuqinIspRenderBlocks(const LiuqinIspRenderJob *job, uint32_t by0, uint32_t by1)
{
  const uint32_t dstW = job->dstW;
  const uint32_t dstH = job->dstH;
  const uint32_t minS = job->useBilinear ? 1u : 2u;
  const uint32_t maxSx = job->srcW - 1u - minS;
  const uint32_t maxSy = job->srcH - 1u - minS;
  const uint8_t *lut = job->lut;
  const uint32_t mulR = job->mulR, mulG = job->mulG, mulB = job->mulB;
  const LiuqinIspCcm ccm = job->ccm;
  const LiuqinIspPost post = job->post;
  const int useBilinear = job->useBilinear;
  const uint64_t stepX = ((uint64_t)job->cropW << 20) / dstW;
  const uint64_t stepY = ((uint64_t)job->cropH << 20) / dstH;
  const uint64_t baseX = (uint64_t)job->cropX << 20;
  uint64_t yPos = ((uint64_t)job->cropY << 20) + (uint64_t)(by0 * 2u) * stepY;

  for (uint32_t by = by0; by < by1; ++by) {
    const uint32_t oy0 = by * 2u;
    const uint32_t oy1 = oy0 + 1u;
    uint32_t sy0 = (uint32_t)(yPos >> 20);
    yPos += stepY;
    uint32_t sy1 = (uint32_t)(yPos >> 20);
    yPos += stepY;
    if (sy0 < minS) sy0 = minS; else if (sy0 > maxSy) sy0 = maxSy;
    if (sy1 < minS) sy1 = minS; else if (sy1 > maxSy) sy1 = maxSy;

    uint64_t xPos = baseX;
    if (job->is420v) {
      uint8_t *yRow0 = job->plane0 + (size_t)oy0 * job->stride0;
      uint8_t *yRow1 = job->plane0 + (size_t)oy1 * job->stride0;
      uint8_t *uvRow = job->plane1 + (size_t)by * job->stride1;

      for (uint32_t bx = 0; bx < dstW / 2u; ++bx) {
        const uint32_t ox0 = bx * 2u;
        const uint32_t ox1 = ox0 + 1u;
        uint32_t sx0 = (uint32_t)(xPos >> 20);
        xPos += stepX;
        uint32_t sx1 = (uint32_t)(xPos >> 20);
        xPos += stepX;
        if (sx0 < minS) sx0 = minS; else if (sx0 > maxSx) sx0 = maxSx;
        if (sx1 < minS) sx1 = minS; else if (sx1 > maxSx) sx1 = maxSx;

        uint32_t rSum = 0, gSum = 0, bSum = 0;
        const uint32_t sxs[4] = {sx0, sx1, sx0, sx1};
        const uint32_t sys[4] = {sy0, sy0, sy1, sy1};
        uint8_t yv[4];

        for (unsigned k = 0; k < 4u; ++k) {
          uint32_t lr, lg, lb;
          uint8_t r8, g8, b8;
          if (useBilinear)
            liuqinIspSampleRgbBilinear(job->lin, job->srcW, sxs[k], sys[k], job->effBayer, &lr, &lg, &lb);
          else
            liuqinIspSampleRgb(job->lin, job->srcW, sxs[k], sys[k], job->effBayer, &lr, &lg, &lb);
          liuqinIspShadePixelCcm(lr, lg, lb, mulR, mulG, mulB, &ccm, lut, &post, &r8, &g8, &b8);
          rSum += r8;
          gSum += g8;
          bSum += b8;
          // BT.709 video-range Y [16..235]: 0.182586*R + 0.614231*G + 0.062007*B + 16
          const int32_t yVal = ((47 * (int32_t)r8 + 157 * (int32_t)g8 + 16 * (int32_t)b8 + 128) >> 8) + 16;
          yv[k] = liuqinIspClampU8(yVal, 16, 235);
        }

        yRow0[ox0] = yv[0];
        yRow0[ox1] = yv[1];
        yRow1[ox0] = yv[2];
        yRow1[ox1] = yv[3];

        const int32_t ra = (int32_t)((rSum + 2u) >> 2);
        const int32_t ga = (int32_t)((gSum + 2u) >> 2);
        const int32_t ba = (int32_t)((bSum + 2u) >> 2);
        // BT.709 video-range Cb/Cr [16..240] (zero-sum rows so neutral gray maps cleanly to 128)
        const int32_t cb = ((-26 * ra - 86 * ga + 112 * ba + 128) >> 8) + 128;
        const int32_t cr = ((112 * ra - 102 * ga - 10 * ba + 128) >> 8) + 128;
        uvRow[ox0] = liuqinIspClampU8(cb, 16, 240);
        uvRow[ox1] = liuqinIspClampU8(cr, 16, 240);
      }
    } else {
      uint8_t *row0 = job->plane0 + (size_t)oy0 * job->stride0;
      uint8_t *row1 = job->plane0 + (size_t)oy1 * job->stride0;
      for (uint32_t bx = 0; bx < dstW / 2u; ++bx) {
        const uint32_t ox0 = bx * 2u;
        const uint32_t ox1 = ox0 + 1u;
        uint32_t sx0 = (uint32_t)(xPos >> 20);
        xPos += stepX;
        uint32_t sx1 = (uint32_t)(xPos >> 20);
        xPos += stepX;
        if (sx0 < minS) sx0 = minS; else if (sx0 > maxSx) sx0 = maxSx;
        if (sx1 < minS) sx1 = minS; else if (sx1 > maxSx) sx1 = maxSx;

        const uint32_t sxs[4] = {sx0, sx1, sx0, sx1};
        const uint32_t sys[4] = {sy0, sy0, sy1, sy1};
        uint8_t *dsts[4] = {row0 + ox0 * 4u, row0 + ox1 * 4u, row1 + ox0 * 4u, row1 + ox1 * 4u};
        for (unsigned k = 0; k < 4u; ++k) {
          uint32_t lr, lg, lb;
          uint8_t r8, g8, b8;
          if (useBilinear)
            liuqinIspSampleRgbBilinear(job->lin, job->srcW, sxs[k], sys[k], job->effBayer, &lr, &lg, &lb);
          else
            liuqinIspSampleRgb(job->lin, job->srcW, sxs[k], sys[k], job->effBayer, &lr, &lg, &lb);
          liuqinIspShadePixelCcm(lr, lg, lb, mulR, mulG, mulB, &ccm, lut, &post, &r8, &g8, &b8);
          dsts[k][0] = b8;
          dsts[k][1] = g8;
          dsts[k][2] = r8;
          dsts[k][3] = 255u;
        }
      }
    }
  }
}

#ifdef __APPLE__
static inline void liuqinIspRenderStrip(void *ctx, size_t idx)
{
  const LiuqinIspRenderJob *job = (const LiuqinIspRenderJob *)ctx;
  const uint32_t totalBlocks = job->dstH / 2u;
  const uint32_t by0 = (uint32_t)((uint64_t)idx * totalBlocks / job->strips);
  const uint32_t by1 = (uint32_t)((uint64_t)(idx + 1u) * totalBlocks / job->strips);
  liuqinIspRenderBlocks(job, by0, by1);
}
#endif

// ----------------------------------------------------------------------------- 2D + 3D Denoise (420v)

typedef struct {
  const uint8_t *tmpY;
  const uint8_t *tmpUV;
  uint8_t *prevY;
  uint8_t *prevUV;
  uint8_t *dstY;
  uint8_t *dstUV;
  size_t strideY;
  size_t strideUV;
  uint32_t dstW;
  uint32_t dstH;
  int32_t ySpatialThresh;
  int32_t uvSpatialThresh;
  int32_t uvLumaGate;
  int32_t blkThresh;     // coherent 2x2 sum shift cutoff (tight -> zero ghosting)
  int32_t blkKnee;       // coherent 2x2 noise deadzone
  int32_t sadThresh;     // 2x2 SAD cutoff
  int32_t pixThresh;     // single-pixel luma hard cutoff
  int32_t uvTempThresh;  // chroma temporal diff cutoff
  int32_t yMaxAlpha;     // conservative <= 128 (0.50) -> fast decay, zero smear
  int32_t uvMaxAlpha;    // conservative <= 144 (0.56)
  int32_t yBlkSlope;     // Q8: (yMaxAlpha << 8) / (blkThresh - blkKnee)
  int32_t uvBlkSlope;    // Q8: (uvMaxAlpha << 8) / (blkThresh - blkKnee)
  int prevValid;
  uint32_t strips;
} LiuqinIspDenoiseJob;

static inline int32_t liuqinIspAbsI32(int32_t v)
{
  return v < 0 ? -v : v;
}

// Branchless 13-tap 5x5 diamond edge-preserving Sigma luma filter (hits independent Bayer quads
// at distance 2 for clean single-frame denoise with zero temporal ghosting and crisp edges).
static inline int32_t liuqinIspSigmaY5(const uint8_t *srcM2, const uint8_t *srcM1, const uint8_t *src,
                                      const uint8_t *srcP1, const uint8_t *srcP2,
                                      uint32_t x, int32_t thresh, const uint16_t recip[21])
{
  const int32_t c = src[x];
  int32_t sum = c * 4;
  int32_t wSum = 4;
  int32_t n, m;
  n = src[x - 1u];   m = (liuqinIspAbsI32(n - c) <= thresh); sum += m ? (n << 1) : 0; wSum += (m << 1);
  n = src[x + 1u];   m = (liuqinIspAbsI32(n - c) <= thresh); sum += m ? (n << 1) : 0; wSum += (m << 1);
  n = srcM1[x];      m = (liuqinIspAbsI32(n - c) <= thresh); sum += m ? (n << 1) : 0; wSum += (m << 1);
  n = srcP1[x];      m = (liuqinIspAbsI32(n - c) <= thresh); sum += m ? (n << 1) : 0; wSum += (m << 1);
  n = srcM1[x - 1u]; m = (liuqinIspAbsI32(n - c) <= thresh); sum += m ? n : 0;        wSum += m;
  n = srcM1[x + 1u]; m = (liuqinIspAbsI32(n - c) <= thresh); sum += m ? n : 0;        wSum += m;
  n = srcP1[x - 1u]; m = (liuqinIspAbsI32(n - c) <= thresh); sum += m ? n : 0;        wSum += m;
  n = srcP1[x + 1u]; m = (liuqinIspAbsI32(n - c) <= thresh); sum += m ? n : 0;        wSum += m;
  n = src[x - 2u];   m = (liuqinIspAbsI32(n - c) <= thresh); sum += m ? n : 0;        wSum += m;
  n = src[x + 2u];   m = (liuqinIspAbsI32(n - c) <= thresh); sum += m ? n : 0;        wSum += m;
  n = srcM2[x];      m = (liuqinIspAbsI32(n - c) <= thresh); sum += m ? n : 0;        wSum += m;
  n = srcP2[x];      m = (liuqinIspAbsI32(n - c) <= thresh); sum += m ? n : 0;        wSum += m;
  return (sum * (int32_t)recip[wSum] + 16384) >> 15;
}

static inline void liuqinIspDenoiseBlocks(const LiuqinIspDenoiseJob *job, uint32_t by0, uint32_t by1)
{
  // Q15 reciprocals for 13-tap 5x5 diamond weight sums in [1..20].
  static const uint16_t kRecipQ15[21] = {
      0,    32768, 16384, 10923, 8192, 6554, 5461, 4681, 4096, 3641, 3277,
      2979, 2731,  2521,  2341,  2185, 2048, 1928, 1820, 1725, 1638,
  };
  const uint32_t w = job->dstW;
  const uint32_t h = job->dstH;
  const uint32_t uvW = w / 2u;
  const uint32_t uvH = h / 2u;
  const int32_t ySpT = job->ySpatialThresh;
  const int32_t uvSpT = job->uvSpatialThresh;
  const int32_t uvYG = job->uvLumaGate;
  const int32_t blkT = job->blkThresh;
  const int32_t blkK = job->blkKnee;
  const int32_t sadT = job->sadThresh;
  const int32_t pixT = job->pixThresh;
  const int32_t uvTmT = job->uvTempThresh;
  const int32_t yMaxA = job->yMaxAlpha;
  const int32_t uvMaxA = job->uvMaxAlpha;
  const int32_t ySlope = job->yBlkSlope;
  const int32_t uvSlope = job->uvBlkSlope;
  const int prevValid = job->prevValid;

  for (uint32_t by = by0; by < by1; ++by) {
    const uint32_t oy0 = by * 2u;
    const uint32_t oy1 = oy0 + 1u;
    const uint8_t *s0 = job->tmpY + (size_t)oy0 * w;
    const uint8_t *s1 = s0 + w;
    const uint8_t *s0M1 = (oy0 > 0u) ? (s0 - w) : s0;
    const uint8_t *s0M2 = (oy0 > 1u) ? (s0 - (size_t)2u * w) : s0M1;
    const uint8_t *s1P1 = (oy1 + 1u < h) ? (s1 + w) : s1;
    const uint8_t *s1P2 = (oy1 + 2u < h) ? (s1 + (size_t)2u * w) : s1P1;
    uint8_t *pY0 = job->prevY + (size_t)oy0 * w;
    uint8_t *pY1 = pY0 + w;
    uint8_t *dY0 = job->dstY + (size_t)oy0 * job->strideY;
    uint8_t *dY1 = job->dstY + (size_t)oy1 * job->strideY;

    const uint8_t *uv0 = job->tmpUV + (size_t)by * w;
    const uint8_t *uvM1 = (by > 0u) ? (uv0 - w) : uv0;
    const uint8_t *uvP1 = (by + 1u < uvH) ? (uv0 + w) : uv0;
    const uint8_t *uvM2 = (by > 1u) ? (uv0 - (size_t)2u * w) : uvM1;
    const uint8_t *uvP2 = (by + 2u < uvH) ? (uv0 + (size_t)2u * w) : uvP1;
    const uint8_t *yM1 = (by > 0u) ? (s0 - (size_t)2u * w) : s0;
    const uint8_t *yP1 = (by + 1u < uvH) ? (s0 + (size_t)2u * w) : s0;
    const uint8_t *yM2 = (by > 1u) ? (s0 - (size_t)4u * w) : yM1;
    const uint8_t *yP2 = (by + 2u < uvH) ? (s0 + (size_t)4u * w) : yP1;
    uint8_t *prevUv = job->prevUV + (size_t)by * w;
    uint8_t *dstUv = job->dstUV + (size_t)by * job->strideUV;

    const int innerY0 = (oy0 >= 2u && oy0 + 2u < h);
    const int innerY1 = (oy1 >= 2u && oy1 + 2u < h);
    const int innerUvY = (by >= 2u && by + 2u < uvH);

    for (uint32_t bx = 0; bx < uvW; ++bx) {
      const uint32_t ox0 = bx * 2u;
      const uint32_t ox1 = ox0 + 1u;

      // 1) Branchless 13-tap 5x5 diamond 2D spatial Sigma denoise for the 2x2 luma block (zero ghosting).
      const int32_t y00 = (innerY0 && ox0 >= 2u && ox0 + 2u < w)
                              ? liuqinIspSigmaY5(s0M2, s0M1, s0, s1, s1P1, ox0, ySpT, kRecipQ15)
                              : s0[ox0];
      const int32_t y01 = (innerY0 && ox1 >= 2u && ox1 + 2u < w)
                              ? liuqinIspSigmaY5(s0M2, s0M1, s0, s1, s1P1, ox1, ySpT, kRecipQ15)
                              : s0[ox1];
      const int32_t y10 = (innerY1 && ox0 >= 2u && ox0 + 2u < w)
                              ? liuqinIspSigmaY5(s0M1, s0, s1, s1P1, s1P2, ox0, ySpT, kRecipQ15)
                              : s1[ox0];
      const int32_t y11 = (innerY1 && ox1 >= 2u && ox1 + 2u < w)
                              ? liuqinIspSigmaY5(s0M1, s0, s1, s1P1, s1P2, ox1, ySpT, kRecipQ15)
                              : s1[ox1];

      // 2) Branchless 13-tap 5x5 diamond luma-gated spatial denoise on half-res UV (10x10 full-res reach).
      const int32_t cCb = uv0[ox0];
      const int32_t cCr = uv0[ox1];
      const int32_t yc = s0[ox0];
      int32_t cb2d = cCb;
      int32_t cr2d = cCr;
      if (innerUvY && bx >= 2u && bx + 2u < uvW) {
        int32_t sumCb = cCb * 4, sumCr = cCr * 4, wSum = 4;
        // 12 diamond neighbors: 4 axial dist-1 (w=2), 4 diagonal dist-1 (w=1), 4 axial dist-2 (w=1).
        const uint8_t *uPtrs[12] = {
            uv0 + ox0 - 2u,  uv0 + ox0 + 2u,  uvM1 + ox0,      uvP1 + ox0,
            uvM1 + ox0 - 2u, uvM1 + ox0 + 2u, uvP1 + ox0 - 2u, uvP1 + ox0 + 2u,
            uv0 + ox0 - 4u,  uv0 + ox0 + 4u,  uvM2 + ox0,      uvP2 + ox0,
        };
        const uint8_t yVals[12] = {
            s0[ox0 - 2u],  s0[ox0 + 2u],  yM1[ox0],      yP1[ox0],
            yM1[ox0 - 2u], yM1[ox0 + 2u], yP1[ox0 - 2u], yP1[ox0 + 2u],
            s0[ox0 - 4u],  s0[ox0 + 4u],  yM2[ox0],      yP2[ox0],
        };
        static const int32_t kDW[12] = {2, 2, 2, 2, 1, 1, 1, 1, 1, 1, 1, 1};
        for (int i = 0; i < 12; ++i) {
          const int32_t nCb = uPtrs[i][0];
          const int32_t nCr = uPtrs[i][1];
          const int32_t ok = (int32_t)(liuqinIspAbsI32(nCb - cCb) <= uvSpT) &
                             (int32_t)(liuqinIspAbsI32(nCr - cCr) <= uvSpT) &
                             (int32_t)(liuqinIspAbsI32((int32_t)yVals[i] - yc) <= uvYG);
          const int32_t wt = ok ? kDW[i] : 0;
          sumCb += nCb * wt;
          sumCr += nCr * wt;
          wSum += wt;
        }
        const int32_t inv = (int32_t)kRecipQ15[wSum];
        cb2d = (sumCb * inv + 16384) >> 15;
        cr2d = (sumCr * inv + 16384) >> 15;
      }

      // 3) Coherent 2x2 block motion detector -> ghost-free temporal 3DNR for Y and UV.
      int32_t out00 = y00, out01 = y01, out10 = y10, out11 = y11;
      int32_t cbOut = cb2d, crOut = cr2d;
      if (prevValid) {
        const int32_t q00 = pY0[ox0], q01 = pY0[ox1], q10 = pY1[ox0], q11 = pY1[ox1];
        const int32_t d00 = liuqinIspAbsI32(y00 - q00);
        const int32_t d01 = liuqinIspAbsI32(y01 - q01);
        const int32_t d10 = liuqinIspAbsI32(y10 - q10);
        const int32_t d11 = liuqinIspAbsI32(y11 - q11);
        const int32_t sad = d00 + d01 + d10 + d11;
        const int32_t sumDiff = liuqinIspAbsI32((y00 + y01 + y10 + y11) - (q00 + q01 + q10 + q11));
        if (sumDiff < blkT && sad < sadT) {
          const int32_t aY = (sumDiff <= blkK) ? yMaxA : (((blkT - sumDiff) * ySlope) >> 8);
          if (d00 < pixT) out00 = ((256 - aY) * y00 + aY * q00 + 128) >> 8;
          if (d01 < pixT) out01 = ((256 - aY) * y01 + aY * q01 + 128) >> 8;
          if (d10 < pixT) out10 = ((256 - aY) * y10 + aY * q10 + 128) >> 8;
          if (d11 < pixT) out11 = ((256 - aY) * y11 + aY * q11 + 128) >> 8;

          const int32_t pCb = prevUv[ox0];
          const int32_t pCr = prevUv[ox1];
          const int32_t dCb = liuqinIspAbsI32(cb2d - pCb);
          const int32_t dCr = liuqinIspAbsI32(cr2d - pCr);
          const int32_t dC = dCb > dCr ? dCb : dCr;
          if (dC < uvTmT) {
            const int32_t aU = (sumDiff <= blkK) ? uvMaxA : (((blkT - sumDiff) * uvSlope) >> 8);
            cbOut = ((256 - aU) * cb2d + aU * pCb + 128) >> 8;
            crOut = ((256 - aU) * cr2d + aU * pCr + 128) >> 8;
          }
        }
      }

      const uint8_t c00 = liuqinIspClampU8(out00, 16, 235);
      const uint8_t c01 = liuqinIspClampU8(out01, 16, 235);
      const uint8_t c10 = liuqinIspClampU8(out10, 16, 235);
      const uint8_t c11 = liuqinIspClampU8(out11, 16, 235);
      pY0[ox0] = c00; pY0[ox1] = c01; pY1[ox0] = c10; pY1[ox1] = c11;
      dY0[ox0] = c00; dY0[ox1] = c01; dY1[ox0] = c10; dY1[ox1] = c11;

      const uint8_t cbClamped = liuqinIspClampU8(cbOut, 16, 240);
      const uint8_t crClamped = liuqinIspClampU8(crOut, 16, 240);
      prevUv[ox0] = cbClamped;
      prevUv[ox1] = crClamped;
      dstUv[ox0] = cbClamped;
      dstUv[ox1] = crClamped;
    }
  }
}

#ifdef __APPLE__
static inline void liuqinIspDenoiseStrip(void *ctx, size_t idx)
{
  const LiuqinIspDenoiseJob *job = (const LiuqinIspDenoiseJob *)ctx;
  const uint32_t totalBlocks = job->dstH / 2u;
  const uint32_t by0 = (uint32_t)((uint64_t)idx * totalBlocks / job->strips);
  const uint32_t by1 = (uint32_t)((uint64_t)(idx + 1u) * totalBlocks / job->strips);
  liuqinIspDenoiseBlocks(job, by0, by1);
}
#endif

// Render a MIPI RAW10 frame into 420v (is420v=1) or 32BGRA (is420v=0) with gain-adaptive
// demosaic, CCM, and optional 2D+3D denoise (when is420v=1 and dn != NULL).
static inline int liuqinIspRenderCore(const uint8_t *raw, size_t rawBytes,
                                     uint32_t srcW, uint32_t srcH, uint32_t srcStride,
                                     uint32_t bayer, uint32_t black, int flipX, int flipY,
                                     LiuqinIspCcm baseCcm,
                                     const LiuqinIspShadingTable *table, uint32_t exposure,
                                     const LiuqinIspTuning *tuning,
                                     uint16_t *lin, size_t linCount,
                                     LiuqinIspAwbState *awb,
                                     float sensorGain,
                                     LiuqinIspDenoiseBuf *dn,
                                     int is420v,
                                     uint8_t *plane0, size_t stride0,
                                     uint8_t *plane1, size_t stride1,
                                     uint32_t dstW, uint32_t dstH)
{
  if (!raw || !lin || !awb || !plane0 || bayer > 3u || black >= 1023u) return -1;
  if (srcW < 8 || srcH < 8 || (srcW & 3u) || (srcH & 1u)) return -1;
  if (srcStride < (uint64_t)(srcW / 4u) * 5u) return -1;
  if ((uint64_t)srcStride * srcH > rawBytes) return -1;
  if ((uint64_t)srcW * srcH > linCount) return -1;
  if (dstW < 4 || dstH < 4 || (dstW & 1u) || (dstH & 1u)) return -1;
  if (is420v) {
    if (!plane1 || stride0 < dstW || stride1 < dstW) return -1;
  } else {
    if (stride0 < (uint64_t)dstW * 4u) return -1;
  }
  if (!isfinite(sensorGain) || sensorGain < 1.0f) sensorGain = 1.0f;
  if (sensorGain > 64.0f) sensorGain = 64.0f;
  if (awb->initialized && (!isfinite(awb->gainR) || !isfinite(awb->gainB) || !isfinite(awb->digital) ||
                           awb->gainR <= 0.0f || awb->gainB <= 0.0f || awb->digital <= 0.0f ||
                           awb->gainR > 16.0f || awb->gainB > 16.0f || awb->digital > 16.0f)) {
    awb->initialized = 0;
  }

  uint32_t cropX = 0, cropY = 0, cropW = 0, cropH = 0;
  if (liuqinIspCropRect(srcW, srcH, dstW, dstH, &cropX, &cropY, &cropW, &cropH) != 0) return -1;

  LiuqinIspShading shading;
  const int shaded = table && table->gains &&
                     liuqinIspShadingPrepare(table, flipX, flipY, srcW, srcH, sensorGain, exposure, awb, &shading);

  const uint32_t strips = 6u;
  const uint32_t effBayer = (bayer ^ (flipX ? 1u : 0u) ^ (flipY ? 2u : 0u)) & 3u;
  LiuqinIspUnpackJob ujob = {raw, lin, srcW, srcH, srcStride, black, flipX, flipY, effBayer,
                            shaded ? &shading : NULL, strips};
#ifdef __APPLE__
  dispatch_apply_f(strips, dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), &ujob, liuqinIspUnpackStrip);
#else
  liuqinIspUnpackRows(&ujob, 0, srcH);
#endif

  liuqinIspUpdateAwb(lin, srcW, srcH, effBayer, black, sensorGain, awb);

  // Manual white balance trims the AWB gains: row 1 trades red against blue (manual mode only),
  // row 2 trades red against green (always available as a tint trim).
  float wbR = 1.0f, wbG = 1.0f, wbB = 1.0f;
  if (tuning) {
    const bool manual = isfinite(tuning->wb_auto) && tuning->wb_auto < 0.5f;
    float rb = (manual && isfinite(tuning->wb_balance)) ? tuning->wb_balance : 0.0f;
    float gr = isfinite(tuning->wb_green_red) ? tuning->wb_green_red : 0.0f;
    if (rb < -1.0f) rb = -1.0f;
    if (rb > 1.0f) rb = 1.0f;
    if (gr < -1.0f) gr = -1.0f;
    if (gr > 1.0f) gr = 1.0f;
    if (rb != 0.0f || gr != 0.0f) {
      const float k = 0.75f;
      wbR = exp2f(k * (rb + gr));
      wbG = exp2f(-k * gr);
      wbB = exp2f(-k * rb);
    }
  }

  // Map effective total gain (analogue * digital) into noiseLevel [0..256].
  const float effGain = sensorGain * awb->digital;
  uint32_t noiseLevel = 0u;
  if (effGain > 2.0f) {
    float norm = (effGain - 2.0f) / 12.0f; // ramps smoothly from 2x to 14x
    if (norm > 1.0f) norm = 1.0f;
    noiseLevel = (uint32_t)lrintf(norm * 256.0f);
  }

  const int runDenoise = (is420v && dn != NULL && noiseLevel > 0u && liuqinIspDenoiseEnsure(dn, dstW, dstH) == 0);
  if (dn && !runDenoise) {
    // Keep temporal history invalidated whenever denoise is bypassed or format is BGRA.
    dn->prevValid = 0;
  }

  const float scale = (4095.0f * 1024.0f) / (LIUQIN_ISP_LUT_HEADROOM * (float)(1023u - black));
  const uint32_t mulR = liuqinIspClampU32((int32_t)lrintf(awb->gainR * awb->digital * wbR * scale), 1u, 1u << 20);
  const uint32_t mulG = liuqinIspClampU32((int32_t)lrintf(awb->digital * wbG * scale), 1u, 1u << 20);
  const uint32_t mulB = liuqinIspClampU32((int32_t)lrintf(awb->gainB * awb->digital * wbB * scale), 1u, 1u << 20);

  uint8_t *rPlane0 = runDenoise ? dn->tmpY : plane0;
  uint8_t *rPlane1 = runDenoise ? dn->tmpUV : plane1;
  const size_t rStride0 = runDenoise ? (size_t)dstW : stride0;
  const size_t rStride1 = runDenoise ? (size_t)dstW : stride1;

  LiuqinIspRenderJob rjob = {
      lin,    liuqinIspToneLut4096(), rPlane0, rPlane1, rStride0, rStride1,
      srcW,   srcH,                  cropX,   cropY,   cropW,    cropH,
      dstW,   dstH,                  effBayer,
      mulR,   mulG,                  mulB,    liuqinIspAdaptCcm(baseCcm, noiseLevel),
      liuqinIspPostFromTuning(tuning), strips, is420v, noiseLevel >= 96u ? 1 : 0,
  };
#ifdef __APPLE__
  const uint32_t totalBlocks = dstH / 2u;
  const uint32_t rStrips = totalBlocks < strips ? totalBlocks : strips;
  rjob.strips = rStrips;
  dispatch_apply_f(rStrips, dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), &rjob, liuqinIspRenderStrip);
#else
  liuqinIspRenderBlocks(&rjob, 0, dstH / 2u);
#endif

  if (runDenoise) {
    const int32_t nl = (int32_t)noiseLevel;
    const int32_t ySpT = 6 + ((18 * nl) >> 8);
    const int32_t uvSpT = 10 + ((26 * nl) >> 8);
    const int32_t uvYG = 16 + ((24 * nl) >> 8);
    // Coherent 2x2 block motion detector + conservative temporal cap (<=0.50) eliminates ghosting.
    const int32_t blkT = 16 + ((20 * nl) >> 8);  // max 36 across 4 px (~9 avg shift -> 0 alpha)
    const int32_t blkK = blkT / 3;               // max 12 (~3 avg shift noise floor)
    const int32_t sadT = 20 + ((28 * nl) >> 8);  // max 48 across 4 px (~12 avg |diff|)
    const int32_t pixT = 10 + ((8 * nl) >> 8);   // max 18 single-pixel cutoff
    const int32_t uvTmT = 10 + ((10 * nl) >> 8); // max 20 chroma diff cutoff
    const int32_t yMaxA = (128 * nl) >> 8;       // <= 0.50 temporal cap (fast 2-3 frame settle)
    const int32_t uvMaxA = (144 * nl) >> 8;      // <= 0.56 temporal cap
    const int32_t ySlope = (yMaxA << 8) / (blkT - blkK);
    const int32_t uvSlope = (uvMaxA << 8) / (blkT - blkK);

    LiuqinIspDenoiseJob djob = {
        dn->tmpY, dn->tmpUV, dn->prevY, dn->prevUV, plane0, plane1,
        stride0,  stride1,   dstW,      dstH,
        ySpT,     uvSpT,     uvYG,      blkT,       blkK,   sadT,   pixT, uvTmT,
        yMaxA,    uvMaxA,    ySlope,    uvSlope,    dn->prevValid, strips,
    };
#ifdef __APPLE__
    djob.strips = rStrips;
    dispatch_apply_f(rStrips, dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), &djob, liuqinIspDenoiseStrip);
#else
    liuqinIspDenoiseBlocks(&djob, 0, dstH / 2u);
#endif
    dn->prevValid = 1;
  }
  return 0;
}

static inline int liuqinIspRenderEx(const uint8_t *raw, size_t rawBytes,
                                   uint32_t srcW, uint32_t srcH, uint32_t srcStride,
                                   uint32_t bayer, uint32_t black, int rotate180,
                                   uint16_t *lin, size_t linCount,
                                   LiuqinIspAwbState *awb,
                                   float sensorGain,
                                   LiuqinIspDenoiseBuf *dn,
                                   int is420v,
                                   uint8_t *plane0, size_t stride0,
                                   uint8_t *plane1, size_t stride1,
                                   uint32_t dstW, uint32_t dstH)
{
  const LiuqinIspCcm baseCcm = LIUQIN_ISP_DEFAULT_CCM;
  const int flip = rotate180 ? 1 : 0;
  return liuqinIspRenderCore(raw, rawBytes, srcW, srcH, srcStride, bayer, black, flip, flip, baseCcm, NULL, 0u,
                            NULL, lin, linCount, awb, sensorGain, dn, is420v, plane0, stride0, plane1, stride1, dstW, dstH);
}

static inline int liuqinIspRenderSensorTuned(uint32_t sensor,
                                             const uint8_t *raw, size_t rawBytes,
                                             uint32_t srcW, uint32_t srcH, uint32_t srcStride,
                                             uint32_t bayer, uint32_t black,
                                             uint16_t *lin, size_t linCount,
                                             LiuqinIspAwbState *awb,
                                             float sensorGain, uint32_t exposure,
                                             LiuqinIspDenoiseBuf *dn,
                                             int is420v,
                                             uint8_t *plane0, size_t stride0,
                                             uint8_t *plane1, size_t stride1,
                                             uint32_t dstW, uint32_t dstH,
                                             const LiuqinIspTuning *tuning)
{
  const LiuqinIspSensorParams *sp = liuqinIspSensorParams(sensor);
  if (!sp) return -1;
  const int publicFlip = (tuning && isfinite(tuning->flip_h)) ? (tuning->flip_h >= 0.5f ? 1 : 0) : sp->flipH;
  const int flipX = (sp->rotate180 ? 1 : 0) ^ (publicFlip ? 1 : 0);
  const int flipY = sp->rotate180 ? 1 : 0;
  return liuqinIspRenderCore(raw, rawBytes, srcW, srcH, srcStride, bayer, black, flipX, flipY, sp->ccm,
                            sp->shading.gains ? &sp->shading : NULL, exposure, tuning,
                            lin, linCount, awb, sensorGain, dn, is420v, plane0, stride0, plane1, stride1, dstW, dstH);
}

// Explicit-flip entry point for the user-space RAW ISP: the camera app decides the flips from
// its rear-vertical-flip and horizontal-mirror toggles, identical to the Virtual UVC path.
static inline int liuqinIspRenderSensorEx(uint32_t sensor,
                                          const uint8_t *raw, size_t rawBytes,
                                          uint32_t srcW, uint32_t srcH, uint32_t srcStride,
                                          uint32_t bayer, uint32_t black,
                                          int flipX, int flipY,
                                          uint16_t *lin, size_t linCount,
                                          LiuqinIspAwbState *awb,
                                          float sensorGain, uint32_t exposure,
                                          LiuqinIspDenoiseBuf *dn,
                                          int is420v,
                                          uint8_t *plane0, size_t stride0,
                                          uint8_t *plane1, size_t stride1,
                                          uint32_t dstW, uint32_t dstH,
                                          const LiuqinIspTuning *tuning)
{
  if (!liuqinIspSensorParams(sensor)) return -1;
  const LiuqinIspCcm baseCcm = LIUQIN_ISP_DEFAULT_CCM;
  return liuqinIspRenderCore(raw, rawBytes, srcW, srcH, srcStride, bayer, black,
                            flipX ? 1 : 0, flipY ? 1 : 0, baseCcm, NULL,
                            exposure, tuning, lin, linCount, awb, sensorGain, dn, is420v,
                            plane0, stride0, plane1, stride1, dstW, dstH);
}

static inline int liuqinIspRenderSensor(uint32_t sensor,
                                       const uint8_t *raw, size_t rawBytes,
                                       uint32_t srcW, uint32_t srcH, uint32_t srcStride,
                                       uint32_t bayer, uint32_t black,
                                       uint16_t *lin, size_t linCount,
                                       LiuqinIspAwbState *awb,
                                       float sensorGain, uint32_t exposure,
                                       LiuqinIspDenoiseBuf *dn,
                                       int is420v,
                                       uint8_t *plane0, size_t stride0,
                                       uint8_t *plane1, size_t stride1,
                                       uint32_t dstW, uint32_t dstH)
{
  return liuqinIspRenderSensorTuned(sensor, raw, rawBytes, srcW, srcH, srcStride, bayer, black,
                                    lin, linCount, awb, sensorGain, exposure, dn, is420v,
                                    plane0, stride0, plane1, stride1, dstW, dstH, NULL);
}

static inline int liuqinIspRender(const uint8_t *raw, size_t rawBytes,
                                 uint32_t srcW, uint32_t srcH, uint32_t srcStride,
                                 uint32_t bayer, uint32_t black, int rotate180,
                                 uint16_t *lin, size_t linCount,
                                 LiuqinIspAwbState *awb,
                                 int is420v,
                                 uint8_t *plane0, size_t stride0,
                                 uint8_t *plane1, size_t stride1,
                                 uint32_t dstW, uint32_t dstH)
{
  return liuqinIspRenderEx(raw, rawBytes, srcW, srcH, srcStride, bayer, black, rotate180,
                          lin, linCount, awb, 1.0f, NULL, is420v, plane0, stride0, plane1, stride1, dstW, dstH);
}
