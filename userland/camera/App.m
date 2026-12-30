// SPDX-License-Identifier: BSD-2-Clause-Patent
#import "LiuqinCameraClient.h"
#import "LiuqinTuningStore.h"
#import <AVFoundation/AVFoundation.h>
#import <Accelerate/Accelerate.h>
#import <CoreMedia/CoreMedia.h>
#import <CoreVideo/CoreVideo.h>
#include <math.h>
#include <stdatomic.h>
#include <time.h>

static NSColor *LiuqinColor(CGFloat r, CGFloat g, CGFloat b, CGFloat a) {
    return [NSColor colorWithSRGBRed:r/255.0 green:g/255.0 blue:b/255.0 alpha:a];
}
static NSFont *LiuqinChineseFont(CGFloat size, NSFontWeight weight) {
    NSFont *f = [NSFont fontWithName:@"PingFangSC-Medium" size:size];
    if (!f) f = [NSFont systemFontOfSize:size weight:weight];
    return f;
}

#pragma mark - Slider

@interface LiuqinSlider : NSControl
@property(nonatomic) double minValue;
@property(nonatomic) double maxValue;
@end
@implementation LiuqinSlider {
    BOOL _tracking;
    double _value;
}
- (instancetype)initWithFrame:(NSRect)frame {
    self = [super initWithFrame:frame];
    if (self) { _minValue = 0.0; _maxValue = 1.0; _value = 0.0; }
    return self;
}
- (BOOL)acceptsFirstMouse:(NSEvent *)event { (void)event; return YES; }
- (void)setMinValue:(double)v { _minValue = v; [self setNeedsDisplay:YES]; }
- (void)setMaxValue:(double)v { _maxValue = v; [self setNeedsDisplay:YES]; }
- (double)doubleValue { return _value; }
- (void)setDoubleValue:(double)v {
    if (v < _minValue) v = _minValue;
    if (v > _maxValue) v = _maxValue;
    if (fabs(v - _value) < 1e-12) { _value = v; return; }
    _value = v;
    [self setNeedsDisplay:YES];
}
- (CGFloat)trackInset { return 7.0; }
- (void)updateFromEvent:(NSEvent *)event {
    NSPoint p = [self convertPoint:event.locationInWindow fromView:nil];
    const CGFloat inset = [self trackInset];
    const CGFloat span = self.bounds.size.width - 2.0 * inset;
    if (span <= 0.0) return;
    double f = (p.x - inset) / span;
    if (f < 0.0) f = 0.0;
    if (f > 1.0) f = 1.0;
    self.doubleValue = _minValue + f * (_maxValue - _minValue);
    if (self.target && self.action) [self sendAction:self.action to:self.target];
}
- (void)mouseDown:(NSEvent *)event { _tracking = YES; [self updateFromEvent:event]; }
- (void)mouseDragged:(NSEvent *)event { if (_tracking) [self updateFromEvent:event]; }
- (void)mouseUp:(NSEvent *)event { if (_tracking) { _tracking = NO; [self updateFromEvent:event]; } }
- (void)drawRect:(NSRect)dirtyRect {
    (void)dirtyRect;
    const NSRect b = self.bounds;
    const CGFloat cy = NSMidY(b);
    const CGFloat inset = [self trackInset];
    const CGFloat span = MAX(1.0, b.size.width - 2.0 * inset);
    const CGFloat trackH = 4.0;
    NSBezierPath *track = [NSBezierPath bezierPathWithRoundedRect:NSMakeRect(inset, cy - trackH/2.0, span, trackH)
                                                         xRadius:trackH/2.0 yRadius:trackH/2.0];
    [LiuqinColor(64, 73, 86, 1.0) setFill];
    [track fill];
    double f = (_maxValue > _minValue) ? (_value - _minValue) / (_maxValue - _minValue) : 0.0;
    if (f < 0.0) f = 0.0;
    if (f > 1.0) f = 1.0;
    const CGFloat fillW = MAX(trackH, span * (CGFloat)f);
    NSBezierPath *fill = [NSBezierPath bezierPathWithRoundedRect:NSMakeRect(inset, cy - trackH/2.0, fillW, trackH)
                                                        xRadius:trackH/2.0 yRadius:trackH/2.0];
    [LiuqinColor(77, 194, 224, 1.0) setFill];
    [fill fill];
    const CGFloat knobX = inset + span * (CGFloat)f;
    NSShadow *shadow = [NSShadow new];
    shadow.shadowColor = LiuqinColor(0, 0, 0, 0.55);
    shadow.shadowBlurRadius = 3.0;
    shadow.shadowOffset = NSMakeSize(0, -1);
    [NSGraphicsContext saveGraphicsState];
    [shadow set];
    NSBezierPath *knob = [NSBezierPath bezierPathWithOvalInRect:NSMakeRect(knobX - 6.5, cy - 6.5, 13.0, 13.0)];
    [LiuqinColor(245, 249, 253, 1.0) setFill];
    [knob fill];
    [NSGraphicsContext restoreGraphicsState];
}
@end

#pragma mark - Icon buttons

typedef NS_ENUM(NSInteger, LiuqinIconKind) {
    LiuqinIconReset = 0,
    LiuqinIconSave = 1,
};

@interface LiuqinIconButton : NSControl
@property(nonatomic) LiuqinIconKind iconKind;
@property(nonatomic) BOOL hovered;
@property(nonatomic) BOOL pressed;
@end
@implementation LiuqinIconButton {
    NSTrackingArea *_trackingArea;
}
- (instancetype)initWithFrame:(NSRect)frame kind:(LiuqinIconKind)kind {
    self = [super initWithFrame:frame];
    if (self) { _iconKind = kind; self.wantsLayer = NO; }
    return self;
}
- (BOOL)acceptsFirstMouse:(NSEvent *)event { (void)event; return YES; }
- (void)updateTrackingAreas {
    [super updateTrackingAreas];
    if (_trackingArea) [self removeTrackingArea:_trackingArea];
    _trackingArea = [[NSTrackingArea alloc] initWithRect:self.bounds
                                                 options:NSTrackingMouseEnteredAndExited | NSTrackingActiveInKeyWindow | NSTrackingInVisibleRect
                                                   owner:self userInfo:nil];
    [self addTrackingArea:_trackingArea];
}
- (void)mouseEntered:(NSEvent *)event { (void)event; self.hovered = YES; [self setNeedsDisplay:YES]; }
- (void)mouseExited:(NSEvent *)event { (void)event; self.hovered = NO; self.pressed = NO; [self setNeedsDisplay:YES]; }
- (void)mouseDown:(NSEvent *)event { (void)event; self.pressed = YES; [self setNeedsDisplay:YES]; }
- (void)mouseUp:(NSEvent *)event {
    const BOOL inside = NSPointInRect([self convertPoint:event.locationInWindow fromView:nil], self.bounds);
    self.pressed = NO;
    [self setNeedsDisplay:YES];
    if (inside && self.target && self.action) [self sendAction:self.action to:self.target];
}
- (void)drawRect:(NSRect)dirtyRect {
    (void)dirtyRect;
    const NSRect b = self.bounds;
    const CGFloat radius = 10.0;
    if (self.hovered || self.pressed) {
        NSBezierPath *bg = [NSBezierPath bezierPathWithRoundedRect:NSInsetRect(b, 0.5, 0.5) xRadius:radius yRadius:radius];
        [LiuqinColor(255, 255, 255, self.pressed ? 0.11 : 0.055) setFill];
        [bg fill];
    }
    [LiuqinColor(214, 224, 236, self.pressed ? 0.65 : 0.90) setFill];
    [LiuqinColor(214, 224, 236, self.pressed ? 0.65 : 0.90) setStroke];
    if (_iconKind == LiuqinIconSave) {
        NSBezierPath *outer = [NSBezierPath bezierPath];
        const CGFloat x = 9.5, y = 9.5, s = 21.0, cut = 6.0;
        [outer moveToPoint:NSMakePoint(x + 1.5, y)];
        [outer lineToPoint:NSMakePoint(x + s, y)];
        [outer lineToPoint:NSMakePoint(x + s, y + s - cut)];
        [outer lineToPoint:NSMakePoint(x + s - cut, y + s)];
        [outer lineToPoint:NSMakePoint(x + 1.5, y + s)];
        [outer curveToPoint:NSMakePoint(x, y + s - 1.5) controlPoint1:NSMakePoint(x, y + s) controlPoint2:NSMakePoint(x, y + s - 1.5)];
        [outer lineToPoint:NSMakePoint(x, y + 1.5)];
        [outer curveToPoint:NSMakePoint(x + 1.5, y) controlPoint1:NSMakePoint(x, y + 1.5) controlPoint2:NSMakePoint(x + 1.5, y)];
        [outer closePath];
        [outer fill];
        NSColor *cutColor = self.hovered ? LiuqinColor(31, 36, 44, 1.0) : LiuqinColor(25, 29, 36, 1.0);
        [cutColor setFill];
        // Shutter slot.
        [[NSBezierPath bezierPathWithRoundedRect:NSMakeRect(x + 5.5, y + s - 10.5, s - 11.0, 8.0) xRadius:1.8 yRadius:1.8] fill];
        [LiuqinColor(226, 235, 245, 0.95) setFill];
        [[NSBezierPath bezierPathWithRoundedRect:NSMakeRect(x + 8.5, y + s - 9.5, 3.5, 6.0) xRadius:1.0 yRadius:1.0] fill];
        // Label panel.
        [cutColor setFill];
        [[NSBezierPath bezierPathWithRoundedRect:NSMakeRect(x + 4.5, y + 3.0, s - 9.0, 7.5) xRadius:1.8 yRadius:1.8] fill];
        [LiuqinColor(226, 235, 245, 0.85) setFill];
        [[NSBezierPath bezierPathWithRoundedRect:NSMakeRect(x + 7.5, y + 5.5, s - 15.0, 2.2) xRadius:1.0 yRadius:1.0] fill];
    } else {
        // Reset: a U rotated 90 degrees counterclockwise (opens left), with an arrow at its top.
        CGContextRef cg = NSGraphicsContext.currentContext.CGContext;
        CGContextSaveGState(cg);
        CGContextSetStrokeColorWithColor(cg, LiuqinColor(214, 224, 236, self.pressed ? 0.65 : 0.90).CGColor);
        CGContextSetLineWidth(cg, 1.9);
        CGContextSetLineCap(cg, kCGLineCapRound);
        CGContextSetLineJoin(cg, kCGLineJoinRound);
        CGMutablePathRef u = CGPathCreateMutable();
        CGPathMoveToPoint(u, NULL, 11.5, 27.3);
        CGPathAddLineToPoint(u, NULL, 20.0, 27.3);
        CGPathAddArc(u, NULL, 20.0, 20.0, 7.3, M_PI / 2.0, -M_PI / 2.0, true);
        CGPathAddLineToPoint(u, NULL, 11.5, 12.7);
        CGContextAddPath(cg, u);
        CGContextStrokePath(cg);
        CGPathRelease(u);
        // Arrowhead at the top-left end pointing left.
        CGMutablePathRef head = CGPathCreateMutable();
        CGPathMoveToPoint(head, NULL, 16.0, 23.4);
        CGPathAddLineToPoint(head, NULL, 11.2, 27.3);
        CGPathAddLineToPoint(head, NULL, 16.0, 31.2);
        CGContextAddPath(cg, head);
        CGContextStrokePath(cg);
        CGPathRelease(head);
        CGContextRestoreGState(cg);
    }
}
@end

#pragma mark - Shutter and record dot

@interface LiuqinShutterView : NSControl
@end
@implementation LiuqinShutterView {
    BOOL _pressed;
}
- (BOOL)acceptsFirstMouse:(NSEvent *)event { (void)event; return YES; }
- (void)mouseDown:(NSEvent *)event { (void)event; _pressed = YES; [self setNeedsDisplay:YES]; }
- (void)mouseUp:(NSEvent *)event {
    const BOOL inside = NSPointInRect([self convertPoint:event.locationInWindow fromView:nil], self.bounds);
    _pressed = NO;
    [self setNeedsDisplay:YES];
    if (inside && self.target && self.action) [self sendAction:self.action to:self.target];
}
- (void)drawRect:(NSRect)dirtyRect {
    (void)dirtyRect;
    const NSPoint c = NSMakePoint(NSMidX(self.bounds), NSMidY(self.bounds));
    NSBezierPath *ring = [NSBezierPath bezierPathWithOvalInRect:NSMakeRect(c.x - 34.0, c.y - 34.0, 68.0, 68.0)];
    ring.lineWidth = 2.0;
    [LiuqinColor(232, 240, 249, _pressed ? 0.6 : 0.88) setStroke];
    [ring stroke];
    NSShadow *shadow = [NSShadow new];
    shadow.shadowColor = LiuqinColor(0, 0, 0, 0.45);
    shadow.shadowBlurRadius = 8.0;
    shadow.shadowOffset = NSMakeSize(0, -2);
    [NSGraphicsContext saveGraphicsState];
    [shadow set];
    NSBezierPath *disc = [NSBezierPath bezierPathWithOvalInRect:NSMakeRect(c.x - 26.0, c.y - 26.0, 52.0, 52.0)];
    [LiuqinColor(246, 249, 253, _pressed ? 0.78 : 1.0) setFill];
    [disc fill];
    [NSGraphicsContext restoreGraphicsState];
}
@end

@interface LiuqinRecordDot : NSControl
@property(nonatomic) BOOL recording;
@end
@implementation LiuqinRecordDot
- (BOOL)acceptsFirstMouse:(NSEvent *)event { (void)event; return YES; }
- (void)setRecording:(BOOL)recording {
    _recording = recording;
    self.toolTip = recording ? @"停止录像" : @"开始录像";
    [self setNeedsDisplay:YES];
}
- (void)mouseDown:(NSEvent *)event { (void)event; }
- (void)mouseUp:(NSEvent *)event {
    const BOOL inside = NSPointInRect([self convertPoint:event.locationInWindow fromView:nil], self.bounds);
    if (inside && self.target && self.action) [self sendAction:self.action to:self.target];
}
- (void)drawRect:(NSRect)dirtyRect {
    (void)dirtyRect;
    const NSPoint c = NSMakePoint(NSMidX(self.bounds), NSMidY(self.bounds));
    NSShadow *shadow = [NSShadow new];
    shadow.shadowColor = LiuqinColor(255, 50, 44, 0.55);
    shadow.shadowBlurRadius = 9.0;
    shadow.shadowOffset = NSMakeSize(0, 0);
    [NSGraphicsContext saveGraphicsState];
    [shadow set];
    NSBezierPath *halo = [NSBezierPath bezierPathWithOvalInRect:NSMakeRect(c.x - 15.0, c.y - 15.0, 30.0, 30.0)];
    [LiuqinColor(20, 24, 30, 1.0) setFill];
    [halo fill];
    [NSGraphicsContext restoreGraphicsState];
    NSBezierPath *dot = [NSBezierPath bezierPathWithOvalInRect:NSMakeRect(c.x - 12.0, c.y - 12.0, 24.0, 24.0)];
    [LiuqinColor(255, 62, 54, 1.0) setFill];
    [dot fill];
    NSBezierPath *hi = [NSBezierPath bezierPathWithOvalInRect:NSMakeRect(c.x - 6.5, c.y + 1.0, 5.5, 5.5)];
    [LiuqinColor(255, 172, 166, 0.68) setFill];
    [hi fill];
}
@end

#pragma mark - Timer overlay

@interface LiuqinTimerOverlay : NSView
- (void)start;
- (void)stop;
@end
@implementation LiuqinTimerOverlay {
    uint64_t _startNs;
    NSTimer *_timer;
    BOOL _blinkOn;
    NSString *_timeText;
}
- (instancetype)initWithFrame:(NSRect)frame {
    self = [super initWithFrame:frame];
    if (self) {
        _timeText = @"00:00";
        self.hidden = YES;
        self.wantsLayer = NO;
    }
    return self;
}
- (NSView *)hitTest:(NSPoint)point { (void)point; return nil; }
- (void)start {
    _startNs = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    _blinkOn = YES;
    _timeText = @"00:00";
    self.hidden = NO;
    [_timer invalidate];
    _timer = [NSTimer scheduledTimerWithTimeInterval:0.5 target:self selector:@selector(tick:) userInfo:nil repeats:YES];
    [self setNeedsDisplay:YES];
}
- (void)stop {
    [_timer invalidate];
    _timer = nil;
    self.hidden = YES;
}
- (void)tick:(NSTimer *)timer {
    (void)timer;
    _blinkOn = !_blinkOn;
    const uint64_t ns = clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - _startNs;
    const uint64_t sec = ns / 1000000000ull;
    if (sec >= 3600ull) {
        _timeText = [NSString stringWithFormat:@"%llu:%02llu:%02llu",
                     (unsigned long long)(sec / 3600ull), (unsigned long long)((sec / 60ull) % 60ull),
                     (unsigned long long)(sec % 60ull)];
    } else {
        _timeText = [NSString stringWithFormat:@"%02llu:%02llu",
                     (unsigned long long)(sec / 60ull), (unsigned long long)(sec % 60ull)];
    }
    [self setNeedsDisplay:YES];
}
- (void)drawRect:(NSRect)dirtyRect {
    (void)dirtyRect;
    const NSRect b = self.bounds;
    NSBezierPath *pill = [NSBezierPath bezierPathWithRoundedRect:NSInsetRect(b, 0.5, 0.5) xRadius:17.0 yRadius:17.0];
    [LiuqinColor(8, 11, 16, 0.74) setFill];
    [pill fill];
    pill.lineWidth = 1.0;
    [LiuqinColor(255, 255, 255, 0.14) setStroke];
    [pill stroke];
    const NSPoint dotC = NSMakePoint(25.0, NSMidY(b));
    NSBezierPath *glow = [NSBezierPath bezierPathWithOvalInRect:NSMakeRect(dotC.x - 7.5, dotC.y - 7.5, 15.0, 15.0)];
    [LiuqinColor(255, 59, 48, 0.22) setFill];
    [glow fill];
    NSBezierPath *dot = [NSBezierPath bezierPathWithOvalInRect:NSMakeRect(dotC.x - 5.0, dotC.y - 5.0, 10.0, 10.0)];
    [LiuqinColor(255, 64, 54, _blinkOn ? 1.0 : 0.22) setFill];
    [dot fill];
    NSMutableParagraphStyle *ps = [NSMutableParagraphStyle new];
    ps.lineBreakMode = NSLineBreakByClipping;
    NSDictionary *attrs = @{
        NSFontAttributeName: [NSFont monospacedDigitSystemFontOfSize:17.0 weight:NSFontWeightSemibold],
        NSForegroundColorAttributeName: LiuqinColor(245, 248, 252, 1.0),
        NSParagraphStyleAttributeName: ps,
    };
    [_timeText drawInRect:NSMakeRect(43.0, 7.0, b.size.width - 52.0, 21.0) withAttributes:attrs];
}
@end

#pragma mark - Toast / status

@interface LiuqinToastView : NSView
- (void)showMessage:(NSString *)message duration:(NSTimeInterval)duration;
@end
@implementation LiuqinToastView {
    NSString *_message;
    NSTimer *_hideTimer;
}
- (instancetype)initWithFrame:(NSRect)frame {
    self = [super initWithFrame:frame];
    if (self) { self.hidden = YES; self.wantsLayer = NO; }
    return self;
}
- (NSView *)hitTest:(NSPoint)point { (void)point; return nil; }
- (void)showMessage:(NSString *)message duration:(NSTimeInterval)duration {
    _message = [message copy];
    self.hidden = NO;
    [self setNeedsDisplay:YES];
    [_hideTimer invalidate];
    _hideTimer = [NSTimer scheduledTimerWithTimeInterval:duration target:self selector:@selector(hideNow:) userInfo:nil repeats:NO];
}
- (void)hideNow:(NSTimer *)timer {
    (void)timer;
    self.hidden = YES;
    _hideTimer = nil;
}
- (void)drawRect:(NSRect)dirtyRect {
    (void)dirtyRect;
    NSBezierPath *bg = [NSBezierPath bezierPathWithRoundedRect:NSInsetRect(self.bounds, 1.0, 1.0) xRadius:10.0 yRadius:10.0];
    [LiuqinColor(37, 45, 57, 0.97) setFill];
    [bg fill];
    [LiuqinColor(255, 255, 255, 0.12) setStroke];
    bg.lineWidth = 1.0;
    [bg stroke];
    NSMutableParagraphStyle *ps = [NSMutableParagraphStyle new];
    ps.alignment = NSTextAlignmentCenter;
    ps.lineBreakMode = NSLineBreakByTruncatingTail;
    NSDictionary *attrs = @{
        NSFontAttributeName: LiuqinChineseFont(11.5, NSFontWeightMedium),
        NSForegroundColorAttributeName: LiuqinColor(236, 242, 249, 1.0),
        NSParagraphStyleAttributeName: ps,
    };
    [(_message ?: @"") drawInRect:NSMakeRect(8.0, 7.0, self.bounds.size.width - 16.0, 18.0) withAttributes:attrs];
}
@end

#pragma mark - Sidebar background

@interface LiuqinSidebarView : NSView
@end
@implementation LiuqinSidebarView
- (void)drawRect:(NSRect)dirtyRect {
    (void)dirtyRect;
    const NSRect b = self.bounds;
    [LiuqinColor(25, 29, 36, 1.0) setFill];
    NSRectFill(b);
    NSGradient *grad = [[NSGradient alloc] initWithStartingColor:LiuqinColor(32, 38, 47, 0.55) endingColor:LiuqinColor(21, 25, 31, 0.0)];
    [grad drawInRect:NSMakeRect(1.0, b.size.height - 300.0, b.size.width - 1.0, 300.0) angle:90.0];
    [LiuqinColor(255, 255, 255, 0.065) setFill];
    NSRectFill(NSMakeRect(0.0, 0.0, 1.0, b.size.height));
    const CGFloat rowStart = 62.0, rowStep = 84.0;
    for (int i = 0; i < 4; ++i) {
        const CGFloat y = b.size.height - (rowStart + i * rowStep + 34.0);
        [LiuqinColor(255, 255, 255, 0.055) setFill];
        NSRectFill(NSMakeRect(14.0, y, b.size.width - 28.0, 1.0));
    }
}
@end

#pragma mark - Video recorder

@interface LiuqinVideoRecorder : NSObject
@property(nonatomic, readonly) NSString *path;
- (BOOL)start;
- (void)appendBGRA:(const uint8_t *)bgra width:(uint32_t)width height:(uint32_t)height
            stride:(size_t)stride hostTimeNs:(uint64_t)hostTimeNs;
- (BOOL)finish;
@end
@implementation LiuqinVideoRecorder {
    AVAssetWriter *_writer;
    AVAssetWriterInput *_input;
    AVAssetWriterInputPixelBufferAdaptor *_adaptor;
    NSString *_path;
    BOOL _sessionStarted;
    uint64_t _startNs;
    CMTime _lastPts;
}
@synthesize path = _path;
- (BOOL)start {
    NSString *dir = [NSHomeDirectory() stringByAppendingPathComponent:@"Pictures"];
    NSError *error = nil;
    if (![[NSFileManager defaultManager] createDirectoryAtPath:dir withIntermediateDirectories:YES attributes:nil error:&error]) return NO;
    NSDateFormatter *fmt = [NSDateFormatter new];
    fmt.locale = [NSLocale localeWithLocaleIdentifier:@"en_US_POSIX"];
    fmt.dateFormat = @"yyyyMMdd-HHmmss";
    NSString *name = [NSString stringWithFormat:@"Liuqin-%@.mov", [fmt stringFromDate:[NSDate date]]];
    _path = [dir stringByAppendingPathComponent:name];
    [[NSFileManager defaultManager] removeItemAtPath:_path error:nil];
    NSURL *url = [NSURL fileURLWithPath:_path];
    _writer = [[AVAssetWriter alloc] initWithURL:url fileType:AVFileTypeQuickTimeMovie error:&error];
    if (!_writer) return NO;
    NSDictionary *compression = @{
        AVVideoAverageBitRateKey: @(20000000),
        AVVideoProfileLevelKey: AVVideoProfileLevelH264HighAutoLevel,
        AVVideoMaxKeyFrameIntervalKey: @60,
        AVVideoExpectedSourceFrameRateKey: @30,
        AVVideoAllowFrameReorderingKey: @NO,
    };
    NSDictionary *settings = @{
        AVVideoCodecKey: AVVideoCodecTypeH264,
        AVVideoWidthKey: @1920,
        AVVideoHeightKey: @1080,
        AVVideoCompressionPropertiesKey: compression,
    };
    _input = [AVAssetWriterInput assetWriterInputWithMediaType:AVMediaTypeVideo outputSettings:settings];
    _input.expectsMediaDataInRealTime = YES;
    NSDictionary *sourceAttrs = @{
        (__bridge NSString *)kCVPixelBufferPixelFormatTypeKey: @(kCVPixelFormatType_32BGRA),
        (__bridge NSString *)kCVPixelBufferWidthKey: @1920,
        (__bridge NSString *)kCVPixelBufferHeightKey: @1080,
        (__bridge NSString *)kCVPixelBufferIOSurfacePropertiesKey: @{},
    };
    _adaptor = [AVAssetWriterInputPixelBufferAdaptor assetWriterInputPixelBufferAdaptorWithAssetWriterInput:_input
                                                                                    sourcePixelBufferAttributes:sourceAttrs];
    if (![_writer canAddInput:_input]) return NO;
    [_writer addInput:_input];
    if (![_writer startWriting]) return NO;
    _sessionStarted = NO;
    _startNs = 0;
    _lastPts = kCMTimeZero;
    return YES;
}
- (void)appendBGRA:(const uint8_t *)bgra width:(uint32_t)width height:(uint32_t)height
            stride:(size_t)stride hostTimeNs:(uint64_t)hostTimeNs {
    if (!_writer || _writer.status != AVAssetWriterStatusWriting || !_input.readyForMoreMediaData) return;
    CVPixelBufferRef pb = NULL;
    if (!_adaptor.pixelBufferPool ||
        CVPixelBufferPoolCreatePixelBuffer(kCFAllocatorDefault, _adaptor.pixelBufferPool, &pb) != kCVReturnSuccess || !pb) return;
    uint32_t cropW = width, cropH = (uint32_t)((uint64_t)width * 9u / 16u);
    if (cropH > height) { cropH = height; cropW = (uint32_t)((uint64_t)height * 16u / 9u); }
    cropW &= ~1u;
    cropH &= ~1u;
    if (cropW < 2u || cropH < 2u || cropW > width || cropH > height) { CVPixelBufferRelease(pb); return; }
    const uint32_t cropX = (width - cropW) / 2u;
    const uint32_t cropY = (height - cropH) / 2u;
    if (CVPixelBufferLockBaseAddress(pb, 0) == kCVReturnSuccess) {
        vImage_Buffer src = {
            .data = (void *)(bgra + (size_t)cropY * stride + (size_t)cropX * 4u),
            .height = cropH,
            .width = cropW,
            .rowBytes = stride,
        };
        vImage_Buffer dst = {
            .data = CVPixelBufferGetBaseAddress(pb),
            .height = 1080,
            .width = 1920,
            .rowBytes = CVPixelBufferGetBytesPerRow(pb),
        };
        const vImage_Error err = vImageScale_ARGB8888(&src, &dst, NULL, kvImageHighQualityResampling);
        CVPixelBufferUnlockBaseAddress(pb, 0);
        if (err == kvImageNoError) {
            if (!_sessionStarted) {
                _startNs = hostTimeNs;
                [_writer startSessionAtSourceTime:kCMTimeZero];
                _sessionStarted = YES;
            }
            CMTime pts = CMTimeMake((int64_t)(hostTimeNs >= _startNs ? hostTimeNs - _startNs : 0), 1000000000);
            if (CMTimeCompare(pts, _lastPts) <= 0) pts = CMTimeAdd(_lastPts, CMTimeMake(1, 30));
            if ([_adaptor appendPixelBuffer:pb withPresentationTime:pts]) _lastPts = pts;
        }
    }
    CVPixelBufferRelease(pb);
}
- (BOOL)finish {
    if (!_writer) return NO;
    BOOL ok = NO;
    if (_sessionStarted) {
        [_input markAsFinished];
        dispatch_semaphore_t sem = dispatch_semaphore_create(0);
        AVAssetWriter *writer = _writer;
        [writer finishWritingWithCompletionHandler:^{ dispatch_semaphore_signal(sem); }];
        dispatch_semaphore_wait(sem, dispatch_time(DISPATCH_TIME_NOW, 5 * NSEC_PER_SEC));
        ok = (writer.status == AVAssetWriterStatusCompleted);
    } else {
        [_writer cancelWriting];
    }
    _writer = nil;
    _input = nil;
    _adaptor = nil;
    return ok;
}
@end

#pragma mark - App

@interface LiuqinCameraApp : NSObject <NSApplicationDelegate>
@property(atomic, strong) LiuqinCameraClient *client;
@end

@implementation LiuqinCameraApp {
    NSWindow *_window;
    NSImageView *_previewView;
    NSTextField *_statusLabel;
    LiuqinTimerOverlay *_timerOverlay;
    LiuqinToastView *_toast;
    LiuqinSidebarView *_sidebar;
    LiuqinSlider *_sliders[5];
    NSTextField *_valueLabels[5];
    LiuqinShutterView *_shutter;
    LiuqinRecordDot *_recordDot;
    LiuqinIconButton *_resetButton;
    LiuqinIconButton *_saveButton;
    double _values[5];
    NSLock *_tuningLock;
    NSBitmapImageRep *_latest;
    dispatch_queue_t _queue;
    atomic_uint _generation;
    atomic_bool _wantRecording;
    BOOL _previewActive;
}

- (instancetype)init {
    self = [super init];
    if (self) {
        _tuningLock = [NSLock new];
        _queue = dispatch_queue_create("org.unixnu.liuqin-camera.capture", DISPATCH_QUEUE_SERIAL);
        atomic_init(&_generation, 0);
        atomic_init(&_wantRecording, false);
        LiuqinIspTuning t = liuqinTuningBuiltinDefaults();
        liuqinTuningLoadDefault(&t);
        _values[0] = t.exposure_ev;
        _values[1] = t.contrast;
        _values[2] = t.saturation;
        _values[3] = t.white_level;
        _values[4] = t.black_level;
    }
    return self;
}

- (LiuqinIspTuning)tuningLocked {
    LiuqinIspTuning t = { (float)_values[0], (float)_values[1], (float)_values[2], (float)_values[4], (float)_values[3] };
    return t;
}
- (LiuqinIspTuning)snapshotTuning {
    [_tuningLock lock];
    LiuqinIspTuning t = [self tuningLocked];
    [_tuningLock unlock];
    return t;
}
- (void)applyTuning:(LiuqinIspTuning)t toClient:(LiuqinCameraClient *)client {
    if (!client) return;
    client.exposureCompensation = t.exposure_ev;
    client.contrast = t.contrast;
    client.saturation = t.saturation;
    client.blackLevel = t.black_level;
    client.whiteLevel = t.white_level;
}

- (NSString *)formattedValueForIndex:(NSInteger)index {
    switch (index) {
        case 0: return [NSString stringWithFormat:@"%+.2f EV", _values[0]];
        case 1: return [NSString stringWithFormat:@"%.2f", _values[1]];
        case 2: return [NSString stringWithFormat:@"%.2f", _values[2]];
        case 3: return [NSString stringWithFormat:@"%.0f", _values[3]];
        default: return [NSString stringWithFormat:@"%.0f", _values[4]];
    }
}
- (void)refreshValueLabels {
    for (int i = 0; i < 5; ++i) _valueLabels[i].stringValue = [self formattedValueForIndex:i];
}
- (void)setValuesFromTuning:(LiuqinIspTuning)t applyToClient:(BOOL)apply {
    _values[0] = t.exposure_ev;
    _values[1] = t.contrast;
    _values[2] = t.saturation;
    _values[3] = t.white_level;
    _values[4] = t.black_level;
    const double ranges[5][2] = {{-2.0, 2.0}, {0.25, 3.0}, {0.0, 3.0}, {16.0, 255.0}, {0.0, 128.0}};
    for (int i = 0; i < 5; ++i) {
        double v = _values[i];
        if (v < ranges[i][0]) v = ranges[i][0];
        if (v > ranges[i][1]) v = ranges[i][1];
        _sliders[i].doubleValue = v;
    }
    [self refreshValueLabels];
    if (apply) {
        [_tuningLock lock];
        LiuqinIspTuning snap = [self tuningLocked];
        LiuqinCameraClient *client = self.client;
        [_tuningLock unlock];
        [self applyTuning:snap toClient:client];
    }
}
- (void)sliderChanged:(LiuqinSlider *)sender {
    NSInteger idx = -1;
    for (int i = 0; i < 5; ++i) if (_sliders[i] == sender) { idx = i; break; }
    if (idx < 0) return;
    _values[idx] = sender.doubleValue;
    [self refreshValueLabels];
    [_tuningLock lock];
    LiuqinIspTuning snap = [self tuningLocked];
    LiuqinCameraClient *client = self.client;
    [_tuningLock unlock];
    [self applyTuning:snap toClient:client];
}
- (void)showToast:(NSString *)message {
    [_toast showMessage:message duration:2.2];
}
- (void)showStatus:(NSString *)status {
    if (!status.length) { _statusLabel.hidden = YES; return; }
    _statusLabel.stringValue = status;
    _statusLabel.hidden = NO;
}
- (void)hideStatus { _statusLabel.hidden = YES; }

- (void)resetTuning:(id)sender {
    (void)sender;
    LiuqinIspTuning t = liuqinTuningBuiltinDefaults();
    [self setValuesFromTuning:t applyToClient:YES];
    [self showToast:@"已恢复默认参数"];
}
- (void)saveTuning:(id)sender {
    (void)sender;
    LiuqinIspTuning t = [self snapshotTuning];
    if (liuqinTuningSaveDefault(&t) == 0) {
        [self showToast:@"已设为所有 App 默认参数"];
    } else {
        [self showToast:@"保存默认参数失败"];
    }
}
- (void)takePhoto:(id)sender {
    (void)sender;
    if (!_latest) { [self showToast:@"没有可保存的画面"]; return; }
    NSString *dir = [NSHomeDirectory() stringByAppendingPathComponent:@"Pictures"];
    NSError *error = nil;
    if (![[NSFileManager defaultManager] createDirectoryAtPath:dir withIntermediateDirectories:YES attributes:nil error:&error]) {
        [self showToast:@"无法创建 Pictures 文件夹"];
        return;
    }
    NSString *file = [dir stringByAppendingPathComponent:[NSString stringWithFormat:@"Liuqin-%@.png", NSUUID.UUID.UUIDString]];
    NSData *data = [_latest representationUsingType:NSBitmapImageFileTypePNG properties:@{}];
    if (data && [data writeToFile:file options:NSDataWritingAtomic error:&error]) {
        [self showToast:@"照片已保存到 ~/Pictures"];
    } else {
        [self showToast:@"照片保存失败"];
    }
}
- (void)toggleRecording:(id)sender {
    (void)sender;
    if (!_previewActive) { [self showToast:@"摄像头尚未就绪"]; return; }
    const BOOL want = !atomic_load(&_wantRecording);
    atomic_store(&_wantRecording, want);
    _recordDot.recording = want;
    if (want) {
        [_timerOverlay start];
    } else {
        [_timerOverlay stop];
    }
}
- (void)recordingFailed:(NSString *)message {
    atomic_store(&_wantRecording, false);
    [_timerOverlay stop];
    _recordDot.recording = NO;
    [self showToast:message ?: @"录像失败"];
}
- (void)recordingFinishedWithPath:(NSString *)path ok:(BOOL)ok {
    [_timerOverlay stop];
    _recordDot.recording = NO;
    if (ok) [self showToast:@"视频已保存到 ~/Pictures"];
    else [self showToast:path.length ? @"录像未保存（画面为空）" : @"录像失败"];
}

- (NSTextField *)makeLabel:(NSString *)text font:(NSFont *)font color:(NSColor *)color {
    NSTextField *label = [NSTextField labelWithString:text];
    label.font = font;
    label.textColor = color;
    label.drawsBackground = NO;
    label.bordered = NO;
    label.editable = NO;
    label.selectable = NO;
    return label;
}

- (void)buildUI {
    _window = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 1280, 768)
                                          styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskMiniaturizable
                                            backing:NSBackingStoreBuffered defer:NO];
    _window.title = @"Liuqin Camera";
    _window.titlebarAppearsTransparent = YES;
    _window.backgroundColor = LiuqinColor(20, 24, 30, 1.0);
    _window.appearance = [NSAppearance appearanceNamed:NSAppearanceNameDarkAqua];
    _window.releasedWhenClosed = NO;

    NSView *root = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, 1280, 768)];
    root.wantsLayer = YES;
    root.layer.backgroundColor = LiuqinColor(20, 24, 30, 1.0).CGColor;
    _window.contentView = root;

    _previewView = [[NSImageView alloc] initWithFrame:NSMakeRect(0, 0, 1024, 768)];
    _previewView.imageScaling = NSImageScaleProportionallyUpOrDown;
    _previewView.imageAlignment = NSImageAlignCenter;
    _previewView.wantsLayer = YES;
    _previewView.layer.backgroundColor = LiuqinColor(9, 11, 15, 1.0).CGColor;
    [root addSubview:_previewView];

    _timerOverlay = [[LiuqinTimerOverlay alloc] initWithFrame:NSMakeRect(438, 716, 148, 34)];
    [root addSubview:_timerOverlay];

    _statusLabel = [self makeLabel:@"" font:LiuqinChineseFont(13.0, NSFontWeightMedium) color:LiuqinColor(240, 244, 249, 1.0)];
    _statusLabel.alignment = NSTextAlignmentCenter;
    _statusLabel.lineBreakMode = NSLineBreakByTruncatingTail;
    _statusLabel.frame = NSMakeRect(332, 366, 360, 36);
    _statusLabel.wantsLayer = YES;
    _statusLabel.layer.backgroundColor = LiuqinColor(8, 11, 16, 0.74).CGColor;
    _statusLabel.layer.cornerRadius = 18.0;
    _statusLabel.layer.borderWidth = 1.0;
    _statusLabel.layer.borderColor = LiuqinColor(255, 255, 255, 0.14).CGColor;
    _statusLabel.hidden = YES;
    [root addSubview:_statusLabel];

    _sidebar = [[LiuqinSidebarView alloc] initWithFrame:NSMakeRect(1024, 0, 256, 768)];
    [root addSubview:_sidebar];

    NSArray<NSString *> *titles = @[@"曝光补偿", @"对比度", @"饱和度", @"白阶", @"黑阶"];
    const double minVals[5] = {-2.0, 0.25, 0.0, 16.0, 0.0};
    const double maxVals[5] = {2.0, 3.0, 3.0, 255.0, 128.0};
    const NSRect sidebarBounds = _sidebar.bounds;
    for (int i = 0; i < 5; ++i) {
        const CGFloat rowY = sidebarBounds.size.height - (62.0 + i * 84.0 + 20.0);
        NSTextField *label = [self makeLabel:titles[i] font:LiuqinChineseFont(13.0, NSFontWeightMedium) color:LiuqinColor(234, 239, 246, 1.0)];
        label.frame = NSMakeRect(14, rowY, 58, 20);
        [_sidebar addSubview:label];

        LiuqinSlider *slider = [[LiuqinSlider alloc] initWithFrame:NSMakeRect(76, rowY - 2, 88, 24)];
        slider.minValue = minVals[i];
        slider.maxValue = maxVals[i];
        slider.doubleValue = _values[i];
        slider.target = self;
        slider.action = @selector(sliderChanged:);
        [_sidebar addSubview:slider];
        _sliders[i] = slider;

        NSTextField *val = [self makeLabel:@"" font:[NSFont monospacedDigitSystemFontOfSize:11.5 weight:NSFontWeightRegular]
                                     color:LiuqinColor(165, 176, 190, 1.0)];
        val.alignment = NSTextAlignmentRight;
        val.frame = NSMakeRect(168, rowY, 74, 20);
        [_sidebar addSubview:val];
        _valueLabels[i] = val;
    }
    [self refreshValueLabels];

    _resetButton = [[LiuqinIconButton alloc] initWithFrame:NSMakeRect(152, 16, 40, 40) kind:LiuqinIconReset];
    _resetButton.target = self;
    _resetButton.action = @selector(resetTuning:);
    _resetButton.toolTip = @"恢复内置默认参数";
    [_sidebar addSubview:_resetButton];

    _saveButton = [[LiuqinIconButton alloc] initWithFrame:NSMakeRect(200, 16, 40, 40) kind:LiuqinIconSave];
    _saveButton.target = self;
    _saveButton.action = @selector(saveTuning:);
    _saveButton.toolTip = @"设为摄像头默认参数（对所有调用该摄像头的 App 生效）";
    [_sidebar addSubview:_saveButton];

    _shutter = [[LiuqinShutterView alloc] initWithFrame:NSMakeRect(90, 58, 76, 76)];
    _shutter.target = self;
    _shutter.action = @selector(takePhoto:);
    _shutter.toolTip = @"拍照";
    [_sidebar addSubview:_shutter];

    _recordDot = [[LiuqinRecordDot alloc] initWithFrame:NSMakeRect(156, 100, 36, 36)];
    _recordDot.target = self;
    _recordDot.action = @selector(toggleRecording:);
    _recordDot.recording = NO;
    [_sidebar addSubview:_recordDot];

    _toast = [[LiuqinToastView alloc] initWithFrame:NSMakeRect(12, 170, 232, 32)];
    [_sidebar addSubview:_toast];

    NSMenu *menu = [NSMenu new];
    NSMenuItem *appItem = [NSMenuItem new];
    [menu addItem:appItem];
    appItem.submenu = [NSMenu new];
    [appItem.submenu addItemWithTitle:@"退出 Liuqin Camera" action:@selector(terminate:) keyEquivalent:@"q"];
    NSApp.mainMenu = menu;

    [_window center];
    [_window makeKeyAndOrderFront:nil];
    [NSApp activateIgnoringOtherApps:YES];
}

- (void)applicationDidFinishLaunching:(NSNotification *)notification {
    (void)notification;
    [self buildUI];
    [self startCamera];
}

- (void)startCamera {
    const unsigned gen = atomic_fetch_add(&_generation, 1) + 1;
    atomic_store(&_wantRecording, false);
    _latest = nil;
    _previewActive = NO;
    _previewView.image = nil;
    [_timerOverlay stop];
    _recordDot.recording = NO;
    [self showStatus:@"正在启动相机…"];
    dispatch_async(_queue, ^{ [self captureLoopForGeneration:gen]; });
}

- (void)captureLoopForGeneration:(unsigned)gen {
    while (gen == atomic_load(&_generation)) {
        LiuqinCameraClient *client = [LiuqinCameraClient new];
        [_tuningLock lock];
        [self applyTuning:[self tuningLocked] toClient:client];
        self.client = client;
        [_tuningLock unlock];
        BOOL ready = [client open] && [client start:kSm8475CameraRear];
        if (!ready) {
            const kern_return_t err = client.lastError;
            [client close];
            NSString *msg = (err == kIOReturnBusy) ? @"摄像头被其他应用占用，等待中…"
                                                   : [NSString stringWithFormat:@"相机暂不可用 (0x%x)，重试中…", err];
            dispatch_async(dispatch_get_main_queue(), ^{
                if (gen == atomic_load(&self->_generation)) [self showStatus:msg];
            });
            usleep(500000);
            continue;
        }
        dispatch_async(dispatch_get_main_queue(), ^{
            if (gen == atomic_load(&self->_generation)) [self showStatus:@"正在等待画面…"];
        });
        LiuqinVideoRecorder *recorder = nil;
        BOOL previewShown = NO;
        NSDate *deadline = [NSDate dateWithTimeIntervalSinceNow:10];
        while (gen == atomic_load(&_generation)) {
            const BOOL want = atomic_load(&_wantRecording);
            if (want && !recorder) {
                recorder = [LiuqinVideoRecorder new];
                if (![recorder start]) {
                    recorder = nil;
                    atomic_store(&_wantRecording, false);
                    dispatch_async(dispatch_get_main_queue(), ^{ [self recordingFailed:@"录像启动失败"]; });
                }
            } else if (!want && recorder) {
                const BOOL ok = [recorder finish];
                NSString *path = recorder.path;
                recorder = nil;
                dispatch_async(dispatch_get_main_queue(), ^{ [self recordingFinishedWithPath:path ok:ok]; });
            }
            NSBitmapImageRep *frame = [client frameWithVideoCallback:^(const uint8_t *bgra, uint32_t w, uint32_t h,
                                                                        size_t stride, uint64_t hostNs) {
                if (recorder) [recorder appendBGRA:bgra width:w height:h stride:stride hostTimeNs:hostNs];
            }];
            if (!frame) {
                if (client.lastError == kIOReturnTimeout && [deadline timeIntervalSinceNow] > 0) continue;
                break;
            }
            deadline = [NSDate dateWithTimeIntervalSinceNow:10];
            const BOOL first = !previewShown;
            previewShown = YES;
            dispatch_sync(dispatch_get_main_queue(), ^{
                if (gen != atomic_load(&self->_generation)) return;
                self->_latest = frame;
                NSImage *image = [[NSImage alloc] initWithSize:NSMakeSize(frame.pixelsWide, frame.pixelsHigh)];
                [image addRepresentation:frame];
                self->_previewView.image = image;
                self->_previewActive = YES;
                if (first) [self hideStatus];
            });
        }
        if (recorder) {
            const BOOL ok = [recorder finish];
            NSString *path = recorder.path;
            recorder = nil;
            atomic_store(&_wantRecording, false);
            dispatch_async(dispatch_get_main_queue(), ^{ [self recordingFinishedWithPath:path ok:ok]; });
        }
        [client close];
        if (gen != atomic_load(&_generation)) break;
        const kern_return_t err = client.lastError;
        NSString *msg = (err == kIOReturnBusy) ? @"摄像头被其他应用占用，等待中…"
                                               : [NSString stringWithFormat:@"相机连接中断 (0x%x)，重试中…", err];
        dispatch_async(dispatch_get_main_queue(), ^{
            if (gen == atomic_load(&self->_generation)) [self showStatus:msg];
        });
        usleep(500000);
    }
}

- (BOOL)applicationShouldTerminateAfterLastWindowClosed:(NSApplication *)app { (void)app; return YES; }

- (NSApplicationTerminateReply)applicationShouldTerminate:(NSApplication *)app {
    (void)app;
    atomic_fetch_add(&_generation, 1);
    atomic_store(&_wantRecording, false);
    dispatch_async(_queue, ^{
        dispatch_async(dispatch_get_main_queue(), ^{ [NSApp replyToApplicationShouldTerminate:YES]; });
    });
    return NSTerminateLater;
}
@end

int main(void) { @autoreleasepool {
    NSApplication *app = NSApplication.sharedApplication;
    [app setActivationPolicy:NSApplicationActivationPolicyRegular];
    app.appearance = [NSAppearance appearanceNamed:NSAppearanceNameDarkAqua];
    LiuqinCameraApp *delegate = [LiuqinCameraApp new];
    app.delegate = delegate;
    [app run];
} return 0; }
