// SPDX-License-Identifier: BSD-2-Clause-Patent
// Ported from onepluspad-2pro-macos userland/camera/CameraFrame.h.
// Pure-C frame validation and BGRA conversion shared by LiuqinCameraClient.m and host tests.
#pragma once

#include "LiuqinCameraIsp.h"
#include "Sm8475CameraABI.h"

#include <stddef.h>
#include <stdint.h>

static inline int liuqinCameraFrameValid(const Sm8475CameraLiveFrame *f, size_t rawAvail)
{
  if (!f) return 0;
  if (f->version != kSm8475CameraLiveVersion || f->slot >= kSm8475CameraSlots) return 0;
  if (!liuqinIspSensorParams(f->sensor)) return 0;
  if (f->width < 8u || f->height < 8u || (f->width & 3u) != 0u || (f->height & 1u) != 0u) return 0;
  if (f->bayer >= 4u || f->black >= 1023u) return 0;
  if (f->stride < (uint64_t)(f->width / 4u) * 5u) return 0;
  if ((uint64_t)f->stride * f->height > f->bytes) return 0;
  if (f->bytes > kSm8475CameraSlotBytes || f->bytes > rawAvail) return 0;
  return 1;
}

// Even-aligned preview size from the sensor's 4:3 aspect (the 4080x3060 S5KJN1 gives 1280x960).
static inline int liuqinCameraDefaultSize(const Sm8475CameraLiveFrame *f, uint32_t *dstW, uint32_t *dstH)
{
  if (!f || !dstW || !dstH) return -1;
  if (f->width < 8u || f->height < 8u || (f->width & 3u) != 0u || (f->height & 1u) != 0u) return -1;
  uint32_t w = (f->width / 2u) & ~1u;
  uint32_t h = (f->height / 2u) & ~1u;
  if (w > 1280u) {
    w = 1280u;
    h = (uint32_t)(((uint64_t)f->height * w) / f->width) & ~1u;
  }
  if (w < 8u || h < 8u) return -1;
  *dstW = w;
  *dstH = h;
  return 0;
}

// Validate a live frame description and render its MIPI RAW10 payload into 32BGRA using the
// single shared LiuqinCameraIsp.h pipeline with the same parameters as LiuqinCameraExtension.
static inline int liuqinCameraRenderBgraTuned(const Sm8475CameraLiveFrame *f,
                                              const uint8_t *raw, size_t rawAvail,
                                              uint16_t *lin, size_t linCap,
                                              LiuqinIspAwbState *awb,
                                              uint8_t *bgra, size_t bgraStride,
                                              uint32_t dstW, uint32_t dstH,
                                              const LiuqinIspTuning *tuning)
{
  if (!raw || !lin || !awb || !bgra || !liuqinCameraFrameValid(f, rawAvail)) return -1;
  if (dstW < 4u || dstH < 4u || (dstW & 1u) != 0u || (dstH & 1u) != 0u) return -1;
  if (bgraStride < (uint64_t)dstW * 4u) return -1;
  const float sensorGain = liuqinIspSensorGain(f->gain, f->gainUnit);
  return liuqinIspRenderSensorTuned(f->sensor, raw, f->bytes, f->width, f->height, f->stride, f->bayer, f->black,
                                    lin, linCap, awb, sensorGain, f->exposure, NULL,
                                    0 /* BGRA */, bgra, bgraStride, NULL, 0, dstW, dstH, tuning);
}

static inline int liuqinCameraRenderBgra(const Sm8475CameraLiveFrame *f,
                                         const uint8_t *raw, size_t rawAvail,
                                         uint16_t *lin, size_t linCap,
                                         LiuqinIspAwbState *awb,
                                         uint8_t *bgra, size_t bgraStride,
                                         uint32_t dstW, uint32_t dstH)
{
  return liuqinCameraRenderBgraTuned(f, raw, rawAvail, lin, linCap, awb, bgra, bgraStride,
                                     dstW, dstH, NULL);
}
