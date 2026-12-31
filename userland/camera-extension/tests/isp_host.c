// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host tests for the liuqin rear S5KJN1 RAW10 ISP (unpack, 5x5 Malvar-He-Cutler demosaic,
// neutral row-normalized 3x3 CCM, filmic tone LUT, warm-preserving AWB, 180-deg flip, 420v/BGRA, bounds).
#include "LiuqinCameraFrame.h"
#include "LiuqinCameraIsp.h"

#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

static void pack_raw10_row(uint8_t *dst, const uint16_t *px, uint32_t width)
{
  for (uint32_t x = 0; x < width; x += 4u) {
    uint8_t *g = dst + (size_t)(x / 4u) * 5u;
    g[0] = (uint8_t)(px[x + 0] >> 2);
    g[1] = (uint8_t)(px[x + 1] >> 2);
    g[2] = (uint8_t)(px[x + 2] >> 2);
    g[3] = (uint8_t)(px[x + 3] >> 2);
    g[4] = (uint8_t)((px[x + 0] & 3u) | ((px[x + 1] & 3u) << 2) |
                     ((px[x + 2] & 3u) << 4) | ((px[x + 3] & 3u) << 6));
  }
}

static void fill_bggr_color(uint8_t *raw, uint32_t w, uint32_t h, uint32_t stride,
                            uint16_t rVal, uint16_t gVal, uint16_t bVal)
{
  uint16_t *row = (uint16_t *)malloc((size_t)w * sizeof(uint16_t));
  assert(row != NULL);
  for (uint32_t y = 0; y < h; ++y) {
    for (uint32_t x = 0; x < w; ++x) {
      // BGGR: (0,0)=B, (0,1)=G, (1,0)=G, (1,1)=R
      if ((y & 1u) == 0u)
        row[x] = (x & 1u) == 0u ? bVal : gVal;
      else
        row[x] = (x & 1u) == 0u ? gVal : rVal;
    }
    pack_raw10_row(raw + (size_t)y * stride, row, w);
  }
  free(row);
}

static void test_ccm_and_tone_lut_invariants(void)
{
  // Every CCM row must sum strictly to 256 so neutral gray has zero color shift.
  assert(LIUQIN_CCM_RR + LIUQIN_CCM_RG + LIUQIN_CCM_RB == 256);
  assert(LIUQIN_CCM_GR + LIUQIN_CCM_GG + LIUQIN_CCM_GB == 256);
  assert(LIUQIN_CCM_BR + LIUQIN_CCM_BG + LIUQIN_CCM_BB == 256);

  const uint8_t *lut = liuqinIspToneLut4096();
  assert(lut[0] == 0);
  assert(lut[4095] == 255);
  for (unsigned i = 1; i < 4096u; ++i) {
    assert(lut[i] >= lut[i - 1u]);
  }

  // Every adaptive CCM level (including out-of-range inputs clamped to 256) must preserve exact row sum == 256.
  for (uint32_t nl = 0; nl <= 256u; nl += 32u) {
    LiuqinIspCcm m = liuqinIspBuildCcm(nl);
    assert(m.rr + m.rg + m.rb == 256);
    assert(m.gr + m.gg + m.gb == 256);
    assert(m.br + m.bg + m.bb == 256);
  }
  const LiuqinIspCcm neutral = liuqinIspBuildCcm(0u);
  assert(neutral.rr == 256 && neutral.rg == 0 && neutral.rb == 0);
  assert(neutral.gr == 0 && neutral.gg == 256 && neutral.gb == 0);
  assert(neutral.br == 0 && neutral.bg == 0 && neutral.bb == 256);
  const LiuqinIspCcm mMax = liuqinIspBuildCcm(256u);
  const LiuqinIspCcm mClamped = liuqinIspBuildCcm(500u);
  assert(mClamped.rr == mMax.rr && mClamped.rg == mMax.rg && mClamped.rb == mMax.rb);
  assert(mClamped.gr == mMax.gr && mClamped.gg == mMax.gg && mClamped.gb == mMax.gb);
  assert(mClamped.br == mMax.br && mClamped.bg == mMax.bg && mClamped.bb == mMax.bb);

  // BT.709 video-range Cb/Cr conversion must map neutral gray (R == G == B) to exact 128/128.
  {
    uint16_t lin[16 * 16];
    for (size_t i = 0; i < 256; ++i) lin[i] = 400u;
    uint8_t yBuf[8 * 8] = {0};
    uint8_t uvBuf[8 * 4] = {0};
    LiuqinIspRenderJob job = {
        lin, lut, yBuf, uvBuf, 8u, 8u,
        16u, 16u, 0u, 0u, 16u, 16u,
        8u, 8u, 3u,
        3215u, 3215u, 3215u, liuqinIspBuildCcm(0u),
        liuqinIspPostFromTuning(NULL),
        1u, 1, 0,
    };
    liuqinIspRenderBlocks(&job, 0u, 4u);
    assert(uvBuf[0] == 128u && uvBuf[1] == 128u);
    assert(uvBuf[2 * 8 + 4] == 128u && uvBuf[2 * 8 + 5] == 128u);
  }

  // Exact neutral invariance through liuqinIspShadePixel with equal gains.
  for (uint32_t v = 0; v <= 959u; v += 37u) {
    uint8_t r8 = 0, g8 = 0, b8 = 0;
    liuqinIspShadePixel(v, v, v, 3215u, 3215u, 3215u, lut, &r8, &g8, &b8);
    assert(r8 == g8 && g8 == b8);
  }

  // Highlight clip protection: saturated sensor white under strong indoor AWB gains
  // must stay near-white (no magenta dip on G).
  uint8_t hr = 0, hg = 0, hb = 0;
  liuqinIspShadePixel(959u, 959u, 959u, 5200u, 3900u, 7800u, lut, &hr, &hg, &hb);
  assert(hr == 255u && hb == 255u && hg >= 230u);

  // The neutral CCM preserves channel order for a desaturated raw skin/red tone.
  uint8_t sr = 0, sg = 0, sb = 0;
  liuqinIspShadePixel(500u, 350u, 260u, 3215u, 3215u, 3215u, lut, &sr, &sg, &sb);
  assert(sr > sg && sg > sb && sr > sb + 25u);
}

static void test_malvar_demosaic_invariants(void)
{
  const uint32_t w = 16, h = 16;
  uint16_t lin[16 * 16];
  for (size_t i = 0; i < 256; ++i) lin[i] = 420u;
  for (uint32_t bayer = 0; bayer < 4u; ++bayer) {
    for (uint32_t y = 2; y <= h - 3u; ++y) {
      for (uint32_t x = 2; x <= w - 3u; ++x) {
        uint32_t r = 0, g = 0, b = 0;
        liuqinIspSampleRgb(lin, w, x, y, bayer, &r, &g, &b);
        assert(r == 420u && g == 420u && b == 420u);
      }
    }
  }
}

static void test_bggr_rotation_and_colors(void)
{
  const uint32_t sw = 160, sh = 120, stride = (sw / 4u) * 5u;
  const size_t rawBytes = (size_t)stride * sh;
  uint8_t *raw = (uint8_t *)calloc(1, rawBytes);
  uint16_t *lin = (uint16_t *)calloc((size_t)sw * sh, sizeof(uint16_t));
  assert(raw && lin);

  uint16_t *row = (uint16_t *)malloc((size_t)sw * sizeof(uint16_t));
  assert(row);
  for (uint32_t y = 0; y < sh; ++y) {
    for (uint32_t x = 0; x < sw; ++x) {
      const int br = (y >= sh / 2u && x >= sw / 2u);
      uint16_t v = 164;
      if (br) {
        if ((y & 1u) == 1u && (x & 1u) == 1u) v = 700;      // R in BGGR
        else if ((y & 1u) == 0u && (x & 1u) == 0u) v = 164; // B in BGGR
        else v = 400;                                       // G in BGGR
      }
      row[x] = v;
    }
    pack_raw10_row(raw + (size_t)y * stride, row, sw);
  }
  free(row);

  const uint32_t dw = 80, dh = 60;
  uint8_t *bgra = (uint8_t *)calloc((size_t)dw * dh * 4u, 1);
  assert(bgra);
  LiuqinIspAwbState awb = {0};
  int rc = liuqinIspRender(raw, rawBytes, sw, sh, stride, 3u /* BGGR */, 64u, 1 /* rotate180 */,
                          lin, (size_t)sw * sh, &awb, 0 /* BGRA */, bgra, (size_t)dw * 4u, NULL, 0, dw, dh);
  assert(rc == 0);

  // Top-left pixel (10, 10) corresponds to bottom-right of raw -> bright and R > G > B!
  const uint8_t *tl = bgra + ((size_t)10 * dw + 10) * 4u;
  // Bottom-right pixel (70, 50) corresponds to top-left of raw -> dark neutral!
  const uint8_t *br = bgra + ((size_t)50 * dw + 70) * 4u;
  assert(tl[3] == 255 && br[3] == 255);
  assert(tl[2] > tl[0] + 60); // R > B in BGRA (enhanced by CCM)
  assert(tl[2] > br[2] + 50); // Top-left brighter than bottom-right (180 deg rotation confirmed)

  free(raw);
  free(lin);
  free(bgra);
}

static void test_grbg_rotation_and_colors(void)
{
  // The rear S5KJN1 streams GRBG; the per-sensor parameter table rotates it by 180 degrees.
  const uint32_t sw = 160, sh = 120, stride = (sw / 4u) * 5u;
  const size_t rawBytes = (size_t)stride * sh;
  uint8_t *raw = (uint8_t *)calloc(1, rawBytes);
  uint16_t *lin = (uint16_t *)calloc((size_t)sw * sh, sizeof(uint16_t));
  assert(raw && lin);
  uint16_t *row = (uint16_t *)malloc((size_t)sw * sizeof(uint16_t));
  assert(row);
  for (uint32_t y = 0; y < sh; ++y) {
    for (uint32_t x = 0; x < sw; ++x) {
      const int br = (y >= sh / 2u && x >= sw / 2u);
      uint16_t v = 164u;
      if (br) {
        const uint32_t phase = liuqinBayerPhase(kSm8475CameraGRBG, y, x);
        v = phase == 0u ? 700u : phase == 3u ? 164u : 400u;
      }
      row[x] = v;
    }
    pack_raw10_row(raw + (size_t)y * stride, row, sw);
  }
  free(row);

  const uint32_t dw = 80, dh = 60;
  uint8_t *bgra = (uint8_t *)calloc((size_t)dw * dh * 4u, 1);
  assert(bgra);
  LiuqinIspAwbState awb = {0};
  assert(liuqinIspRenderSensor(kSm8475CameraRear, raw, rawBytes, sw, sh, stride, kSm8475CameraGRBG, 64u,
                               lin, (size_t)sw * sh, &awb, 3.0f, 0u, NULL, 0,
                               bgra, (size_t)dw * 4u, NULL, 0, dw, dh) == 0);
  const uint8_t *tr = bgra + ((size_t)10 * dw + 70) * 4u;
  const uint8_t *bl = bgra + ((size_t)50 * dw + 10) * 4u;
  assert(tr[3] == 255 && bl[3] == 255);
  assert(tr[2] > tr[0] + 60); // R > B in BGRA (enhanced by CCM)
  assert(tr[2] > bl[2] + 50); // Bottom-right raw becomes top-right after 180 rotation + horizontal mirror
  free(raw);
  free(lin);
  free(bgra);
}

static void test_warm_awb_and_420v_bounds(void)
{
  const uint32_t sw = 1632, sh = 1224, stride = 2048;
  const size_t rawBytes = (size_t)stride * sh;
  uint8_t *raw = (uint8_t *)calloc(1, rawBytes);
  uint16_t *lin = (uint16_t *)calloc((size_t)sw * sh, sizeof(uint16_t));
  assert(raw && lin);

  // 1) Flat neutral gray: Cb/Cr remain cleanly neutral (within warm-bias tolerance).
  fill_bggr_color(raw, sw, sh, stride, 364, 364, 364);
  const uint32_t dw = 1280, dh = 720;
  uint8_t *yPlane = (uint8_t *)calloc((size_t)dw * dh, 1);
  uint8_t *uvPlane = (uint8_t *)calloc((size_t)dw * (dh / 2u), 1);
  assert(yPlane && uvPlane);

  LiuqinIspAwbState awb = {0};
  int rc = liuqinIspRender(raw, rawBytes, sw, sh, stride, 3u, 64u, 1,
                          lin, (size_t)sw * sh, &awb, 1 /* 420v */,
                          yPlane, dw, uvPlane, dw, dw, dh);
  assert(rc == 0);
  const uint8_t midY = yPlane[(dh / 2u) * dw + (dw / 2u)];
  const uint8_t midCb = uvPlane[(dh / 4u) * dw + (dw / 2u)];
  const uint8_t midCr = uvPlane[(dh / 4u) * dw + (dw / 2u) + 1u];
  assert(midY >= 100 && midY <= 220);
  assert(midCb >= 122 && midCb <= 134);
  assert(midCr >= 122 && midCr <= 134);

  // 2) Warm indoor scene (R=464, G=364, B=214 -> raw 400/300/150 above black):
  // AWB strongly corrects blue upward while retaining gentle warm ambience.
  fill_bggr_color(raw, sw, sh, stride, 464, 364, 214);
  LiuqinIspAwbState warmAwb = {0};
  rc = liuqinIspRender(raw, rawBytes, sw, sh, stride, 3u, 64u, 1,
                      lin, (size_t)sw * sh, &warmAwb, 1,
                      yPlane, dw, uvPlane, dw, dw, dh);
  assert(rc == 0);
  assert(warmAwb.gainB > 1.5f && warmAwb.gainB < 2.0f); // corrected upward, but not over-cooled to 2.0
  assert(warmAwb.gainR > 0.70f && warmAwb.gainR < 0.90f);

  // 3) Bounds rejections
  assert(liuqinIspRender(raw, rawBytes - 1, sw, sh, stride, 3u, 64u, 1, lin, (size_t)sw * sh, &awb, 1, yPlane, dw, uvPlane, dw, dw, dh) != 0);
  assert(liuqinIspRender(raw, rawBytes, sw, sh, stride, 4u, 64u, 1, lin, (size_t)sw * sh, &awb, 1, yPlane, dw, uvPlane, dw, dw, dh) != 0);
  assert(liuqinIspRender(raw, rawBytes, sw, sh, stride, 3u, 1023u, 1, lin, (size_t)sw * sh, &awb, 1, yPlane, dw, uvPlane, dw, dw, dh) != 0);
  assert(liuqinIspRender(raw, rawBytes, sw, sh, stride, 3u, 64u, 1, lin, (size_t)sw * sh - 1, &awb, 1, yPlane, dw, uvPlane, dw, dw, dh) != 0);
  assert(liuqinIspRender(raw, rawBytes, sw, sh, stride, 3u, 64u, 1, lin, (size_t)sw * sh, &awb, 1, yPlane, dw, NULL, dw, dw, dh) != 0);

  free(raw);
  free(lin);
  free(yPlane);
  free(uvPlane);
}

static uint32_t lcg_next(uint32_t *state)
{
  *state = (*state * 1664525u) + 1013904223u;
  return *state >> 16;
}

static void fill_noisy_bggr_with_edge(uint8_t *raw, uint32_t w, uint32_t h, uint32_t stride,
                                      uint32_t *rng, int flipRight)
{
  uint16_t *row = (uint16_t *)malloc((size_t)w * sizeof(uint16_t));
  assert(row);
  for (uint32_t y = 0; y < h; ++y) {
    for (uint32_t x = 0; x < w; ++x) {
      // Left half: dim gray with high-ISO shot noise; right half: sharp bright block (or dark when flipped).
      int base = (x < w / 2u) ? 184 : (flipRight ? 184 : 620);
      int noise = (int)(lcg_next(rng) % 111u) - 55; // +-55 raw counts (~ISO 1600 shot noise)
      int v = base + noise;
      if (v < 64) v = 64;
      if (v > 1023) v = 1023;
      row[x] = (uint16_t)v;
    }
    pack_raw10_row(raw + (size_t)y * stride, row, w);
  }
  free(row);
}

static double plane_variance(const uint8_t *p, uint32_t stride, uint32_t x0, uint32_t x1, uint32_t y0, uint32_t y1)
{
  double sum = 0.0, sum2 = 0.0;
  size_t n = 0;
  for (uint32_t y = y0; y < y1; ++y) {
    for (uint32_t x = x0; x < x1; ++x) {
      double v = (double)p[(size_t)y * stride + x];
      sum += v;
      sum2 += v * v;
      ++n;
    }
  }
  double mean = sum / (double)n;
  return (sum2 / (double)n) - mean * mean;
}

static void test_denoise_2d_3d_edge_and_motion(void)
{
  const uint32_t sw = 160, sh = 120, stride = (sw / 4u) * 5u;
  const size_t rawBytes = (size_t)stride * sh;
  uint8_t *raw = (uint8_t *)calloc(1, rawBytes);
  uint16_t *lin = (uint16_t *)calloc((size_t)sw * sh, sizeof(uint16_t));
  const uint32_t dw = 128, dh = 96;
  uint8_t *yNoDn = (uint8_t *)calloc((size_t)dw * dh, 1);
  uint8_t *uvNoDn = (uint8_t *)calloc((size_t)dw * (dh / 2u), 1);
  uint8_t *yDn = (uint8_t *)calloc((size_t)dw * dh, 1);
  uint8_t *uvDn = (uint8_t *)calloc((size_t)dw * (dh / 2u), 1);
  assert(raw && lin && yNoDn && uvNoDn && yDn && uvDn);

  uint32_t rng = 0x12345678u;
  fill_noisy_bggr_with_edge(raw, sw, sh, stride, &rng, 0);

  // Baseline without denoise at 16x gain
  LiuqinIspAwbState awb0 = {0};
  assert(liuqinIspRenderEx(raw, rawBytes, sw, sh, stride, 3u, 64u, 1, lin, (size_t)sw * sh, &awb0, 16.0f, NULL,
                          1, yNoDn, dw, uvNoDn, dw, dw, dh) == 0);
  // Note: rotate180 flips raw left (dim noisy) -> output right half [dw/2+8 .. dw-8].
  const double varRaw = plane_variance(yNoDn, dw, dw / 2u + 8u, dw - 8u, 8u, dh - 8u);

  // With 2D+3D denoise over 6 noisy frames of the same static scene
  LiuqinIspAwbState awb1 = {0};
  LiuqinIspDenoiseBuf dn = {0};
  double varF1 = 0.0, varF6 = 0.0;
  for (int f = 0; f < 6; ++f) {
    fill_noisy_bggr_with_edge(raw, sw, sh, stride, &rng, 0);
    assert(liuqinIspRenderEx(raw, rawBytes, sw, sh, stride, 3u, 64u, 1, lin, (size_t)sw * sh, &awb1, 16.0f, &dn,
                            1, yDn, dw, uvDn, dw, dw, dh) == 0);
    double v = plane_variance(yDn, dw, dw / 2u + 8u, dw - 8u, 8u, dh - 8u);
    if (f == 0) varF1 = v;
    if (f == 5) varF6 = v;
  }
  printf("denoise variance: raw=%.2f frame1_2d=%.2f frame6_3d=%.2f\n", varRaw, varF1, varF6);
  assert(varRaw > 15.0);
  assert(varF1 < varRaw * 0.45); // 2D spatial denoise cuts variance >2x on frame 1
  assert(varF6 < varF1 * 0.85);  // ghost-free 3DNR cuts static variance further without lag

  // Sharp vertical edge at x = dw/2 must remain crisp (bright left vs dim right after 180 flip).
  const uint8_t brightSide = yDn[(dh / 2u) * dw + (dw / 2u - 3u)];
  const uint8_t darkSide = yDn[(dh / 2u) * dw + (dw / 2u + 3u)];
  assert(brightSide > darkSide + 60u);

  // Motion test 1 (high contrast): suddenly darken bright half -> immediate transition, zero ghosting.
  fill_noisy_bggr_with_edge(raw, sw, sh, stride, &rng, 1);
  assert(liuqinIspRenderEx(raw, rawBytes, sw, sh, stride, 3u, 64u, 1, lin, (size_t)sw * sh, &awb1, 16.0f, &dn,
                          1, yDn, dw, uvDn, dw, dw, dh) == 0);
  const uint8_t movedLeft = yDn[(dh / 2u) * dw + 16u];
  const uint8_t staticRight = yDn[(dh / 2u) * dw + (dw - 16u)];
  assert(liuqinIspAbsI32((int32_t)movedLeft - (int32_t)staticRight) < 16);

  // Motion test 2 (dim-room low contrast, ~+18 luma shift): moving hand/face must NOT ghost!
  fill_bggr_color(raw, sw, sh, stride, 164, 164, 164); // dim flat Y
  LiuqinIspAwbState awbLow = {0};
  liuqinIspDenoiseReset(&dn);
  for (int f = 0; f < 4; ++f) {
    assert(liuqinIspRenderEx(raw, rawBytes, sw, sh, stride, 3u, 64u, 1, lin, (size_t)sw * sh, &awbLow, 16.0f, &dn,
                            1, yDn, dw, uvDn, dw, dw, dh) == 0);
  }
  // Now shift the frame slightly brighter by only +35 raw counts (~+16 Y counts in sRGB)
  fill_bggr_color(raw, sw, sh, stride, 199, 199, 199);
  LiuqinIspAwbState awbRef = awbLow;
  assert(liuqinIspRenderEx(raw, rawBytes, sw, sh, stride, 3u, 64u, 1, lin, (size_t)sw * sh, &awbRef, 16.0f, NULL,
                          1, yNoDn, dw, uvNoDn, dw, dw, dh) == 0);
  assert(liuqinIspRenderEx(raw, rawBytes, sw, sh, stride, 3u, 64u, 1, lin, (size_t)sw * sh, &awbLow, 16.0f, &dn,
                          1, yDn, dw, uvDn, dw, dw, dh) == 0);
  const uint8_t refY = yNoDn[(dh / 2u) * dw + (dw / 2u)];
  const uint8_t dnY = yDn[(dh / 2u) * dw + (dw / 2u)];
  printf("low-contrast motion: refY=%u dnY=%u delta=%d\n", refY, dnY, liuqinIspAbsI32((int32_t)refY - (int32_t)dnY));
  assert(liuqinIspAbsI32((int32_t)refY - (int32_t)dnY) <= 2);

  // Format switch (resize + BGRA + back to 420v) must reallocate/reset cleanly under ASan.
  uint8_t *bgra = (uint8_t *)calloc(80u * 60u * 4u, 1);
  assert(bgra);
  assert(liuqinIspRenderEx(raw, rawBytes, sw, sh, stride, 3u, 64u, 1, lin, (size_t)sw * sh, &awb1, 16.0f, &dn,
                          0, bgra, 80u * 4u, NULL, 0, 80u, 60u) == 0);
  assert(dn.prevValid == 0);
  assert(liuqinIspRenderEx(raw, rawBytes, sw, sh, stride, 3u, 64u, 1, lin, (size_t)sw * sh, &awb1, 16.0f, &dn,
                          1, yDn, dw, uvDn, dw, dw, dh) == 0);
  assert(dn.prevValid == 1);

  liuqinIspDenoiseFree(&dn);
  free(bgra);
  free(raw);
  free(lin);
  free(yNoDn);
  free(uvNoDn);
  free(yDn);
  free(uvDn);
}

static void test_edge_cases_strides_and_sanitization(void)
{
  const uint32_t sw = 160, sh = 120, stride = (sw / 4u) * 5u;
  const size_t rawBytes = (size_t)stride * sh;
  uint8_t *raw = (uint8_t *)calloc(1, rawBytes);
  uint16_t *lin = (uint16_t *)calloc((size_t)sw * sh, sizeof(uint16_t));
  assert(raw && lin);
  fill_bggr_color(raw, sw, sh, stride, 364, 364, 364);

  // 1) Non-finite sensorGain and corrupted AWB state must be sanitized cleanly without NaN propagation.
  const uint32_t dw = 32, dh = 24;
  const size_t padStride = dw + 16u;
  uint8_t *yPad = (uint8_t *)malloc(padStride * dh);
  uint8_t *uvPad = (uint8_t *)malloc(padStride * (dh / 2u));
  assert(yPad && uvPad);
  memset(yPad, 0xA5, padStride * dh);
  memset(uvPad, 0x5A, padStride * (dh / 2u));

  LiuqinIspAwbState badAwb = {NAN, -1.0f, INFINITY, 1.0f, 1};
  LiuqinIspDenoiseBuf dn = {0};
  assert(liuqinIspRenderEx(raw, rawBytes, sw, sh, stride, 3u, 64u, 0 /* rotate180=0 */,
                          lin, (size_t)sw * sh, &badAwb, NAN, &dn, 1,
                          yPad, padStride, uvPad, padStride, dw, dh) == 0);
  assert(isfinite(badAwb.gainR) && badAwb.gainR > 0.0f);
  assert(isfinite(badAwb.gainB) && badAwb.gainB > 0.0f);
  assert(isfinite(badAwb.digital) && badAwb.digital > 0.0f);
  // Padding bytes past dstW must remain untouched.
  for (uint32_t y = 0; y < dh; ++y) {
    assert(yPad[(size_t)y * padStride + dw] == 0xA5);
  }
  for (uint32_t y = 0; y < dh / 2u; ++y) {
    assert(uvPad[(size_t)y * padStride + dw] == 0x5A);
  }

  // 2) Padded stride with denoise enabled (high gain), huge finite AWB clamp, and minimum 4x4 output geometry.
  LiuqinIspAwbState hugeAwb = {1e30f, 1e30f, 1e30f, 1.0f, 1};
  assert(liuqinIspRenderEx(raw, rawBytes, sw, sh, stride, 3u, 64u, 0,
                          lin, (size_t)sw * sh, &hugeAwb, 16.0f, &dn, 1,
                          yPad, padStride, uvPad, padStride, dw, dh) == 0);
  assert(hugeAwb.gainR <= 16.0f && hugeAwb.gainB <= 16.0f && hugeAwb.digital <= 16.0f);
  for (uint32_t y = 0; y < dh; ++y) {
    assert(yPad[(size_t)y * padStride + dw] == 0xA5);
  }
  for (uint32_t y = 0; y < dh / 2u; ++y) {
    assert(uvPad[(size_t)y * padStride + dw] == 0x5A);
  }

  uint8_t yMin[4 * 4] = {0};
  uint8_t uvMin[4 * 2] = {0};
  assert(liuqinIspRenderEx(raw, rawBytes, sw, sh, stride, 3u, 64u, 0,
                          lin, (size_t)sw * sh, &badAwb, 16.0f, &dn, 1,
                          yMin, 4u, uvMin, 4u, 4u, 4u) == 0);
  assert(yMin[0] >= 16u && yMin[0] <= 235u);

  liuqinIspDenoiseFree(&dn);
  free(yPad);
  free(uvPad);
  free(raw);
  free(lin);
}

static void test_camera_app_matches_extension_bgra(void)
{
  const uint32_t sw = 408, sh = 306, stride = 512;
  const size_t rawBytes = (size_t)stride * sh;
  uint8_t *raw = (uint8_t *)calloc(1, rawBytes);
  uint16_t *linApp = (uint16_t *)calloc((size_t)sw * sh, sizeof(uint16_t));
  uint16_t *linExt = (uint16_t *)calloc((size_t)sw * sh, sizeof(uint16_t));
  assert(raw && linApp && linExt);

  // Full-resolution S5KJN1 geometry gives a 1280x960 even-aligned preview.
  Sm8475CameraLiveFrame full = {0};
  full.version = kSm8475CameraLiveVersion;
  full.sensor = kSm8475CameraRear;
  full.width = 4080u;
  full.height = 3060u;
  full.stride = 5104u;
  full.bayer = kSm8475CameraGRBG;
  full.black = 64u;
  full.bytes = 5104u * 3060u;
  uint32_t defW = 0, defH = 0;
  assert(liuqinCameraDefaultSize(&full, &defW, &defH) == 0 && defW == 1280u && defH == 960u);
  assert(liuqinCameraFrameValid(&full, full.bytes) == 1);

  Sm8475CameraLiveFrame f = {0};
  f.version = kSm8475CameraLiveVersion;
  f.sensor = kSm8475CameraRear;
  f.slot = 1u;
  f.width = sw;
  f.height = sh;
  f.stride = stride;
  f.bayer = kSm8475CameraBGGR;
  f.black = 64u;
  f.bytes = (uint32_t)rawBytes;
  assert(liuqinCameraDefaultSize(&f, &defW, &defH) == 0 && defW == 204u && defH == 152u);

  // Feed identical multi-frame sequences (normal 3x gain, high 12x gain, and gainUnit=0 fallback)
  // at both the app's 204x152 preview and the extension's 640x480 BGRA format (with padded stride).
  static const uint32_t dims[2][2] = {{204u, 152u}, {640u, 480u}};
  static const uint32_t gains[3][2] = {{3072u, 1024u}, {12288u, 1024u}, {2048u, 0u}};
  static const uint16_t colors[3][3] = {{520u, 340u, 220u}, {320u, 360u, 480u}, {440u, 420u, 380u}};

  for (unsigned d = 0; d < 2u; ++d) {
    const uint32_t dw = dims[d][0], dh = dims[d][1];
    const size_t bgraStride = (size_t)dw * 4u + (d == 1u ? 64u : 0u);
    uint8_t *bgraApp = (uint8_t *)malloc(bgraStride * dh);
    uint8_t *bgraExt = (uint8_t *)malloc(bgraStride * dh);
    assert(bgraApp && bgraExt);

    LiuqinIspAwbState awbApp = {0}, awbExt = {0};
    LiuqinIspDenoiseBuf dnExt = {0};
    for (unsigned step = 0; step < 3u; ++step) {
      fill_bggr_color(raw, sw, sh, stride, colors[step][0], colors[step][1], colors[step][2]);
      f.gain = gains[step][0];
      f.gainUnit = gains[step][1];
      memset(bgraApp, 0xA5, bgraStride * dh);
      memset(bgraExt, 0xA5, bgraStride * dh);

      assert(liuqinCameraRenderBgra(&f, raw, rawBytes, linApp, (size_t)sw * sh, &awbApp,
                                   bgraApp, bgraStride, dw, dh) == 0);
      const float sensorGain = liuqinIspSensorGain(f.gain, f.gainUnit);
      assert(liuqinIspRenderSensor(f.sensor, raw, f.bytes, f.width, f.height, f.stride, f.bayer, f.black,
                                  linExt, (size_t)sw * sh, &awbExt, sensorGain, f.exposure, &dnExt,
                                  0 /* BGRA */, bgraExt, bgraStride, NULL, 0, dw, dh) == 0);

      assert(memcmp(bgraApp, bgraExt, bgraStride * dh) == 0);
      assert(memcmp(&awbApp, &awbExt, sizeof(awbApp)) == 0);
    }
    liuqinIspDenoiseFree(&dnExt);
    free(bgraApp);
    free(bgraExt);
  }

  // Invalid frame descriptors and truncated ring buffers must be rejected before ISP execution.
  uint8_t tinyBgra[64 * 4];
  LiuqinIspAwbState awbBad = {0};
  Sm8475CameraLiveFrame bad = f;
  bad.version = 1u;
  assert(liuqinCameraRenderBgra(&bad, raw, rawBytes, linApp, (size_t)sw * sh, &awbBad, tinyBgra, 32u, 8u, 8u) != 0);
  bad = f;
  bad.slot = kSm8475CameraSlots;
  assert(liuqinCameraRenderBgra(&bad, raw, rawBytes, linApp, (size_t)sw * sh, &awbBad, tinyBgra, 32u, 8u, 8u) != 0);
  bad = f;
  bad.height = 4u;
  assert(liuqinCameraDefaultSize(&bad, &defW, &defH) != 0);
  assert(liuqinCameraRenderBgra(&bad, raw, rawBytes, linApp, (size_t)sw * sh, &awbBad, tinyBgra, 32u, 8u, 8u) != 0);
  assert(liuqinCameraRenderBgra(&f, raw, rawBytes - 1u, linApp, (size_t)sw * sh, &awbBad, tinyBgra, 32u, 8u, 8u) != 0);

  free(raw);
  free(linApp);
  free(linExt);
}

static void test_sensor_table_and_rear_formats(void)
{
  // Invalid sensor IDs must return NULL and be rejected by liuqinIspRenderSensor / liuqinCameraFrameValid.
  assert(liuqinIspSensorParams(0u) == NULL);
  assert(liuqinIspSensorParams(2u) == NULL);
  assert(liuqinIspSensorParams(3u) == NULL);
  assert(liuqinIspSensorParams(UINT32_MAX) == NULL);

  const LiuqinIspSensorParams *sp = liuqinIspSensorParams(kSm8475CameraRear);
  assert(sp != NULL);
  assert(sp->rotate180 == 1);
  assert(sp->flipH == 1);
  assert(sp->shading.gains == NULL && sp->shading.lux == NULL);
  assert(sp->ccm.rr == 256 && sp->ccm.rg == 0 && sp->ccm.rb == 0);
  for (uint32_t nl = 0u; nl <= 256u; nl += 32u) {
    LiuqinIspCcm m = liuqinIspAdaptCcm(sp->ccm, nl);
    assert(m.rr + m.rg + m.rb == 256);
    assert(m.gr + m.gg + m.gb == 256);
    assert(m.br + m.bg + m.bb == 256);
    assert(m.rr == 256 && m.gg == 256 && m.bb == 256 && m.rg == 0 && m.gb == 0 && m.br == 0);
  }

  // Full-resolution S5KJN1 rear frame (4080x3060, stride 5104, synthetic BGGR) with asymmetric
  // bright red bottom-right quadrant (rotates 180 degrees to top-left).
  const uint32_t sw = 4080u, sh = 3060u, stride = 5104u;
  const size_t rawBytes = (size_t)stride * sh;
  uint8_t *raw = (uint8_t *)calloc(1, rawBytes);
  uint16_t *lin = (uint16_t *)calloc((size_t)sw * sh, sizeof(uint16_t));
  assert(raw && lin);

  uint16_t *row = (uint16_t *)malloc((size_t)sw * sizeof(uint16_t));
  assert(row);
  for (uint32_t y = 0; y < sh; ++y) {
    for (uint32_t x = 0; x < sw; ++x) {
      const int br = (y >= sh / 2u && x >= sw / 2u);
      uint16_t v = 164u;
      if (br) {
        if ((y & 1u) == 1u && (x & 1u) == 1u) v = 700u;      // R in BGGR
        else if ((y & 1u) == 0u && (x & 1u) == 0u) v = 164u; // B in BGGR
        else v = 400u;                                       // G in BGGR
      }
      row[x] = v;
    }
    pack_raw10_row(raw + (size_t)y * stride, row, sw);
  }
  free(row);

  static const struct {
    uint32_t w, h;
    int is420v;
  } fmts[4] = {
      {1280u, 720u, 1},
      {1280u, 960u, 1},
      {640u, 480u, 1},
      {640u, 480u, 0},
  };

  LiuqinIspDenoiseBuf dn = {0};
  for (unsigned i = 0; i < 4u; ++i) {
    const uint32_t dw = fmts[i].w, dh = fmts[i].h;
    LiuqinIspAwbState awb = {0};
    if (fmts[i].is420v) {
      uint8_t *yPlane = (uint8_t *)calloc((size_t)dw * dh, 1);
      uint8_t *uvPlane = (uint8_t *)calloc((size_t)dw * (dh / 2u), 1);
      assert(yPlane && uvPlane);
      assert(liuqinIspRenderSensor(kSm8475CameraRear, raw, rawBytes, sw, sh, stride, kSm8475CameraBGGR, 64u,
                                  lin, (size_t)sw * sh, &awb, 12.0f, 0u, &dn, 1,
                                  yPlane, dw, uvPlane, dw, dw, dh) == 0);
      const uint8_t trY = yPlane[(dh / 6u) * dw + ((dw * 5u) / 6u)];
      const uint8_t blY = yPlane[((dh * 5u) / 6u) * dw + (dw / 6u)];
      const uint8_t trCr = uvPlane[(dh / 12u) * dw + (((dw * 5u) / 6u) & ~1u) + 1u];
      assert(trY >= 16u && trY <= 235u && blY >= 16u && blY <= 235u);
      assert(trY > blY + 30u);
      assert(trCr > 140u && trCr <= 240u);
      free(yPlane);
      free(uvPlane);
    } else {
      const size_t bgraStride = (size_t)dw * 4u;
      uint8_t *bgraSensor = (uint8_t *)calloc(bgraStride * dh, 1);
      uint8_t *bgraApp = (uint8_t *)calloc(bgraStride * dh, 1);
      assert(bgraSensor && bgraApp);
      assert(liuqinIspRenderSensor(kSm8475CameraRear, raw, rawBytes, sw, sh, stride, kSm8475CameraBGGR, 64u,
                                  lin, (size_t)sw * sh, &awb, 3.0f, 0u, &dn, 0,
                                  bgraSensor, bgraStride, NULL, 0, dw, dh) == 0);
      const uint8_t *tr = bgraSensor + ((size_t)(dh / 6u) * dw + ((dw * 5u) / 6u)) * 4u;
      const uint8_t *bl = bgraSensor + ((size_t)((dh * 5u) / 6u) * dw + (dw / 6u)) * 4u;
      assert(tr[3] == 255u && bl[3] == 255u);
      assert(tr[2] > tr[0] + 60u && tr[2] > bl[2] + 50u);

      Sm8475CameraLiveFrame rearF = {0};
      rearF.version = kSm8475CameraLiveVersion;
      rearF.sensor = kSm8475CameraRear;
      rearF.slot = 0u;
      rearF.width = sw;
      rearF.height = sh;
      rearF.stride = stride;
      rearF.bayer = kSm8475CameraBGGR;
      rearF.black = 64u;
      rearF.gain = 3072u;
      rearF.gainUnit = 1024u;
      rearF.bytes = (uint32_t)rawBytes;
      LiuqinIspAwbState awbApp = {0};
      assert(liuqinCameraFrameValid(&rearF, rawBytes) == 1);
      assert(liuqinCameraRenderBgra(&rearF, raw, rawBytes, lin, (size_t)sw * sh, &awbApp,
                                   bgraApp, bgraStride, dw, dh) == 0);
      assert(memcmp(bgraSensor, bgraApp, bgraStride * dh) == 0);

      // Invalid sensor IDs must be rejected by both helpers.
      assert(liuqinIspRenderSensor(0u, raw, rawBytes, sw, sh, stride, kSm8475CameraBGGR, 64u,
                                  lin, (size_t)sw * sh, &awbApp, 3.0f, 0u, NULL, 0,
                                  bgraApp, bgraStride, NULL, 0, dw, dh) != 0);
      rearF.sensor = 0u;
      assert(liuqinCameraFrameValid(&rearF, rawBytes) == 0);
      assert(liuqinCameraRenderBgra(&rearF, raw, rawBytes, lin, (size_t)sw * sh, &awbApp,
                                   bgraApp, bgraStride, dw, dh) != 0);
      rearF.sensor = 3u;
      assert(liuqinCameraFrameValid(&rearF, rawBytes) == 0);

      free(bgraSensor);
      free(bgraApp);
    }
  }

  liuqinIspDenoiseFree(&dn);
  free(raw);
  free(lin);
}

int main(void)
{
  test_ccm_and_tone_lut_invariants();
  test_malvar_demosaic_invariants();
  test_bggr_rotation_and_colors();
  test_grbg_rotation_and_colors();
  test_warm_awb_and_420v_bounds();
  test_denoise_2d_3d_edge_and_motion();
  test_edge_cases_strides_and_sanitization();
  test_camera_app_matches_extension_bgra();
  test_sensor_table_and_rear_formats();
  puts("liuqin-camera-isp-host: PASS");
  return 0;
}
