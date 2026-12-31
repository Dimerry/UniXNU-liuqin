// SPDX-License-Identifier: BSD-2-Clause-Patent
// Ported from onepluspad-2pro-macos userland/camera/CameraClient.m.
// Client of Sm8475CameraUserClient ABI 2: takes one rear RAW10 frame, renders it through
// LiuqinCameraIsp.h and returns a 32BGRA NSBitmapImageRep.
#import "LiuqinCameraClient.h"
#import <CoreGraphics/CoreGraphics.h>
#include "LiuqinCameraFrame.h"
#include "LiuqinTuningStore.h"
#include <stdlib.h>
#include <time.h>

_Static_assert(sizeof(Sm8475CameraLiveFrame) == 72, "Camera response ABI");
_Static_assert(sizeof(Sm8475CameraLiveStartArgs) == 8 && sizeof(Sm8475CameraLiveReleaseArgs) == 16, "Camera request ABI");

static CGColorSpaceRef liuqinCameraSrgbSpace(void) {
    static CGColorSpaceRef space;
    static dispatch_once_t once;
    dispatch_once(&once, ^{ space = CGColorSpaceCreateWithName(kCGColorSpaceSRGB); });
    return space;
}

// The camera stack already mirrors the stream for macOS front-camera clients; Liuqin mirrors its
// own copy too (preview and recording), so it shows the same orientation as Photo Booth and others.
static void liuqinCameraFlipBgraHorizontal(uint8_t *bgra, uint32_t width, uint32_t height, size_t stride) {
    for (uint32_t y = 0; y < height; ++y) {
        uint32_t *row = (uint32_t *)(bgra + (size_t)y * stride);
        for (uint32_t x = 0; x < width / 2u; ++x) {
            const uint32_t tmp = row[x];
            row[x] = row[width - 1u - x];
            row[width - 1u - x] = tmp;
        }
    }
}

@implementation LiuqinCameraClient {
    io_connect_t _connection;
    mach_vm_address_t _ring;
    mach_vm_size_t _length;
    BOOL _started;
    kern_return_t _lastError;
    uint16_t *_linBuf;
    size_t _linCap;
    uint8_t *_bgraBuf;
    size_t _bgraCap;
    LiuqinIspAwbState _awb;
    float _exposureCompensation;
    float _contrast;
    float _saturation;
    float _blackLevel;
    float _whiteLevel;
    BOOL _whiteBalanceAuto;
    float _whiteBalanceBalance;
    float _whiteBalanceGreenRed;
    BOOL _mirror;
}
@synthesize lastError = _lastError;
@synthesize exposureCompensation = _exposureCompensation;
@synthesize contrast = _contrast;
@synthesize saturation = _saturation;
@synthesize blackLevel = _blackLevel;
@synthesize whiteLevel = _whiteLevel;
@synthesize whiteBalanceAuto = _whiteBalanceAuto;
@synthesize whiteBalanceBalance = _whiteBalanceBalance;
@synthesize whiteBalanceGreenRed = _whiteBalanceGreenRed;
@synthesize mirror = _mirror;

- (instancetype)init {
    self = [super init];
    if (self) {
        LiuqinIspTuning t = liuqinTuningBuiltinDefaults();
        liuqinTuningLoadDefault(&t);
        _exposureCompensation = t.exposure_ev;
        _contrast = t.contrast;
        _saturation = t.saturation;
        _blackLevel = t.black_level;
        _whiteLevel = t.white_level;
        _whiteBalanceAuto = t.wb_auto >= 0.5f;
        _whiteBalanceBalance = t.wb_balance;
        _whiteBalanceGreenRed = t.wb_green_red;
        _mirror = t.flip_h >= 0.5f;
    }
    return self;
}

- (BOOL)setLensPosition:(uint32_t)position {
    if (!_started || position > 1023u) return NO;
    Sm8475CameraLiveLensArgs args = {kSm8475CameraLiveVersion, position};
    Sm8475CameraLiveLensState state = {0};
    size_t stateSize = sizeof state;
    _lastError = IOConnectCallStructMethod(_connection, kSm8475CameraLiveLens, &args, sizeof args, &state, &stateSize);
    return _lastError == KERN_SUCCESS && stateSize == sizeof state && state.state == kSm8475CameraLensOn;
}

- (BOOL)open {
    io_service_t service = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("Sm8475Camera"));
    if (!service) { _lastError = kIOReturnNotFound; return NO; }
    _lastError = IOServiceOpen(service, mach_task_self(), 0, &_connection);
    IOObjectRelease(service);
    return !_lastError;
}

- (BOOL)start:(unsigned)sensor {
    _awb = (LiuqinIspAwbState){0};
    Sm8475CameraLiveStartArgs args = {kSm8475CameraLiveVersion, sensor};
    _lastError = IOConnectCallStructMethod(_connection, kSm8475CameraLiveStart, &args, sizeof args, NULL, NULL);
    if (_lastError) return NO;
    _started = YES;
    _lastError = IOConnectMapMemory64(_connection, kSm8475CameraMemoryRing, mach_task_self(), &_ring, &_length,
                                    kIOMapAnywhere | kIOMapReadOnly);
    return !_lastError;
}

- (NSBitmapImageRep *)frame {
    return [self frameWithVideoCallback:nil];
}

- (NSBitmapImageRep *)frameWithVideoCallback:(void (^)(const uint8_t *, uint32_t, uint32_t, size_t, uint64_t))callback {
    Sm8475CameraLiveFrame f = {0}; size_t size = sizeof f;
    _lastError = IOConnectCallStructMethod(_connection, kSm8475CameraLiveWait, NULL, 0, &f, &size);
    if (_lastError) return nil;
    NSBitmapImageRep *image = nil;
    const uint64_t offset = (uint64_t)f.slot * kSm8475CameraSlotBytes;
    uint32_t w = 0, h = 0;
    if (size == sizeof f && offset <= _length &&
        liuqinCameraFrameValid(&f, (size_t)(_length - offset)) &&
        liuqinCameraDefaultSize(&f, &w, &h) == 0) {
        const size_t needLin = (size_t)f.width * f.height;
        const size_t needBgra = (size_t)w * h * 4u;
        if (needLin > _linCap) {
            uint16_t *next = (uint16_t *)realloc(_linBuf, needLin * sizeof(uint16_t));
            if (next) { _linBuf = next; _linCap = needLin; }
        }
        if (needBgra > _bgraCap) {
            uint8_t *next = (uint8_t *)realloc(_bgraBuf, needBgra);
            if (next) { _bgraBuf = next; _bgraCap = needBgra; }
        }
        const LiuqinIspTuning tuning = {
            _exposureCompensation, _contrast, _saturation, _blackLevel, _whiteLevel,
            _whiteBalanceAuto ? 1.0f : 0.0f, _whiteBalanceBalance, _whiteBalanceGreenRed,
            _mirror ? 1.0f : 0.0f,
        };
        if (_linBuf && _linCap >= needLin && _bgraBuf && _bgraCap >= needBgra &&
            liuqinCameraRenderBgraTuned(&f, (const uint8_t *)(uintptr_t)(_ring + offset), (size_t)(_length - offset),
                                        _linBuf, _linCap, &_awb, _bgraBuf, (size_t)w * 4u, w, h, &tuning) == 0) {
            liuqinCameraFlipBgraHorizontal(_bgraBuf, w, h, (size_t)w * 4u);
            if (callback) callback(_bgraBuf, w, h, (size_t)w * 4u, clock_gettime_nsec_np(CLOCK_UPTIME_RAW));
            CFDataRef data = CFDataCreate(kCFAllocatorDefault, _bgraBuf, (CFIndex)needBgra);
            CGDataProviderRef provider = data ? CGDataProviderCreateWithCFData(data) : NULL;
            CGColorSpaceRef srgb = liuqinCameraSrgbSpace();
            const CGBitmapInfo info = (CGBitmapInfo)kCGBitmapByteOrder32Little | (CGBitmapInfo)kCGImageAlphaNoneSkipFirst;
            CGImageRef cg = (provider && srgb)
                ? CGImageCreate(w, h, 8, 32, (size_t)w * 4u, srgb, info, provider, NULL, false, kCGRenderingIntentDefault)
                : NULL;
            if (cg) image = [[NSBitmapImageRep alloc] initWithCGImage:cg];
            if (cg) CGImageRelease(cg);
            if (provider) CGDataProviderRelease(provider);
            if (data) CFRelease(data);
        }
        if (!image) _lastError = kIOReturnNoMemory;
    } else _lastError = kIOReturnBadArgument;
    Sm8475CameraLiveReleaseArgs release = {kSm8475CameraLiveVersion, f.slot, f.sequence};
    kern_return_t rc = IOConnectCallStructMethod(_connection, kSm8475CameraLiveRelease, &release, sizeof release, NULL, NULL);
    if (rc) { _lastError = rc; return nil; }
    return image;
}

- (void)close {
    if (_started) {
        Sm8475CameraLiveStatus status = {0}; size_t size = sizeof status;
        IOConnectCallStructMethod(_connection, kSm8475CameraLiveStop, NULL, 0, &status, &size);
        _started = NO;
    }
    if (_ring) { IOConnectUnmapMemory64(_connection, kSm8475CameraMemoryRing, mach_task_self(), _ring); _ring = 0; }
    if (_connection) { IOServiceClose(_connection); _connection = 0; }
    free(_linBuf); _linBuf = NULL; _linCap = 0;
    free(_bgraBuf); _bgraBuf = NULL; _bgraCap = 0;
    _awb = (LiuqinIspAwbState){0};
}

- (void)dealloc { [self close]; }
@end
