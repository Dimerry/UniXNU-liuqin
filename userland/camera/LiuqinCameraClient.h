// SPDX-License-Identifier: BSD-2-Clause-Patent
#import <AppKit/AppKit.h>
#import <IOKit/IOKitLib.h>
#include <stddef.h>
#include <stdint.h>
#include "Sm8475CameraABI.h"

NS_ASSUME_NONNULL_BEGIN

// User-space RAW10 client of the Sm8475Camera user client (shared ring, ABI v2).
// Takes one sensor RAW10 frame at a time, renders it through LiuqinCameraIsp.h and
// returns a 32-bit BGRA NSBitmapImageRep. Used by Liuqin Camera's live preview,
// photo capture and video recorder, bypassing Virtual UVC / AVFoundation.
@interface LiuqinCameraClient : NSObject
@property(nonatomic, readonly) kern_return_t lastError;
@property(nonatomic, readonly) unsigned sensor;      // kSm8475CameraRear / kSm8475CameraFront
@property float exposureCompensation; // EV stops, default 0 (rear) / -0.50 (front)
@property float contrast;             // default 1.16
@property float saturation;           // default 2.17 (rear) / 1.50 (front)
@property float blackLevel;           // 0..128, default 0
@property float whiteLevel;           // 16..255, default 255
@property BOOL whiteBalanceAuto;      // YES default
@property float whiteBalanceBalance;   // -1..1 manual blue..red trim
@property float whiteBalanceGreenRed;  // -1..1 manual green..red trim
@property BOOL mirror;                 // YES: horizontal flip
@property BOOL rearFlip;               // YES: vertical flip for rear sensor
- (BOOL)open;
- (BOOL)start:(unsigned)sensor;
- (BOOL)setLensPosition:(uint32_t)position;   // GT9764 focus, 0..1023
- (nullable NSBitmapImageRep *)frame;
// Same as frame, and invokes callback on the capture thread with the BGRA preview buffer and host time.
- (nullable NSBitmapImageRep *)frameWithVideoCallback:(void (^ _Nullable)(const uint8_t *bgra, uint32_t width,
                                                                             uint32_t height, size_t stride,
                                                                             uint64_t hostTimeNs))callback;
- (void)close;
@end

NS_ASSUME_NONNULL_END
