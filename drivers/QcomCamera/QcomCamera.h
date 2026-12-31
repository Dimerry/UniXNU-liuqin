// SPDX-License-Identifier: BSD-2-Clause-Patent
// Shared constants and sensor table records for the liuqin camera driver.
#pragma once
#include <stdint.h>

struct CameraSensorReg {
    uint16_t reg;
    uint16_t val;
    uint8_t nbytes;
};

// Rear Samsung S5KJN1 on the Xiaomi Pad 6 Pro, 19.2 MHz MCLK, 4080x3060 @ 30 fps.
constexpr uint32_t kCameraWidth = 4080;
constexpr uint32_t kCameraHeight = 3060;
constexpr uint32_t kCameraStride = 5104;   // ALIGN(4080 / 4 * 5 = 5100, 16)
constexpr uint32_t kCameraFrameBytes = kCameraStride * kCameraHeight;
constexpr uint32_t kCameraDmaBytes = (kCameraFrameBytes + 16383u) & ~16383u;
constexpr uint32_t kCameraSensorAddress = 0x10;
constexpr uint32_t kCameraLensAddress = 0x0c;
constexpr uint32_t kCameraLensMax = 1023;
constexpr uint16_t kCameraSensorId = 0x38e1;
constexpr uint32_t kCameraExposureDefault = 0x0100;
constexpr uint16_t kCameraGainDefault = 0x00c0;   // 6x: Linux S5KJN1_AGAIN_DEFAULT (6) << 5
constexpr uint32_t kCameraBlackLevel = 64;
