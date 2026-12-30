// SPDX-License-Identifier: BSD-2-Clause-Patent
// Ported from onepluspad-2pro-macos userland/camera-extension/ErhaiCameraExtension.m.
// System-wide CoreMediaIO camera extension for the Xiaomi Pad 6 Pro (liuqin).
// Exposes the single rear S5KJN1 as "Back Camera".
// Bridges Sm8475CameraUserClient ABI 2 live RAW10 frames directly into
// IOSurface-backed BT.709 420v / BGRA CMSampleBuffers for macOS apps.

#import <AVFoundation/AVError.h>
#import <CoreFoundation/CoreFoundation.h>
#import <CoreMedia/CoreMedia.h>
#import <CoreMediaIO/CoreMediaIO.h>
#import <CoreVideo/CoreVideo.h>
#import <Foundation/Foundation.h>
#import <IOKit/IOKitLib.h>
#import <mach/mach_time.h>
#import <os/log.h>
#import <stdatomic.h>
#include <errno.h>
#include <unistd.h>

#include "LiuqinCameraIsp.h"
#include "Sm8475CameraABI.h"
#include "LiuqinTuningStore.h"

static os_log_t gLog;

enum {
  kLiuqinFormat720pBgra = 0,
  kLiuqinFormat960pBgra = 1,
  kLiuqinFormatVgaBgra = 2,
  kLiuqinFormatCount = 3,
};

// The rear S5KJN1 streams 4080x3060 RAW10 at a fixed 30.0 fps (drivers/QcomCamera/S5kjn1Tables.h);
// the ISP scales each frame into the advertised output formats.
enum {
  kLiuqinFps = 30,
  kLiuqinPoolBuffers = 24,
  kLiuqinTransportBuiltIn = 'bltn', // kIOAudioDeviceTransportTypeBuiltIn
  kLiuqinTransportOther = 'othr',   // kIOAudioDeviceTransportTypeOther
};

typedef struct {
  io_connect_t conn;
  mach_vm_address_t ringAddr;
  mach_vm_size_t ringLen;
} LiuqinLiveSession;

typedef struct {
  uint32_t width;
  uint32_t height;
  OSType pixelFormat;
  int is420v;
} LiuqinFormatSpec;

// Expose 32BGRA formats: CoreMediaIO still delivers them as IOSurface-backed
// CVPixelBuffers, and AVFoundation apps (Photo Booth/FaceTime) consume them
// without the 420v conversion path that showed a black preview on this GPU stack.
static const LiuqinFormatSpec kFormats[kLiuqinFormatCount] = {
    {1280, 720, kCVPixelFormatType_32BGRA, 0},
    {1280, 960, kCVPixelFormatType_32BGRA, 0},
    {640, 480, kCVPixelFormatType_32BGRA, 0},
};

static NSString *liuqinSystemCountryCode(void)
{
  // Running under _cmiodalassistants: read system-wide /Library/Preferences/.GlobalPreferences before daemon locale.
  CFPropertyListRef country = CFPreferencesCopyValue(CFSTR("Country"), kCFPreferencesAnyApplication,
                                                     kCFPreferencesAnyUser, kCFPreferencesAnyHost);
  if (country) {
    NSString *cc = (CFGetTypeID(country) == CFStringGetTypeID()) ? [(__bridge NSString *)country copy] : nil;
    CFRelease(country);
    if (cc.length == 2) return cc;
  }
  CFPropertyListRef localeId = CFPreferencesCopyValue(CFSTR("AppleLocale"), kCFPreferencesAnyApplication,
                                                      kCFPreferencesAnyUser, kCFPreferencesAnyHost);
  if (localeId) {
    NSString *ident = (CFGetTypeID(localeId) == CFStringGetTypeID()) ? [(__bridge NSString *)localeId copy] : nil;
    CFRelease(localeId);
    if (ident.length) {
      NSString *cc = [[NSLocale localeWithLocaleIdentifier:ident] objectForKey:NSLocaleCountryCode];
      if (cc.length == 2) return cc;
    }
  }
  return [[NSLocale autoupdatingCurrentLocale] objectForKey:NSLocaleCountryCode];
}

static uint32_t liuqinPreferredAntiBandingHz(void)
{
  // Explicit system-wide override: /Library/Preferences/org.unixnu.liuqin.camera.extension.plist (AntiBandingHz: 0, 50, or 60).
  CFPropertyListRef pref = CFPreferencesCopyValue(CFSTR("AntiBandingHz"), CFSTR("org.unixnu.liuqin.camera.extension"),
                                                  kCFPreferencesAnyUser, kCFPreferencesAnyHost);
  if (pref) {
    int64_t v = -1;
    if (CFGetTypeID(pref) == CFNumberGetTypeID()) CFNumberGetValue((CFNumberRef)pref, kCFNumberSInt64Type, &v);
    CFRelease(pref);
    if (v == 0 || v == 50 || v == 60) return (uint32_t)v;
  }
  NSString *cc = liuqinSystemCountryCode();
  if (cc) {
    // Regions on 60 Hz AC mains (IEC World Plugs reference); default 50 Hz elsewhere.
    static NSSet<NSString *> *hz60 = nil;
    static dispatch_once_t once;
    dispatch_once(&once, ^{
      hz60 = [NSSet setWithObjects:
          @"US", @"CA", @"MX", @"TW", @"KR", @"PH", @"BR", @"CO", @"PE", @"VE", @"SA",
          @"PA", @"CR", @"DO", @"EC", @"GT", @"HN", @"NI", @"PR", @"SV", @"TT", @"JM",
          @"BS", @"BB", @"BM", @"BZ", @"GY", @"SR", @"GU", @"VI", @"AS", @"MP", @"FM",
          @"MH", @"PW", nil];
    });
    if ([hz60 containsObject:cc.uppercaseString]) return 60u;
  }
  return 50u;
}

static uint64_t liuqinTicksToNs(uint64_t ticks)
{
  static mach_timebase_info_data_t tb = {0, 0};
  static dispatch_once_t once;
  dispatch_once(&once, ^{
    mach_timebase_info(&tb);
  });
  if (!tb.denom) return ticks;
  return (uint64_t)(((__uint128_t)ticks * tb.numer) / tb.denom);
}

static NSDictionary *liuqinTimeDict(CMTime t)
{
  return CFBridgingRelease(CMTimeCopyAsDictionary(t, kCFAllocatorDefault));
}

static BOOL liuqinMakeFormatDescription(const LiuqinFormatSpec *spec, CMFormatDescriptionRef *outDesc)
{
  NSDictionary *ext = nil;
  if (spec->is420v) {
    ext = @{
      (__bridge NSString *)kCMFormatDescriptionExtension_ColorPrimaries :
          (__bridge NSString *)kCMFormatDescriptionColorPrimaries_ITU_R_709_2,
      (__bridge NSString *)kCMFormatDescriptionExtension_TransferFunction :
          (__bridge NSString *)kCMFormatDescriptionTransferFunction_ITU_R_709_2,
      (__bridge NSString *)kCMFormatDescriptionExtension_YCbCrMatrix :
          (__bridge NSString *)kCMFormatDescriptionYCbCrMatrix_ITU_R_709_2,
    };
  }
  OSStatus st = CMVideoFormatDescriptionCreate(kCFAllocatorDefault, spec->pixelFormat,
                                               (int32_t)spec->width, (int32_t)spec->height,
                                               (__bridge CFDictionaryRef)ext, outDesc);
  return st == noErr && *outDesc != NULL;
}

static BOOL liuqinMakePool(const LiuqinFormatSpec *spec, CVPixelBufferPoolRef *outPool)
{
  NSDictionary *poolAttrs = @{
    (__bridge NSString *)kCVPixelBufferPoolMinimumBufferCountKey : @(kLiuqinPoolBuffers),
  };
  // IOSurface-backed BGRA (required by the CoreMediaIO DAL).
  NSDictionary *pbAttrs = @{
    (__bridge NSString *)kCVPixelBufferPixelFormatTypeKey : @(spec->pixelFormat),
    (__bridge NSString *)kCVPixelBufferWidthKey : @(spec->width),
    (__bridge NSString *)kCVPixelBufferHeightKey : @(spec->height),
    (__bridge NSString *)kCVPixelBufferIOSurfacePropertiesKey : @{},
    (__bridge NSString *)kCVPixelBufferMetalCompatibilityKey : @YES,
    (__bridge NSString *)kCVPixelBufferCGImageCompatibilityKey : @YES,
    (__bridge NSString *)kCVPixelBufferCGBitmapContextCompatibilityKey : @YES,
  };
  CVReturn cvr = CVPixelBufferPoolCreate(kCFAllocatorDefault, (__bridge CFDictionaryRef)poolAttrs,
                                         (__bridge CFDictionaryRef)pbAttrs, outPool);
  return cvr == kCVReturnSuccess && *outPool != NULL;
}

static void liuqinAttachColorSpace(CVPixelBufferRef pb, int is420v)
{
  if (!is420v) return;
  CVBufferSetAttachment(pb, kCVImageBufferColorPrimariesKey, kCVImageBufferColorPrimaries_ITU_R_709_2,
                        kCVAttachmentMode_ShouldPropagate);
  CVBufferSetAttachment(pb, kCVImageBufferTransferFunctionKey, kCVImageBufferTransferFunction_ITU_R_709_2,
                        kCVAttachmentMode_ShouldPropagate);
  CVBufferSetAttachment(pb, kCVImageBufferYCbCrMatrixKey, kCVImageBufferYCbCrMatrix_ITU_R_709_2,
                        kCVAttachmentMode_ShouldPropagate);
}

// ----------------------------------------------------------------------------- Stream Source

@interface LiuqinCameraStreamSource : NSObject <CMIOExtensionStreamSource>
@property(nonatomic, strong) CMIOExtensionStream *stream;
@property(nonatomic, readonly) uint32_t sensor;
- (instancetype)initWithLocalizedName:(NSString *)name
                             streamID:(NSUUID *)streamID
                               sensor:(uint32_t)sensor;
@end

@implementation LiuqinCameraStreamSource {
  uint32_t _sensor;
  NSArray<CMIOExtensionStreamFormat *> *_formats;
  CMFormatDescriptionRef _descs[kLiuqinFormatCount];
  CVPixelBufferPoolRef _pools[kLiuqinFormatCount];

  NSObject *_stateLock;
  NSUInteger _activeFormatIndex;
  CMTime _frameDuration;
  CMTime _maxFrameDuration;

  NSObject *_lifecycleLock;
  uint64_t _nextGen;
  _Atomic(uint64_t) _activeGen;
  dispatch_queue_t _captureQueue;
  dispatch_group_t _captureGroup;
}

@synthesize stream = _stream;
@synthesize sensor = _sensor;

- (instancetype)initWithLocalizedName:(NSString *)name
                             streamID:(NSUUID *)streamID
                               sensor:(uint32_t)sensor
{
  self = [super init];
  if (!self) return nil;
  _sensor = sensor;
  _stateLock = [NSObject new];
  _lifecycleLock = [NSObject new];
  _activeFormatIndex = kLiuqinFormat720pBgra;
  _frameDuration = CMTimeMake(1, kLiuqinFps);
  _maxFrameDuration = CMTimeMake(1, kLiuqinFps);
  _nextGen = 0;
  atomic_init(&_activeGen, 0);

  dispatch_queue_attr_t qattr =
      dispatch_queue_attr_make_with_qos_class(DISPATCH_QUEUE_SERIAL, QOS_CLASS_USER_INITIATED, 0);
  _captureQueue = dispatch_queue_create("org.unixnu.liuqin.camera.capture", qattr);
  _captureGroup = dispatch_group_create();

  NSMutableArray<CMIOExtensionStreamFormat *> *fmts = [NSMutableArray arrayWithCapacity:kLiuqinFormatCount];
  for (NSUInteger i = 0; i < kLiuqinFormatCount; ++i) {
    if (!liuqinMakeFormatDescription(&kFormats[i], &_descs[i]) || !liuqinMakePool(&kFormats[i], &_pools[i])) {
      os_log_error(gLog, "failed to create format/pool %lu", (unsigned long)i);
      return nil;
    }
    CMIOExtensionStreamFormat *fmt =
        [CMIOExtensionStreamFormat streamFormatWithFormatDescription:_descs[i]
                                                    maxFrameDuration:CMTimeMake(1, kLiuqinFps)
                                                    minFrameDuration:CMTimeMake(1, kLiuqinFps)
                                                 validFrameDurations:nil];
    [fmts addObject:fmt];
  }
  _formats = [fmts copy];
  _stream = [CMIOExtensionStream streamWithLocalizedName:name
                                                streamID:streamID
                                               direction:CMIOExtensionStreamDirectionSource
                                               clockType:CMIOExtensionStreamClockTypeHostTime
                                                  source:self];
  return self;
}

- (void)dealloc
{
  [self stopStreamAndReturnError:NULL];
  for (NSUInteger i = 0; i < kLiuqinFormatCount; ++i) {
    if (_descs[i]) CFRelease(_descs[i]);
    if (_pools[i]) CVPixelBufferPoolRelease(_pools[i]);
  }
}

- (NSArray<CMIOExtensionStreamFormat *> *)formats
{
  return _formats;
}

- (NSSet<CMIOExtensionProperty> *)availableProperties
{
  return [NSSet setWithObjects:
      CMIOExtensionPropertyStreamActiveFormatIndex,
      CMIOExtensionPropertyStreamFrameDuration,
      CMIOExtensionPropertyStreamMaxFrameDuration,
      nil];
}

- (CMIOExtensionStreamProperties *)streamPropertiesForProperties:(NSSet<CMIOExtensionProperty> *)properties
                                                           error:(NSError **)outError
{
  (void)outError;
  CMIOExtensionStreamProperties *p = [CMIOExtensionStreamProperties streamPropertiesWithDictionary:@{}];
  @synchronized(_stateLock) {
    if ([properties containsObject:CMIOExtensionPropertyStreamActiveFormatIndex])
      p.activeFormatIndex = @(_activeFormatIndex);
    if ([properties containsObject:CMIOExtensionPropertyStreamFrameDuration])
      p.frameDuration = liuqinTimeDict(_frameDuration);
    if ([properties containsObject:CMIOExtensionPropertyStreamMaxFrameDuration])
      p.maxFrameDuration = liuqinTimeDict(_maxFrameDuration);
  }
  return p;
}

- (BOOL)setStreamProperties:(CMIOExtensionStreamProperties *)streamProperties error:(NSError **)outError
{
  // Validate all requested properties before mutating any state so rejected calls stay atomic.
  BOOL setFmt = NO;
  NSUInteger nextFmt = 0;
  if (streamProperties.activeFormatIndex) {
    NSInteger idx = streamProperties.activeFormatIndex.integerValue;
    if (idx < 0 || idx >= kLiuqinFormatCount) {
      if (outError) {
        *outError = [NSError errorWithDomain:NSOSStatusErrorDomain code:paramErr userInfo:nil];
      }
      return NO;
    }
    setFmt = YES;
    nextFmt = (NSUInteger)idx;
  }
  BOOL setDur = NO;
  if (streamProperties.frameDuration) {
    CMTime d = CMTimeMakeFromDictionary((__bridge CFDictionaryRef)streamProperties.frameDuration);
    if (!CMTIME_IS_NUMERIC(d) || d.value <= 0 || d.timescale <= 0) {
      if (outError) {
        *outError = [NSError errorWithDomain:NSOSStatusErrorDomain code:paramErr userInfo:nil];
      }
      return NO;
    }
    setDur = YES;
  }
  BOOL setMaxDur = NO;
  if (streamProperties.maxFrameDuration) {
    CMTime d = CMTimeMakeFromDictionary((__bridge CFDictionaryRef)streamProperties.maxFrameDuration);
    if (!CMTIME_IS_NUMERIC(d) || d.value <= 0 || d.timescale <= 0) {
      if (outError) {
        *outError = [NSError errorWithDomain:NSOSStatusErrorDomain code:paramErr userInfo:nil];
      }
      return NO;
    }
    setMaxDur = YES;
  }

  NSMutableDictionary<CMIOExtensionProperty, CMIOExtensionPropertyState *> *changed = [NSMutableDictionary dictionary];
  const CMTime fixedDur = CMTimeMake(1, kLiuqinFps);
  @synchronized(_stateLock) {
    if (setFmt) {
      _activeFormatIndex = nextFmt;
      os_log(gLog, "active format index=%lu (%ux%u BGRA)", (unsigned long)nextFmt,
             kFormats[nextFmt].width, kFormats[nextFmt].height);
      changed[CMIOExtensionPropertyStreamActiveFormatIndex] =
          [CMIOExtensionPropertyState propertyStateWithValue:@(_activeFormatIndex)];
    }
    if (setDur) {
      // Sensor live mode is fixed at 30 fps; clamp accepted requests to the supported hardware duration.
      _frameDuration = fixedDur;
      changed[CMIOExtensionPropertyStreamFrameDuration] =
          [CMIOExtensionPropertyState propertyStateWithValue:liuqinTimeDict(_frameDuration)];
    }
    if (setMaxDur) {
      _maxFrameDuration = fixedDur;
      changed[CMIOExtensionPropertyStreamMaxFrameDuration] =
          [CMIOExtensionPropertyState propertyStateWithValue:liuqinTimeDict(_maxFrameDuration)];
    }
  }
  if (changed.count) [self.stream notifyPropertiesChanged:changed];
  return YES;
}

- (BOOL)authorizedToStartStreamForClient:(CMIOExtensionClient *)client
{
  (void)client;
  return YES;
}

- (BOOL)isActiveGeneration:(uint64_t)gen
{
  return atomic_load(&_activeGen) == gen;
}

- (BOOL)sleepInterruptibleMs:(uint32_t)totalMs generation:(uint64_t)gen
{
  // 50 ms wake slice (1/5 of Sm8475CameraABI.h LiveWait 250 ms timeout in Sm8475Camera.cpp) so stopStream exits promptly.
  const uint32_t stepMs = 50u;
  for (uint32_t elapsed = 0; elapsed < totalMs; elapsed += stepMs) {
    if (![self isActiveGeneration:gen]) return NO;
    // Interruptible 50 ms step matching 1/5 of Sm8475CameraABI.h LiveWait (250 ms).
    usleep(stepMs * 1000u);
  }
  return [self isActiveGeneration:gen];
}

- (BOOL)openLiveSession:(LiuqinLiveSession *)outSession error:(NSError **)outError
{
  memset(outSession, 0, sizeof(*outSession));
  io_service_t service = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("Sm8475Camera"));
  if (!service) {
    os_log_error(gLog, "Sm8475Camera IOService not found");
    if (outError) {
      *outError = [NSError errorWithDomain:NSOSStatusErrorDomain code:AVErrorDeviceNotConnected userInfo:nil];
    }
    return NO;
  }

  io_connect_t conn = 0;
  kern_return_t kr = IOServiceOpen(service, mach_task_self(), 0, &conn);
  IOObjectRelease(service);
  if (kr != KERN_SUCCESS || !conn) {
    os_log_error(gLog, "Sm8475Camera IOServiceOpen failed: 0x%x", kr);
    if (outError) {
      const NSInteger code = (kr == kIOReturnNoMemory) ? AVErrorOutOfMemory : AVErrorUnknown;
      *outError = [NSError errorWithDomain:NSOSStatusErrorDomain code:code userInfo:nil];
    }
    return NO;
  }

  const uint32_t antiBandingHz = liuqinPreferredAntiBandingHz();
  kern_return_t propKr = IOConnectSetCFProperty(conn, CFSTR("AntiBandingHz"), (__bridge CFNumberRef)@(antiBandingHz));
  if (propKr != KERN_SUCCESS) {
    os_log(gLog, "AntiBandingHz=%u property not applied (0x%x); continuing with kernel default", antiBandingHz, propKr);
  }

  Sm8475CameraLiveStartArgs startArgs = {kSm8475CameraLiveVersion, _sensor};
  kr = IOConnectCallStructMethod(conn, kSm8475CameraLiveStart, &startArgs, sizeof(startArgs), NULL, NULL);
  if (kr != KERN_SUCCESS) {
    IOServiceClose(conn);
    NSInteger code = AVErrorUnknown;
    if (kr == kIOReturnBusy) {
      code = AVErrorDeviceInUseByAnotherApplication;
      os_log(gLog, "kSm8475CameraLiveStart(sensor=%u) busy (0x%x): driver live stream unavailable", _sensor, kr);
    } else {
      if (kr == kIOReturnNoMemory) code = AVErrorOutOfMemory;
      os_log_error(gLog, "kSm8475CameraLiveStart(sensor=%u) failed: 0x%x", _sensor, kr);
    }
    if (outError) {
      *outError = [NSError errorWithDomain:NSOSStatusErrorDomain code:code userInfo:nil];
    }
    return NO;
  }

  mach_vm_address_t ringAddr = 0;
  mach_vm_size_t ringLen = 0;
  kr = IOConnectMapMemory64(conn, kSm8475CameraMemoryRing, mach_task_self(), &ringAddr, &ringLen,
                            kIOMapAnywhere | kIOMapReadOnly);
  if (kr != KERN_SUCCESS || !ringAddr) {
    os_log_error(gLog, "IOConnectMapMemory64(ring) failed: 0x%x", kr);
    Sm8475CameraLiveStatus st = {0};
    size_t stSize = sizeof(st);
    IOConnectCallStructMethod(conn, kSm8475CameraLiveStop, NULL, 0, &st, &stSize);
    IOServiceClose(conn);
    if (outError) {
      const NSInteger code = (kr == kIOReturnNoMemory) ? AVErrorOutOfMemory : AVErrorUnknown;
      *outError = [NSError errorWithDomain:NSOSStatusErrorDomain code:code userInfo:nil];
    }
    return NO;
  }

  outSession->conn = conn;
  outSession->ringAddr = ringAddr;
  outSession->ringLen = ringLen;
  return YES;
}

- (void)closeLiveSession:(LiuqinLiveSession *)session
                    sent:(uint64_t)sessionSent
                  stopOk:(BOOL *)outStopOk
                hwUnsafe:(BOOL *)outHwUnsafe
            streamFailed:(BOOL *)outStreamFailed
{
  Sm8475CameraLiveStatus st = {0};
  size_t stSize = sizeof(st);
  kern_return_t kr = IOConnectCallStructMethod(session->conn, kSm8475CameraLiveStop, NULL, 0, &st, &stSize);
  IOConnectUnmapMemory64(session->conn, kSm8475CameraMemoryRing, mach_task_self(), session->ringAddr);
  IOServiceClose(session->conn);
  memset(session, 0, sizeof(*session));
  os_log(gLog,
         "ABI 2 live stream stopped sensor=%u sent=%llu stopRc=0x%x state=%u step=%u cleanOff=%u produced=%llu dropped=%llu",
         _sensor, (unsigned long long)sessionSent, kr, st.state, st.failedStep, st.cleanOff,
         (unsigned long long)st.produced, (unsigned long long)st.dropped);

  // Fail closed: stop immediately on unconfirmed teardown, hardware/SMMU/guard fault, or failed sensor stream.
  const BOOL stopOk = (kr == KERN_SUCCESS && stSize == sizeof(st));
  const BOOL hwUnsafe = (!stopOk || !st.cleanOff || st.guardFault || st.smmuFault);
  const BOOL streamFailed = (stopOk && (st.state == kSm8475CameraFailed || st.failedStep != 0));
  if (outStopOk) *outStopOk = stopOk;
  if (outHwUnsafe) *outHwUnsafe = hwUnsafe;
  if (outStreamFailed) *outStreamFailed = streamFailed;
}

- (void)captureLoopForGeneration:(uint64_t)gen initialSession:(LiuqinLiveSession)initialSession
{
  uint16_t *linBuf = NULL;
  size_t linCap = 0;
  LiuqinIspDenoiseBuf denoiseBuf = {0};
  uint64_t totalSent = 0;
  uint64_t lastPtsNs = 0;
  unsigned consecutiveReconnects = 0;
  const unsigned kMaxReconnects = 3u;
  LiuqinLiveSession session = initialSession;
  BOOL haveSession = (session.conn != 0);

  while ([self isActiveGeneration:gen]) {
    @autoreleasepool {
    if (!haveSession) {
      if (![self openLiveSession:&session error:NULL]) break;
      haveSession = YES;
    }
    const io_connect_t conn = session.conn;
    const mach_vm_address_t ringAddr = session.ringAddr;
    const mach_vm_size_t ringLen = session.ringLen;

    os_log(gLog, "ABI 2 live stream started sensor=%u ring=%llu bytes", _sensor, (unsigned long long)ringLen);

    LiuqinIspAwbState awb = {0};
    LiuqinIspTuning tuning = liuqinTuningBuiltinDefaults();
    liuqinTuningLoadDefault(&tuning);
    liuqinIspDenoiseReset(&denoiseBuf);
    uint64_t sessionSent = 0;
    uint64_t prevSeq = 0;
    BOOL haveSeq = NO;
    BOOL needReconnect = NO;
    BOOL hadDrop = NO;
    NSDictionary *poolAux = @{(__bridge NSString *)kCVPixelBufferPoolAllocationThresholdKey : @(kLiuqinPoolBuffers)};

    while ([self isActiveGeneration:gen]) {
      @autoreleasepool {
        Sm8475CameraLiveFrame f = {0};
        size_t fSize = sizeof(f);
        kern_return_t kr = IOConnectCallStructMethod(conn, kSm8475CameraLiveWait, NULL, 0, &f, &fSize);
        if (kr == kIOReturnTimeout) continue;
        if (kr != KERN_SUCCESS) {
          if ((kr == kIOReturnNotOpen || kr == kIOReturnAborted) && [self isActiveGeneration:gen]) {
            os_log(gLog, "kSm8475CameraLiveWait interrupted (0x%x); checking stop status before reconnect", kr);
            needReconnect = YES;
          } else {
            os_log_error(gLog, "kSm8475CameraLiveWait failed: 0x%x", kr);
          }
          break;
        }

        const uint64_t offset = (uint64_t)f.slot * kSm8475CameraSlotBytes;
        const BOOL valid = (fSize == sizeof(f) && f.version == kSm8475CameraLiveVersion &&
                            f.sensor == _sensor && liuqinIspSensorParams(f.sensor) != NULL &&
                            f.slot < kSm8475CameraSlots && f.width >= 8 && f.height >= 8 &&
                            (f.width & 3u) == 0 && (f.height & 1u) == 0 && f.bayer < 4u && f.black < 1023u &&
                            f.stride >= (uint64_t)(f.width / 4u) * 5u &&
                            (uint64_t)f.stride * f.height <= f.bytes &&
                            f.bytes <= kSm8475CameraSlotBytes &&
                            offset <= ringLen && f.bytes <= ringLen - offset);

        if (valid && [self isActiveGeneration:gen]) {
          if (haveSeq && f.sequence > prevSeq + 1u) hadDrop = YES;
          prevSeq = f.sequence;
          haveSeq = YES;
          const size_t need = (size_t)f.width * f.height;
          if (need > linCap) {
            uint16_t *nextBuf = (uint16_t *)realloc(linBuf, need * sizeof(uint16_t));
            if (nextBuf) {
              linBuf = nextBuf;
              linCap = need;
            }
          }

          NSUInteger fmtIdx = kLiuqinFormat720pBgra;
          CMTime frameDur = CMTimeMake(1, kLiuqinFps);
          @synchronized(_stateLock) {
            fmtIdx = _activeFormatIndex;
            frameDur = _frameDuration;
          }
          const LiuqinFormatSpec *spec = &kFormats[fmtIdx];

          CVPixelBufferRef pb = NULL;
          CVReturn cvr = CVPixelBufferPoolCreatePixelBufferWithAuxAttributes(
              kCFAllocatorDefault, _pools[fmtIdx], (__bridge CFDictionaryRef)poolAux, &pb);

          if (cvr == kCVReturnSuccess && pb && linBuf && linCap >= need) {
            liuqinAttachColorSpace(pb, spec->is420v);
            if (CVPixelBufferLockBaseAddress(pb, 0) == kCVReturnSuccess) {
              uint8_t *p0 = NULL;
              uint8_t *p1 = NULL;
              size_t s0 = 0, s1 = 0;
              if (spec->is420v) {
                p0 = (uint8_t *)CVPixelBufferGetBaseAddressOfPlane(pb, 0);
                p1 = (uint8_t *)CVPixelBufferGetBaseAddressOfPlane(pb, 1);
                s0 = CVPixelBufferGetBytesPerRowOfPlane(pb, 0);
                s1 = CVPixelBufferGetBytesPerRowOfPlane(pb, 1);
              } else {
                p0 = (uint8_t *)CVPixelBufferGetBaseAddress(pb);
                s0 = CVPixelBufferGetBytesPerRow(pb);
              }

              const uint8_t *rawPtr = (const uint8_t *)(uintptr_t)(ringAddr + offset);
              const float sensorGain = liuqinIspSensorGain(f.gain, f.gainUnit);
              int ispRc = liuqinIspRenderSensorTuned(_sensor, rawPtr, f.bytes, f.width, f.height, f.stride, f.bayer, f.black,
                                                    linBuf, linCap, &awb, sensorGain, f.exposure, &denoiseBuf,
                                                    spec->is420v, p0, s0, p1, s1, spec->width, spec->height, &tuning);
              uint32_t centerPixel = 0, sampleAvg = 0;
              if (!spec->is420v && p0) {
                const uint32_t *row = (const uint32_t *)(p0 + (size_t)(spec->height / 2u) * s0);
                centerPixel = row[spec->width / 2u];
                uint64_t acc = 0; uint32_t cnt = 0;
                for (uint32_t sy = 0; sy < spec->height; sy += (spec->height / 8u ? spec->height / 8u : 1u)) {
                  const uint32_t *r = (const uint32_t *)(p0 + (size_t)sy * s0);
                  for (uint32_t sx = 0; sx < spec->width; sx += (spec->width / 16u ? spec->width / 16u : 1u)) {
                    const uint32_t v = r[sx];
                    acc += ((v >> 16) & 0xffu) + ((v >> 8) & 0xffu) + (v & 0xffu);
                    ++cnt;
                  }
                }
                sampleAvg = cnt ? (uint32_t)(acc / (cnt * 3u)) : 0u;
              }
              CVPixelBufferUnlockBaseAddress(pb, 0);

              if (ispRc == 0) {
                uint64_t hostNs = f.sofTicks ? liuqinTicksToNs(f.sofTicks) : liuqinTicksToNs(mach_absolute_time());
                if (hostNs <= lastPtsNs) hostNs = lastPtsNs + 1000ULL;
                lastPtsNs = hostNs;

                CMSampleTimingInfo timing = {
                    .duration = frameDur,
                    .presentationTimeStamp = CMTimeMake((int64_t)hostNs, 1000000000),
                    .decodeTimeStamp = kCMTimeInvalid,
                };
                CMSampleBufferRef sb = NULL;
                OSStatus st = CMSampleBufferCreateForImageBuffer(
                    kCFAllocatorDefault, pb, true, NULL, NULL, _descs[fmtIdx], &timing, &sb);
                if (st == noErr && sb) {
                  CMSetAttachment(sb, kCMSampleAttachmentKey_DisplayImmediately, kCFBooleanTrue,
                                  kCMAttachmentMode_ShouldPropagate);
                  CMIOExtensionStreamDiscontinuityFlags disc = CMIOExtensionStreamDiscontinuityFlagNone;
                  if (sessionSent == 0) disc |= CMIOExtensionStreamDiscontinuityFlagTime;
                  if (hadDrop) {
                    disc |= CMIOExtensionStreamDiscontinuityFlagSampleDropped;
                    hadDrop = NO;
                  }
                  [self.stream sendSampleBuffer:sb discontinuity:disc hostTimeInNanoseconds:hostNs];
                  CFRelease(sb);
                  ++sessionSent;
                  ++totalSent;
                  consecutiveReconnects = 0;
                  if (sessionSent == 1 || (sessionSent % 150) == 0) {
                    os_log(gLog,
                           "delivered frames=%llu sensor=%u src=%ux%u dst=%ux%u fmt=%lu exp=%u gain=%u(%.2fx) "
                           "awb=%.2f/%.2f dig=%.2f center=%08x avg=%u",
                           (unsigned long long)totalSent, _sensor, f.width, f.height, spec->width, spec->height,
                           (unsigned long)fmtIdx, f.exposure, f.gain, (double)sensorGain, awb.gainR, awb.gainB,
                           awb.digital, centerPixel, sampleAvg);
                  }
                } else {
                  hadDrop = YES;
                }
              } else {
                hadDrop = YES;
              }
            } else {
              hadDrop = YES;
            }
            CVPixelBufferRelease(pb);
          } else {
            hadDrop = YES;
            if (pb) CVPixelBufferRelease(pb);
          }
        } else if ([self isActiveGeneration:gen]) {
          hadDrop = YES;
        }

        Sm8475CameraLiveReleaseArgs rel = {kSm8475CameraLiveVersion, f.slot, f.sequence};
        kr = IOConnectCallStructMethod(conn, kSm8475CameraLiveRelease, &rel, sizeof(rel), NULL, NULL);
        if (kr != KERN_SUCCESS) {
          if (kr == kIOReturnNotOpen && [self isActiveGeneration:gen]) {
            needReconnect = YES;
          } else {
            os_log_error(gLog, "kSm8475CameraLiveRelease failed: 0x%x", kr);
          }
          break;
        }
      }
    }

    BOOL hwUnsafe = NO, streamFailed = NO;
    [self closeLiveSession:&session sent:sessionSent stopOk:NULL hwUnsafe:&hwUnsafe streamFailed:&streamFailed];
    haveSession = NO;

    if (needReconnect && !hwUnsafe && !streamFailed &&
        ++consecutiveReconnects <= kMaxReconnects && [self isActiveGeneration:gen]) {
      if ([self sleepInterruptibleMs:350u generation:gen]) continue;
    }
    break;
    }
  }

  if (haveSession) {
    [self closeLiveSession:&session sent:0 stopOk:NULL hwUnsafe:NULL streamFailed:NULL];
  }

  free(linBuf);
  liuqinIspDenoiseFree(&denoiseBuf);
  // Lock-free CAS avoids acquiring _lifecycleLock while stopStream waits on _captureGroup.
  uint64_t expected = gen;
  atomic_compare_exchange_strong(&_activeGen, &expected, 0);
}

- (BOOL)startStreamAndReturnError:(NSError **)outError
{
  @synchronized(_lifecycleLock) {
    if (atomic_load(&_activeGen) != 0) return YES;
    LiuqinLiveSession session = {0};
    if (![self openLiveSession:&session error:outError]) return NO;
    const uint64_t gen = ++_nextGen;
    os_log(gLog, "startStream sensor=%u gen=%llu", _sensor, (unsigned long long)gen);
    atomic_store(&_activeGen, gen);
    dispatch_group_async(_captureGroup, _captureQueue, ^{
      [self captureLoopForGeneration:gen initialSession:session];
    });
  }
  return YES;
}

- (BOOL)stopStreamAndReturnError:(NSError **)outError
{
  // Cover worst-case Sm8475CameraABI.h / Sm8475Camera.cpp teardown (LiveWait 250 ms + LiveStop 4000 ms + clientClose 4000 ms).
  const int64_t stopWaitNs = 9LL * NSEC_PER_SEC;
  @synchronized(_lifecycleLock) {
    if (atomic_exchange(&_activeGen, 0) != 0) {
      os_log(gLog, "stopStream sensor=%u", _sensor);
    }
    if (dispatch_group_wait(_captureGroup, dispatch_time(DISPATCH_TIME_NOW, stopWaitNs)) != 0) {
      os_log_error(gLog, "stopStream sensor=%u timed out waiting for capture teardown", _sensor);
      if (outError) {
        *outError = [NSError errorWithDomain:NSPOSIXErrorDomain code:ETIMEDOUT userInfo:nil];
      }
      return NO;
    }
  }
  return YES;
}

@end

// ----------------------------------------------------------------------------- Device Source

@interface LiuqinCameraDeviceSource : NSObject <CMIOExtensionDeviceSource>
@property(nonatomic, strong) CMIOExtensionDevice *device;
@property(nonatomic, strong) LiuqinCameraStreamSource *streamSource;
- (instancetype)initWithLocalizedName:(NSString *)name
                             deviceID:(NSUUID *)deviceID
                             streamID:(NSUUID *)streamID
                               sensor:(uint32_t)sensor
                        transportType:(uint32_t)transportType
                    canBeDefaultInput:(BOOL)canBeDefaultInput;
@end

@implementation LiuqinCameraDeviceSource {
  uint32_t _transportType;
  BOOL _canBeDefaultInput;
}

- (instancetype)initWithLocalizedName:(NSString *)name
                             deviceID:(NSUUID *)deviceID
                             streamID:(NSUUID *)streamID
                               sensor:(uint32_t)sensor
                        transportType:(uint32_t)transportType
                    canBeDefaultInput:(BOOL)canBeDefaultInput
{
  self = [super init];
  if (!self) return nil;
  _transportType = transportType;
  _canBeDefaultInput = canBeDefaultInput;
  _device = [CMIOExtensionDevice deviceWithLocalizedName:name
                                                deviceID:deviceID
                                          legacyDeviceID:deviceID.UUIDString
                                                  source:self];
  _streamSource = [[LiuqinCameraStreamSource alloc] initWithLocalizedName:name
                                                                streamID:streamID
                                                                  sensor:sensor];
  if (!_streamSource) return nil;
  NSError *err = nil;
  if (![_device addStream:_streamSource.stream error:&err]) {
    os_log_error(gLog, "addStream failed: %{public}@", err);
    return nil;
  }
  return self;
}

- (NSSet<CMIOExtensionProperty> *)availableProperties
{
  return [NSSet setWithObjects:
      CMIOExtensionPropertyDeviceModel,
      CMIOExtensionPropertyDeviceTransportType,
      CMIOExtensionPropertyDeviceIsSuspended,
      CMIOExtensionPropertyDeviceCanBeDefaultInputDevice,
      nil];
}

- (CMIOExtensionDeviceProperties *)devicePropertiesForProperties:(NSSet<CMIOExtensionProperty> *)properties
                                                           error:(NSError **)outError
{
  (void)outError;
  CMIOExtensionDeviceProperties *p = [CMIOExtensionDeviceProperties devicePropertiesWithDictionary:@{}];
  if ([properties containsObject:CMIOExtensionPropertyDeviceModel]) p.model = @"Xiaomi Pad 6 Pro";
  if ([properties containsObject:CMIOExtensionPropertyDeviceTransportType])
    p.transportType = @(_transportType);
  if ([properties containsObject:CMIOExtensionPropertyDeviceIsSuspended]) p.suspended = @NO;
  if ([properties containsObject:CMIOExtensionPropertyDeviceCanBeDefaultInputDevice]) {
    [p setPropertyState:[CMIOExtensionPropertyState
                            propertyStateWithValue:@(_canBeDefaultInput)
                                        attributes:CMIOExtensionPropertyAttributes.readOnlyPropertyAttribute]
            forProperty:CMIOExtensionPropertyDeviceCanBeDefaultInputDevice];
  }
  return p;
}

- (BOOL)setDeviceProperties:(CMIOExtensionDeviceProperties *)deviceProperties error:(NSError **)outError
{
  (void)deviceProperties;
  (void)outError;
  return YES;
}

@end

// ----------------------------------------------------------------------------- Provider Source

typedef struct {
  NSString *__unsafe_unretained name;
  NSString *__unsafe_unretained deviceUUID;
  NSString *__unsafe_unretained streamUUID;
  uint32_t sensor;
  uint32_t transportType;
  BOOL canBeDefaultInput;
} LiuqinDeviceSpec;

// AVFCapture enumerates DAL devices from an NSMutableDictionary keyed by uniqueID and picks the first
// unsuspended 'bltn' device as defaultDeviceWithMediaType:AVMediaTypeVideo, and CoreMediaIO consults
// CMIOExtensionPropertyDeviceCanBeDefaultInputDevice for kCMIOHardwarePropertyDefaultInputDevice.
// Liuqin exposes one rear camera, so it is both 'bltn' and default-eligible.
static const LiuqinDeviceSpec kDevices[] = {
    {@"Back Camera", @"4C495551-494E-4D41-9001-000000000002", @"4C495551-494E-4D41-9002-000000000002",
     kSm8475CameraRear, kLiuqinTransportBuiltIn, YES},
};

@interface LiuqinCameraProviderSource : NSObject <CMIOExtensionProviderSource>
@property(nonatomic, strong) CMIOExtensionProvider *provider;
@property(nonatomic, strong) NSArray<LiuqinCameraDeviceSource *> *deviceSources;
- (instancetype)initWithClientQueue:(dispatch_queue_t)clientQueue;
@end

@implementation LiuqinCameraProviderSource

- (instancetype)initWithClientQueue:(dispatch_queue_t)clientQueue
{
  self = [super init];
  if (!self) return nil;
  _provider = [CMIOExtensionProvider providerWithSource:self clientQueue:clientQueue];

  const NSUInteger deviceCount = sizeof(kDevices) / sizeof(kDevices[0]);
  NSMutableArray<LiuqinCameraDeviceSource *> *devs = [NSMutableArray arrayWithCapacity:deviceCount];
  for (NSUInteger i = 0; i < deviceCount; ++i) {
    const LiuqinDeviceSpec *spec = &kDevices[i];
    NSUUID *devId = [[NSUUID alloc] initWithUUIDString:spec->deviceUUID];
    NSUUID *strId = [[NSUUID alloc] initWithUUIDString:spec->streamUUID];
    LiuqinCameraDeviceSource *dev = [[LiuqinCameraDeviceSource alloc] initWithLocalizedName:spec->name
                                                                                 deviceID:devId
                                                                                 streamID:strId
                                                                                   sensor:spec->sensor
                                                                            transportType:spec->transportType
                                                                        canBeDefaultInput:spec->canBeDefaultInput];
    if (!dev) return nil;

    NSError *err = nil;
    if (![_provider addDevice:dev.device error:&err]) {
      os_log_error(gLog, "addDevice(%{public}@) failed: %{public}@", spec->name, err);
      return nil;
    }
    [devs addObject:dev];
  }
  _deviceSources = [devs copy];
  return self;
}

- (BOOL)connectClient:(CMIOExtensionClient *)client error:(NSError **)outError
{
  (void)outError;
  os_log(gLog, "client connected: %{public}@", client.clientID);
  return YES;
}

- (void)disconnectClient:(CMIOExtensionClient *)client
{
  os_log(gLog, "client disconnected: %{public}@", client.clientID);
}

- (NSSet<CMIOExtensionProperty> *)availableProperties
{
  return [NSSet setWithObjects:
      CMIOExtensionPropertyProviderName,
      CMIOExtensionPropertyProviderManufacturer,
      nil];
}

- (CMIOExtensionProviderProperties *)providerPropertiesForProperties:(NSSet<CMIOExtensionProperty> *)properties
                                                               error:(NSError **)outError
{
  (void)outError;
  CMIOExtensionProviderProperties *p = [CMIOExtensionProviderProperties providerPropertiesWithDictionary:@{}];
  if ([properties containsObject:CMIOExtensionPropertyProviderName]) p.name = @"Liuqin Camera";
  // -[AVCaptureDALDevice deviceType] is BuiltInWideAngleCamera only for a 'bltn' device whose maker starts with "Apple".
  if ([properties containsObject:CMIOExtensionPropertyProviderManufacturer]) p.manufacturer = @"Apple Inc.";
  return p;
}

- (BOOL)setProviderProperties:(CMIOExtensionProviderProperties *)providerProperties error:(NSError **)outError
{
  (void)providerProperties;
  (void)outError;
  return YES;
}

@end

static LiuqinCameraProviderSource *gProviderSource;

int main(void)
{
  @autoreleasepool {
    gLog = os_log_create("org.unixnu.liuqin.camera.extension", "provider");
    os_log(gLog, "LiuqinCameraExtension starting (uid=%u euid=%u)", (unsigned)getuid(), (unsigned)geteuid());
    // CMIOExtensionProvider.source is weak; retain in a static global so -O3 ARC cannot release it before CFRunLoopRun().
    gProviderSource = [[LiuqinCameraProviderSource alloc] initWithClientQueue:nil];
    if (!gProviderSource) {
      os_log_error(gLog, "failed to initialize LiuqinCameraProviderSource");
      return 1;
    }
    [CMIOExtensionProvider startServiceWithProvider:gProviderSource.provider];
    CFRunLoopRun();
  }
  return 0;
}
