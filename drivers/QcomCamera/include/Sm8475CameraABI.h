// SPDX-License-Identifier: BSD-2-Clause-Patent
// Origin: https://github.com/lenzhang/UniXNU-xiaomipad8pro commit 751a0a12a6169c1af1d1d9f3e2b7ae2a8bd004cb
// Shared C ABI: the live stream, open to an administrator or a client with the org.unixnu.camera.client entitlement.
#pragma once
#include <stdint.h>

enum { kSm8475CameraRear = 1, kSm8475CameraFront = 2 };
// Bayer order of the first two rows (the kext reports the sensors' order in each frame description).
enum { kSm8475CameraRGGB = 0, kSm8475CameraGRBG = 1, kSm8475CameraGBRG = 2, kSm8475CameraBGGR = 3 };

// ABI v2. Start owns one sensor and one ring until Stop/close. A connection
// starts at most once. Wait sleeps until it leases a ready slot or times out;
// Release must return that slot's sequence. Memory 1 exposes only the payloads.
#define kSm8475CameraLiveVersion 2u
#define kSm8475CameraSlotBytes (16u * 1024u * 1024u)

// Default look presets tuned on Liuqin Camera:
//   Rear S5KJN1: saturation 2.17, exposure 0.00 EV
//   Front IMX596: saturation 1.50, exposure -0.50 EV
// Both share contrast 1.16, black level 0 and white level 255.
#define kSm8475CameraDefaultSaturation 2.17f
#define kSm8475CameraDefaultExposureEV 0.00f
#define kSm8475CameraFrontDefaultSaturation 1.50f
#define kSm8475CameraFrontDefaultExposureEV -0.50f
#define kSm8475CameraDefaultContrast 1.16f
#define kSm8475CameraDefaultBlackLevel 0.0f
#define kSm8475CameraDefaultWhiteLevel 255.0f
#define kSm8475CameraDefaultWBAuto 1.0f
#define kSm8475CameraDefaultWBBalance 0.0f
#define kSm8475CameraDefaultWBGreenRed 0.0f
#define kSm8475CameraDefaultFlipH 1.0f
enum { kSm8475CameraSlots = 3 };
enum {
  kSm8475CameraLiveStart = 2,
  kSm8475CameraLiveStop,
  kSm8475CameraLiveInfo,
  kSm8475CameraLiveWait,
  kSm8475CameraLiveRelease,
  kSm8475CameraLiveLens,
};
enum { kSm8475CameraMemoryRing = 1 };
enum { kSm8475CameraStarting = 1, kSm8475CameraStreaming, kSm8475CameraStopped, kSm8475CameraFailed };

typedef struct {
  uint32_t version, sensor;
} Sm8475CameraLiveStartArgs;

typedef struct {
  uint32_t version, slot;
  uint64_t sequence;
} Sm8475CameraLiveReleaseArgs;

typedef struct {
  uint32_t version, sensor, slot, width, height, stride, bayer, black;
  uint32_t exposure, gain, gainUnit, bytes;
  uint64_t sequence, sofTicks, drops;
} Sm8475CameraLiveFrame;

// The rear lens has no motor driver yet: LiveLens accepts only kSm8475CameraLensKeep and reports the empty state.
enum { kSm8475CameraLensKeep = 0xffffffffu };   // as a position: only report
enum { kSm8475CameraLensOff, kSm8475CameraLensOn, kSm8475CameraLensFailed };
typedef struct {
  uint32_t version, position;
} Sm8475CameraLiveLensArgs;

typedef struct {
  uint32_t version, state, position, moves;
  uint64_t movedTicks;
  uint8_t stored[6], reserved[2];   // the module's factory positions, as its EEPROM has them
} Sm8475CameraLiveLensState;

typedef struct {
  uint32_t version, sensor, state, failedStep, guardFault, smmuFault, cleanOff, aeSamples;
  uint64_t produced, dropped, paced;
} Sm8475CameraLiveStatus;
