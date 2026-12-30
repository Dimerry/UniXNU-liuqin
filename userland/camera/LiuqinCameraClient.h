// SPDX-License-Identifier: BSD-2-Clause-Patent
#import <AppKit/AppKit.h>
#import <IOKit/IOKitLib.h>
#include <stddef.h>
#include <stdint.h>
#include "Sm8475CameraABI.h"

NS_ASSUME_NONNULL_BEGIN

@interface LiuqinCameraClient : NSObject
@property(nonatomic, readonly) kern_return_t lastError;
@property float exposureCompensation; // EV stops, default 0
@property float contrast;             // default 1.0
@property float saturation;           // default 1.0
@property float blackLevel;           // 0..255, default 0
@property float whiteLevel;           // 0..255, default 255
- (BOOL)open;
- (BOOL)start:(unsigned)sensor;
- (nullable NSBitmapImageRep *)frame;
// Same as frame, and for each rendered preview also invokes callback on the capture
// thread with the BGRA buffer and host time (used by the app's 1080p recorder).
- (nullable NSBitmapImageRep *)frameWithVideoCallback:(void (^ _Nullable)(const uint8_t *bgra, uint32_t width, uint32_t height,
                                                                   size_t stride, uint64_t hostTimeNs))callback;
- (void)close;
@end

NS_ASSUME_NONNULL_END
