// SPDX-License-Identifier: BSD-2-Clause-Patent
#import <Cocoa/Cocoa.h>
#import <CoreImage/CoreImage.h>
#import <QuartzCore/QuartzCore.h>
#include <errno.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <sys/types.h>
#include <unistd.h>
#import <AVFoundation/AVFoundation.h>
#import <Accelerate/Accelerate.h>
#import <CoreMedia/CoreMedia.h>
#import <CoreVideo/CoreVideo.h>
#import <ImageIO/ImageIO.h>
#import "LiuqinCameraClient.h"
#include <math.h>
#include <stdatomic.h>
#include <stdlib.h>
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
@property(nonatomic) BOOL dimmed;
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
- (void)setDimmed:(BOOL)dimmed {
    if (_dimmed == dimmed) return;
    _dimmed = dimmed;
    [self setNeedsDisplay:YES];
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
    [(_dimmed ? LiuqinColor(50, 57, 68, 1.0) : LiuqinColor(64, 73, 86, 1.0)) setFill];
    [track fill];
    double f = (_maxValue > _minValue) ? (_value - _minValue) / (_maxValue - _minValue) : 0.0;
    if (f < 0.0) f = 0.0;
    if (f > 1.0) f = 1.0;
    const CGFloat fillW = MAX(trackH, span * (CGFloat)f);
    NSBezierPath *fill = [NSBezierPath bezierPathWithRoundedRect:NSMakeRect(inset, cy - trackH/2.0, fillW, trackH)
                                                        xRadius:trackH/2.0 yRadius:trackH/2.0];
    [(_dimmed ? LiuqinColor(112, 120, 132, 1.0) : LiuqinColor(77, 194, 224, 1.0)) setFill];
    [fill fill];
    const CGFloat knobX = inset + span * (CGFloat)f;
    NSShadow *shadow = [NSShadow new];
    shadow.shadowColor = LiuqinColor(0, 0, 0, 0.55);
    shadow.shadowBlurRadius = 3.0;
    shadow.shadowOffset = NSMakeSize(0, -1);
    [NSGraphicsContext saveGraphicsState];
    [shadow set];
    NSBezierPath *knob = [NSBezierPath bezierPathWithOvalInRect:NSMakeRect(knobX - 6.5, cy - 6.5, 13.0, 13.0)];
    [(_dimmed ? LiuqinColor(168, 176, 188, 1.0) : LiuqinColor(245, 249, 253, 1.0)) setFill];
    [knob fill];
    [NSGraphicsContext restoreGraphicsState];
}
@end

#pragma mark - Small text button

@interface LiuqinTextButton : NSControl
@property(nonatomic, copy) NSString *title;
@property(nonatomic) BOOL active;
@property(nonatomic) BOOL hovered;
@property(nonatomic) BOOL pressed;
@end
@implementation LiuqinTextButton {
    NSTrackingArea *_trackingArea;
}
- (instancetype)initWithFrame:(NSRect)frame title:(NSString *)title {
    self = [super initWithFrame:frame];
    if (self) { _title = [title copy]; self.wantsLayer = NO; }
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
- (void)setActive:(BOOL)active {
    if (_active == active) return;
    _active = active;
    [self setNeedsDisplay:YES];
}
- (void)drawRect:(NSRect)dirtyRect {
    (void)dirtyRect;
    NSBezierPath *bg = [NSBezierPath bezierPathWithRoundedRect:NSInsetRect(self.bounds, 0.5, 0.5) xRadius:6.0 yRadius:6.0];
    if (self.active) [LiuqinColor(77, 194, 224, 0.22) setFill];
    else [LiuqinColor(255, 255, 255, self.pressed ? 0.10 : self.hovered ? 0.07 : 0.035) setFill];
    [bg fill];
    NSColor *border = self.active ? LiuqinColor(77, 194, 224, 0.90) : LiuqinColor(170, 182, 198, 0.45);
    [border setStroke];
    bg.lineWidth = 1.0;
    [bg stroke];
    NSColor *ink = self.active ? LiuqinColor(150, 225, 245, 1.0) : LiuqinColor(214, 224, 236, 0.90);
    NSDictionary *attrs = @{
        NSFontAttributeName: LiuqinChineseFont(11.0, NSFontWeightMedium),
        NSForegroundColorAttributeName: ink,
    };
    const NSSize sz = [self.title sizeWithAttributes:attrs];
    [self.title drawAtPoint:NSMakePoint((self.bounds.size.width - sz.width) / 2.0,
                                        (self.bounds.size.height - sz.height) / 2.0 - 0.3)
             withAttributes:attrs];
}
@end

#pragma mark - Icon buttons

typedef NS_ENUM(NSInteger, LiuqinIconKind) {
    LiuqinIconReset = 0,
    LiuqinIconSave = 1,
    LiuqinIconFlip = 2,
    LiuqinIconFlipV = 3,
};

@interface LiuqinIconButton : NSControl
@property(nonatomic) LiuqinIconKind iconKind;
@property(nonatomic) BOOL hovered;
@property(nonatomic) BOOL pressed;
@property(nonatomic) BOOL active;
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
    } else if (_iconKind == LiuqinIconFlip || _iconKind == LiuqinIconFlipV) {
        // Clean symmetric flip glyph: dashed axis with two matching wedges. No active/selected styling.
        CGContextRef cg = NSGraphicsContext.currentContext.CGContext;
        CGContextSaveGState(cg);
        if (_iconKind == LiuqinIconFlipV) {
            CGContextTranslateCTM(cg, 20.0, 20.0);
            CGContextRotateCTM(cg, M_PI_2);
            CGContextTranslateCTM(cg, -20.0, -20.0);
        }
        NSColor *ink = LiuqinColor(214, 224, 236, self.pressed ? 0.65 : 0.90);
        CGContextSetLineCap(cg, kCGLineCapRound);
        CGContextSetLineJoin(cg, kCGLineJoinRound);
        CGContextSetStrokeColorWithColor(cg, [ink colorWithAlphaComponent:0.45].CGColor);
        CGContextSetLineWidth(cg, 1.2);
        const CGFloat dash[2] = {2.2, 2.8};
        CGContextSetLineDash(cg, 0.0, dash, 2);
        CGContextMoveToPoint(cg, 20.0, 8.5);
        CGContextAddLineToPoint(cg, 20.0, 31.5);
        CGContextStrokePath(cg);
        CGContextSetLineDash(cg, 0.0, NULL, 0);
        CGContextSetFillColorWithColor(cg, ink.CGColor);
        CGContextMoveToPoint(cg, 15.6, 13.2);
        CGContextAddLineToPoint(cg, 8.8, 20.0);
        CGContextAddLineToPoint(cg, 15.6, 26.8);
        CGContextClosePath(cg);
        CGContextFillPath(cg);
        CGContextMoveToPoint(cg, 24.4, 13.2);
        CGContextAddLineToPoint(cg, 31.2, 20.0);
        CGContextAddLineToPoint(cg, 24.4, 26.8);
        CGContextClosePath(cg);
        CGContextFillPath(cg);
        CGContextRestoreGState(cg);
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

#pragma mark - Recording crop overlay (16:9 inside the 4:3 preview)

@interface LiuqinRecordingCropOverlay : NSView
@property(nonatomic) BOOL portrait;
@end
@implementation LiuqinRecordingCropOverlay
- (instancetype)initWithFrame:(NSRect)frame {
    self = [super initWithFrame:frame];
    if (self) self.hidden = YES;
    return self;
}
- (NSView *)hitTest:(NSPoint)point { (void)point; return nil; }
- (void)drawRect:(NSRect)dirtyRect {
    (void)dirtyRect;
    const NSRect b = self.bounds;
    if (b.size.width < 1.0 || b.size.height < 1.0) return;
    NSRect crop;
    if (_portrait) {
        const CGFloat cw = round(b.size.height * 9.0 / 16.0);
        crop = NSMakeRect(round((b.size.width - cw) / 2.0), 0.0, cw, b.size.height);
    } else {
        const CGFloat ch = round(b.size.width * 9.0 / 16.0);
        crop = NSMakeRect(0.0, round((b.size.height - ch) / 2.0), b.size.width, ch);
    }
    [[NSColor colorWithSRGBRed:4.0 / 255.0 green:6.0 / 255.0 blue:9.0 / 255.0 alpha:0.62] setFill];
    if (_portrait) {
        NSRectFill(NSMakeRect(0.0, 0.0, crop.origin.x, b.size.height));
        NSRectFill(NSMakeRect(NSMaxX(crop), 0.0, b.size.width - NSMaxX(crop), b.size.height));
    } else {
        NSRectFill(NSMakeRect(0.0, 0.0, b.size.width, crop.origin.y));
        NSRectFill(NSMakeRect(0.0, NSMaxY(crop), b.size.width, b.size.height - NSMaxY(crop)));
    }
    NSBezierPath *border = [NSBezierPath bezierPathWithRect:NSInsetRect(crop, 0.5, 0.5)];
    border.lineWidth = 1.5;
    const CGFloat dash[2] = {6.0, 4.0};
    [border setLineDash:dash count:2 phase:0.0];
    [[NSColor colorWithSRGBRed:1.0 green:0.94 blue:0.72 alpha:0.85] setStroke];
    [border stroke];

    NSString *tag = @"录像 16:9";
    NSDictionary *attrs = @{
        NSFontAttributeName: LiuqinChineseFont(11.0, NSFontWeightSemibold),
        NSForegroundColorAttributeName: LiuqinColor(255, 242, 210, 0.96),
    };
    const NSSize ts = [tag sizeWithAttributes:attrs];
    const NSRect pill = NSMakeRect(crop.origin.x + 10.0, NSMaxY(crop) - ts.height - 16.0, ts.width + 16.0, ts.height + 8.0);
    NSBezierPath *pillPath = [NSBezierPath bezierPathWithRoundedRect:pill xRadius:7.0 yRadius:7.0];
    [LiuqinColor(8, 11, 16, 0.72) setFill];
    [pillPath fill];
    [tag drawAtPoint:NSMakePoint(pill.origin.x + 8.0, pill.origin.y + 4.0) withAttributes:attrs];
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

#pragma mark - Focus reticle

@interface LiuqinFocusReticle : NSView
@end
@implementation LiuqinFocusReticle
- (NSView *)hitTest:(NSPoint)point { (void)point; return nil; }
- (void)drawRect:(NSRect)dirtyRect {
    (void)dirtyRect;
    const NSRect b = NSInsetRect(self.bounds, 2.0, 2.0);
    NSShadow *shadow = [NSShadow new];
    shadow.shadowColor = LiuqinColor(0, 0, 0, 0.55);
    shadow.shadowBlurRadius = 4.0;
    shadow.shadowOffset = NSMakeSize(0, -1);
    [NSGraphicsContext saveGraphicsState];
    [shadow set];
    NSBezierPath *box = [NSBezierPath bezierPathWithRoundedRect:b xRadius:8.0 yRadius:8.0];
    box.lineWidth = 2.0;
    [LiuqinColor(255, 214, 64, 0.95) setStroke];
    [box stroke];
    [NSGraphicsContext restoreGraphicsState];
    // Short center crosshair ticks.
    NSBezierPath *cross = [NSBezierPath bezierPath];
    const NSPoint c = NSMakePoint(NSMidX(self.bounds), NSMidY(self.bounds));
    [cross moveToPoint:NSMakePoint(c.x - 7.0, c.y)]; [cross lineToPoint:NSMakePoint(c.x + 7.0, c.y)];
    [cross moveToPoint:NSMakePoint(c.x, c.y - 7.0)]; [cross lineToPoint:NSMakePoint(c.x, c.y + 7.0)];
    cross.lineWidth = 1.4;
    [LiuqinColor(255, 214, 64, 0.75) setStroke];
    [cross stroke];
}
@end

#pragma mark - Sidebar background

@interface LiuqinSidebarView : NSView
@property(nonatomic) BOOL stacked;
@end
@implementation LiuqinSidebarView
- (void)drawRect:(NSRect)dirtyRect {
    (void)dirtyRect;
    const NSRect b = self.bounds;
    [LiuqinColor(25, 29, 36, 1.0) setFill];
    NSRectFill(b);
    NSGradient *grad = [[NSGradient alloc] initWithStartingColor:LiuqinColor(32, 38, 47, 0.55) endingColor:LiuqinColor(21, 25, 31, 0.0)];
    [grad drawInRect:NSMakeRect(1.0, b.size.height - 300.0, b.size.width - 1.0, 300.0) angle:90.0];
    if (_stacked) {
        [LiuqinColor(255, 255, 255, 0.075) setFill];
        NSRectFill(NSMakeRect(0.0, b.size.height - 1.0, b.size.width, 1.0));
    } else {
        [LiuqinColor(255, 255, 255, 0.065) setFill];
        NSRectFill(NSMakeRect(0.0, 0.0, 1.0, b.size.height));
        const CGFloat rowStart = 62.0, rowStep = 84.0;
        for (int i = 0; i < 4; ++i) {
            const CGFloat y = b.size.height - (rowStart + i * rowStep + 34.0);
            [LiuqinColor(255, 255, 255, 0.055) setFill];
            NSRectFill(NSMakeRect(14.0, y, b.size.width - 28.0, 1.0));
        }
    }
}
@end

#pragma mark - Video recorder

@interface LiuqinVideoRecorder : NSObject
@property(nonatomic, readonly) NSString *path;
- (BOOL)startWithRotation:(int)rotation;
- (void)appendBGRA:(const uint8_t *)bgra width:(uint32_t)width height:(uint32_t)height
            stride:(size_t)stride hostTimeNs:(uint64_t)hostTimeNs;
- (BOOL)finish;
@end
@implementation LiuqinVideoRecorder {
    AVAssetWriter *_writer;
    AVAssetWriterInput *_input;
    AVAssetWriterInputPixelBufferAdaptor *_adaptor;
    NSString *_path;
    int _rotation;
    uint32_t _outW, _outH;
    NSMutableData *_rotated;
    BOOL _sessionStarted;
    uint64_t _startNs;
    CMTime _lastPts;
}
@synthesize path = _path;
- (BOOL)startWithRotation:(int)rotation {
    _rotation = (rotation == 90 || rotation == 180 || rotation == 270) ? rotation : 0;
    const BOOL swap = (_rotation == 90 || _rotation == 270);
    _outW = swap ? 1080u : 1920u;
    _outH = swap ? 1920u : 1080u;
    _rotated = nil;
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
        AVVideoWidthKey: @(_outW),
        AVVideoHeightKey: @(_outH),
        AVVideoCompressionPropertiesKey: compression,
    };
    _input = [AVAssetWriterInput assetWriterInputWithMediaType:AVMediaTypeVideo outputSettings:settings];
    _input.expectsMediaDataInRealTime = YES;
    NSDictionary *sourceAttrs = @{
        (__bridge NSString *)kCVPixelBufferPixelFormatTypeKey: @(kCVPixelFormatType_32BGRA),
        (__bridge NSString *)kCVPixelBufferWidthKey: @(_outW),
        (__bridge NSString *)kCVPixelBufferHeightKey: @(_outH),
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
        BOOL rotateOk = YES;
        if (_rotation != 0) {
            const BOOL swap = (_rotation == 90 || _rotation == 270);
            const uint32_t rotW = swap ? cropH : cropW;
            const uint32_t rotH = swap ? cropW : cropH;
            const NSUInteger needed = (NSUInteger)rotW * (NSUInteger)rotH * 4u;
            if (!_rotated || _rotated.length < needed) _rotated = [NSMutableData dataWithLength:needed];
            vImage_Buffer rotated = {
                .data = _rotated.mutableBytes,
                .height = rotH,
                .width = rotW,
                .rowBytes = (size_t)rotW * 4u,
            };
            const uint8_t rotConst = _rotation == 90 ? kRotate90DegreesClockwise
                                    : _rotation == 180 ? kRotate180DegreesClockwise
                                                       : kRotate270DegreesClockwise;
            const Pixel_8888 back = {0, 0, 0, 0};
            rotateOk = vImageRotate90_ARGB8888(&src, &rotated, rotConst, back, kvImageNoFlags) == kvImageNoError;
            src = rotated;
        }
        vImage_Buffer dst = {
            .data = CVPixelBufferGetBaseAddress(pb),
            .height = _outH,
            .width = _outW,
            .rowBytes = CVPixelBufferGetBytesPerRow(pb),
        };
        const vImage_Error err = rotateOk ? vImageScale_ARGB8888(&src, &dst, NULL, kvImageHighQualityResampling) : kvImageInternalError;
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

#pragma mark - Tuning defaults and sysctl

typedef struct {
    float exposure_ev;
    float contrast;
    float saturation;
    float black_level;
    float white_level;
    float wb_auto;
    float wb_balance;
    float wb_green_red;
    float flip_h;
    float rear_flip;      // 1 = rear vertical flip on (sysctl mode 2), 0 = off
} LiuqinTuning;

#define kLiuqinTuningDirectory "/Users/Shared/LiuqinCamera"
#define kLiuqinTuningPath "/Users/Shared/LiuqinCamera/tuning.conf"

static LiuqinTuning liuqinTuningBuiltinDefaultsForCamera(BOOL front)
{
    LiuqinTuning t = {
        front ? kSm8475CameraFrontDefaultExposureEV : kSm8475CameraDefaultExposureEV,
        kSm8475CameraDefaultContrast,
        front ? kSm8475CameraFrontDefaultSaturation : kSm8475CameraDefaultSaturation,
        kSm8475CameraDefaultBlackLevel, kSm8475CameraDefaultWhiteLevel,
        kSm8475CameraDefaultWBAuto, kSm8475CameraDefaultWBBalance,
        kSm8475CameraDefaultWBGreenRed, 0.0f, 1.0f,
    };
    return t;
}

static void liuqinTuningClampWithDefaults(LiuqinTuning *t, const LiuqinTuning *defaults)
{
    if (!t) return;
    if (!isfinite(t->exposure_ev)) t->exposure_ev = defaults->exposure_ev;
    if (!isfinite(t->contrast)) t->contrast = defaults->contrast;
    if (!isfinite(t->saturation)) t->saturation = defaults->saturation;
    if (!isfinite(t->black_level)) t->black_level = defaults->black_level;
    if (!isfinite(t->white_level)) t->white_level = defaults->white_level;
    if (!isfinite(t->wb_auto)) t->wb_auto = defaults->wb_auto;
    if (!isfinite(t->wb_balance)) t->wb_balance = defaults->wb_balance;
    if (!isfinite(t->wb_green_red)) t->wb_green_red = defaults->wb_green_red;
    if (!isfinite(t->flip_h)) t->flip_h = defaults->flip_h;
    if (!isfinite(t->rear_flip)) t->rear_flip = defaults->rear_flip;
    if (t->exposure_ev < -2.0f) t->exposure_ev = -2.0f;
    if (t->exposure_ev > 2.0f) t->exposure_ev = 2.0f;
    if (t->contrast < 0.25f) t->contrast = 0.25f;
    if (t->contrast > 4.0f) t->contrast = 4.0f;
    if (t->saturation < 0.0f) t->saturation = 0.0f;
    if (t->saturation > 4.0f) t->saturation = 4.0f;
    if (t->black_level < 0.0f) t->black_level = 0.0f;
    if (t->black_level > 128.0f) t->black_level = 128.0f;
    if (t->white_level < 16.0f) t->white_level = 16.0f;
    if (t->white_level > 255.0f) t->white_level = 255.0f;
    if (t->white_level <= t->black_level + 1.0f) {
        t->black_level = 0.0f;
        t->white_level = 255.0f;
    }
    t->wb_auto = t->wb_auto >= 0.5f ? 1.0f : 0.0f;
    if (t->wb_balance < -1.0f) t->wb_balance = -1.0f;
    if (t->wb_balance > 1.0f) t->wb_balance = 1.0f;
    if (t->wb_green_red < -1.0f) t->wb_green_red = -1.0f;
    if (t->wb_green_red > 1.0f) t->wb_green_red = 1.0f;
    t->flip_h = t->flip_h >= 0.5f ? 1.0f : 0.0f;
    t->rear_flip = t->rear_flip >= 0.5f ? 1.0f : 0.0f;
}

// Read tuning.conf into separate rear and front presets. Legacy unprefixed keys
// belong to the rear camera (and were the shared defaults before the split);
// keys with a "front." prefix override the front camera.
static int liuqinTuningLoadDefault(LiuqinTuning *rear, LiuqinTuning *front)
{
    const LiuqinTuning rearDefaults = liuqinTuningBuiltinDefaultsForCamera(NO);
    const LiuqinTuning frontDefaults = liuqinTuningBuiltinDefaultsForCamera(YES);
    if (!rear || !front) return 0;
    *rear = rearDefaults;
    *front = frontDefaults;
    FILE *f = fopen(kLiuqinTuningPath, "r");
    if (!f) return 0;
    char line[256];
    int seenRear = 0, seenFront = 0;
    while (fgets(line, sizeof line, f)) {
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = 0;
        char *key = line;
        while (*key == ' ' || *key == '\t') ++key;
        char *kend = key + strlen(key);
        while (kend > key && (kend[-1] == ' ' || kend[-1] == '\t' || kend[-1] == '\r' || kend[-1] == '\n')) --kend;
        *kend = 0;
        char *val = eq + 1;
        while (*val == ' ' || *val == '\t') ++val;
        char *end = NULL;
        errno = 0;
        double v = strtod(val, &end);
        if (end == val || errno) continue;
        LiuqinTuning *t = rear;
        int *seen = &seenRear;
        if (!strncmp(key, "front.", 6)) { t = front; seen = &seenFront; key += 6; }
        if (!strcmp(key, "saturation")) { t->saturation = (float)v; *seen |= 1; }
        else if (!strcmp(key, "exposureEV") || !strcmp(key, "exposure")) { t->exposure_ev = (float)v; *seen |= 2; }
        else if (!strcmp(key, "contrast")) { t->contrast = (float)v; *seen |= 4; }
        else if (!strcmp(key, "black") || !strcmp(key, "blackLevel")) { t->black_level = (float)v; *seen |= 8; }
        else if (!strcmp(key, "white") || !strcmp(key, "whiteLevel")) { t->white_level = (float)v; *seen |= 16; }
        else if (!strcmp(key, "wbAuto")) { t->wb_auto = (float)v; *seen |= 32; }
        else if (!strcmp(key, "wbBalance")) { t->wb_balance = (float)v; *seen |= 64; }
        else if (!strcmp(key, "wbGreenRed")) { t->wb_green_red = (float)v; *seen |= 128; }
        else if (!strcmp(key, "flipH") || !strcmp(key, "mirror")) { t->flip_h = (float)v; *seen |= 256; }
        else if (!strcmp(key, "rearFlip")) { t->rear_flip = (float)v; *seen |= 512; }
    }
    fclose(f);
    liuqinTuningClampWithDefaults(rear, &rearDefaults);
    liuqinTuningClampWithDefaults(front, &frontDefaults);
    return (seenRear || seenFront) ? 1 : 0;
}

static int liuqinTuningSaveDefault(const LiuqinTuning *rear, const LiuqinTuning *front)
{
    if (!rear || !front) return -1;
    LiuqinTuning r = *rear, f = *front;
    const LiuqinTuning rearDefaults = liuqinTuningBuiltinDefaultsForCamera(NO);
    const LiuqinTuning frontDefaults = liuqinTuningBuiltinDefaultsForCamera(YES);
    liuqinTuningClampWithDefaults(&r, &rearDefaults);
    liuqinTuningClampWithDefaults(&f, &frontDefaults);
    if (mkdir(kLiuqinTuningDirectory, 0755) != 0 && errno != EEXIST) return -1;
    char tmp[256];
    snprintf(tmp, sizeof tmp, "%s.tmp.%ld", kLiuqinTuningPath, (long)getpid());
    FILE *fout = fopen(tmp, "w");
    if (!fout) return -1;
    fprintf(fout, "saturation=%.6f\nexposureEV=%.6f\ncontrast=%.6f\nblack=%.6f\nwhite=%.6f\n"
                  "wbAuto=%.0f\nwbBalance=%.6f\nwbGreenRed=%.6f\nflipH=%.0f\nrearFlip=%.0f\n"
                  "front.saturation=%.6f\nfront.exposureEV=%.6f\nfront.contrast=%.6f\nfront.black=%.6f\nfront.white=%.6f\n"
                  "front.wbAuto=%.0f\nfront.wbBalance=%.6f\nfront.wbGreenRed=%.6f\nfront.flipH=%.0f\nfront.rearFlip=%.0f\n",
            r.saturation, r.exposure_ev, r.contrast, r.black_level, r.white_level,
            r.wb_auto, r.wb_balance, r.wb_green_red, r.flip_h, r.rear_flip,
            f.saturation, f.exposure_ev, f.contrast, f.black_level, f.white_level,
            f.wb_auto, f.wb_balance, f.wb_green_red, f.flip_h, f.rear_flip);
    const int closerc = fclose(fout);
    if (closerc != 0) { unlink(tmp); return -1; }
    chmod(tmp, 0644);
    if (rename(tmp, kLiuqinTuningPath) != 0) { unlink(tmp); return -1; }
    return 0;
}

static void liuqin_cam_sysctl_set(const char *name, int v)
{
    sysctlbyname(name, NULL, NULL, &v, sizeof(v));
}

static int LiuqinCurrentDisplayRotation(void)
{
    int deg = (int)lround(CGDisplayRotation(CGMainDisplayID()));
    deg = ((deg % 360) + 360) % 360;
    return (deg == 90 || deg == 180 || deg == 270) ? deg : 0;
}

static CGImagePropertyOrientation LiuqinOrientationForRotation(int rot)
{
    if (rot == 90) return kCGImagePropertyOrientationRight;
    if (rot == 180) return kCGImagePropertyOrientationDown;
    if (rot == 270) return kCGImagePropertyOrientationLeft;
    return kCGImagePropertyOrientationUp;
}

#pragma mark - App

@interface LiuqinCameraApp : NSObject <NSApplicationDelegate, NSWindowDelegate, AVCaptureVideoDataOutputSampleBufferDelegate>
@end

@implementation LiuqinCameraApp {
    NSWindow *_window;
    NSImageView *_previewView;
    NSTextField *_statusLabel;
    LiuqinTimerOverlay *_timerOverlay;
    LiuqinRecordingCropOverlay *_recordCropOverlay;
    LiuqinToastView *_toast;
    LiuqinFocusReticle *_reticle;
    NSTimer *_reticleTimer;
    NSLock *_focusLock;
    double _focusX, _focusY;
    LiuqinSidebarView *_sidebar;
    NSTextField *_cameraLabel;
    LiuqinTextButton *_rearCameraButton;
    LiuqinTextButton *_frontCameraButton;
    NSTextField *_rowLabels[7];
    LiuqinSlider *_sliders[5];
    NSTextField *_valueLabels[5];
    LiuqinSlider *_wbSlider, *_rgSlider;
    LiuqinTextButton *_wbAutoButton;
    NSTextField *_wbValueLabel, *_rgValueLabel;
    LiuqinShutterView *_shutter;
    LiuqinRecordDot *_recordDot;
    LiuqinIconButton *_flipButton;
    LiuqinIconButton *_rearFlipButton;
    LiuqinIconButton *_resetButton;
    LiuqinIconButton *_saveButton;
    double _values[5];
    BOOL _wbAuto;
    double _wbBalance;
    double _wbGreenRed;
    BOOL _mirror;
    BOOL _rearFlip;
    BOOL _usingFront;
    LiuqinTuning _cameraTunings[2];   // [0] rear, [1] front
    NSLock *_tuningLock;
    NSBitmapImageRep *_latest;
    dispatch_queue_t _captureQueue;
    LiuqinCameraClient *_rawClient;
    atomic_bool _rawStop;
    atomic_int _wantedSensor;
    CIContext *_ciContext;
    atomic_bool _wantRecording;
    LiuqinVideoRecorder *_recorder;
    atomic_bool _previewActive;
    BOOL _statusHidden;
    atomic_int _displayRotation;
}

- (instancetype)init {
    self = [super init];
    if (self) {
        _tuningLock = [NSLock new];
        _focusLock = [NSLock new];
        _focusX = 0.5;
        _focusY = 0.5;
        _captureQueue = dispatch_queue_create("org.unixnu.liuqin-camera.raw", DISPATCH_QUEUE_SERIAL);
        _ciContext = [CIContext context];
        atomic_init(&_rawStop, false);
        atomic_init(&_wantedSensor, 1);
        atomic_init(&_wantRecording, false);
        atomic_init(&_previewActive, false);
        LiuqinTuning rear = liuqinTuningBuiltinDefaultsForCamera(NO);
        LiuqinTuning front = liuqinTuningBuiltinDefaultsForCamera(YES);
        liuqinTuningLoadDefault(&rear, &front);
        _cameraTunings[0] = rear;
        _cameraTunings[1] = front;
        LiuqinTuning t = rear;
        _values[0] = t.exposure_ev;
        _values[1] = t.contrast;
        _values[2] = t.saturation;
        _values[3] = t.white_level;
        _values[4] = t.black_level;
        _wbAuto = t.wb_auto >= 0.5f;
        _wbBalance = t.wb_balance;
        _wbGreenRed = t.wb_green_red;
        _mirror = t.flip_h >= 0.5f;
        _rearFlip = t.rear_flip >= 0.5f;
        _usingFront = NO;
        _statusHidden = YES;
        atomic_init(&_displayRotation, 0);
    }
    return self;
}

- (LiuqinTuning)tuningLocked {
    LiuqinTuning t = {
        (float)_values[0], (float)_values[1], (float)_values[2], (float)_values[4], (float)_values[3],
        _wbAuto ? 1.0f : 0.0f, (float)_wbBalance, (float)_wbGreenRed, _mirror ? 1.0f : 0.0f, _rearFlip ? 1.0f : 0.0f,
    };
    return t;
}
- (LiuqinTuning)snapshotTuning {
    [_tuningLock lock];
    LiuqinTuning t = [self tuningLocked];
    [_tuningLock unlock];
    return t;
}
- (void)applyTuningToSysctl {
    LiuqinTuning t = [self snapshotTuning];
    liuqin_cam_sysctl_set("kern.liuqin_cam_exposure_ev", (int)lroundf(t.exposure_ev * 1000.0f));
    liuqin_cam_sysctl_set("kern.liuqin_cam_contrast", (int)lroundf(t.contrast * 1000.0f));
    liuqin_cam_sysctl_set("kern.liuqin_cam_saturation", (int)lroundf(t.saturation * 1000.0f));
    liuqin_cam_sysctl_set("kern.liuqin_cam_black", (int)lroundf(t.black_level * 1000.0f));
    liuqin_cam_sysctl_set("kern.liuqin_cam_white", (int)lroundf(t.white_level * 1000.0f));
    liuqin_cam_sysctl_set("kern.liuqin_cam_wb_auto", t.wb_auto >= 0.5f ? 1 : 0);
    liuqin_cam_sysctl_set("kern.liuqin_cam_wb_balance", (int)lroundf(t.wb_balance * 1000.0f));
    liuqin_cam_sysctl_set("kern.liuqin_cam_wb_green_red", (int)lroundf(t.wb_green_red * 1000.0f));
    liuqin_cam_sysctl_set("kern.liuqin_cam_flip_h", t.flip_h >= 0.5f ? 1 : 0);
    liuqin_cam_sysctl_set("kern.liuqin_rear_cam_flip", t.rear_flip >= 0.5f ? 2 : 0);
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
    _wbValueLabel.stringValue = _wbAuto ? @"自动" : [NSString stringWithFormat:@"%+.0f", _wbBalance * 100.0];
    _rgValueLabel.stringValue = [NSString stringWithFormat:@"%+.0f", _wbGreenRed * 100.0];
}
- (void)refreshNewControlState {
    _wbSlider.dimmed = _wbAuto;
    _wbSlider.doubleValue = _wbAuto ? 0.0 : _wbBalance * 100.0;
    _wbAutoButton.active = _wbAuto;
    _rgSlider.doubleValue = _wbGreenRed * 100.0;
    [self refreshValueLabels];
}
- (void)setValuesFromTuning:(LiuqinTuning)t apply:(BOOL)apply {
    _values[0] = t.exposure_ev;
    _values[1] = t.contrast;
    _values[2] = t.saturation;
    _values[3] = t.white_level;
    _values[4] = t.black_level;
    _wbAuto = t.wb_auto >= 0.5f;
    _wbBalance = t.wb_balance;
    _wbGreenRed = t.wb_green_red;
    _mirror = t.flip_h >= 0.5f;
    _rearFlip = t.rear_flip >= 0.5f;
    const double ranges[5][2] = {{-2.0, 2.0}, {0.25, 4.0}, {0.0, 4.0}, {16.0, 255.0}, {0.0, 128.0}};
    for (int i = 0; i < 5; ++i) {
        double v = _values[i];
        if (v < ranges[i][0]) v = ranges[i][0];
        if (v > ranges[i][1]) v = ranges[i][1];
        _sliders[i].doubleValue = v;
    }
    if (_wbBalance < -1.0) _wbBalance = -1.0;
    if (_wbBalance > 1.0) _wbBalance = 1.0;
    if (_wbGreenRed < -1.0) _wbGreenRed = -1.0;
    if (_wbGreenRed > 1.0) _wbGreenRed = 1.0;
    [self refreshNewControlState];
    if (apply) [self applyTuningToSysctl];
}
- (void)sliderChanged:(LiuqinSlider *)sender {
    if (sender == _wbSlider) {
        _wbAuto = NO;
        _wbBalance = sender.doubleValue / 100.0;
        if (_wbBalance < -1.0) _wbBalance = -1.0;
        if (_wbBalance > 1.0) _wbBalance = 1.0;
        [self refreshNewControlState];
        [self applyTuningToSysctl];
        return;
    }
    if (sender == _rgSlider) {
        _wbGreenRed = sender.doubleValue / 100.0;
        if (_wbGreenRed < -1.0) _wbGreenRed = -1.0;
        if (_wbGreenRed > 1.0) _wbGreenRed = 1.0;
        [self refreshValueLabels];
        [self applyTuningToSysctl];
        return;
    }
    NSInteger idx = -1;
    for (int i = 0; i < 5; ++i) if (_sliders[i] == sender) { idx = i; break; }
    if (idx < 0) return;
    _values[idx] = sender.doubleValue;
    [self refreshValueLabels];
    [self applyTuningToSysctl];
}
- (void)whiteBalanceAutoTapped:(id)sender {
    (void)sender;
    _wbAuto = YES;
    _wbBalance = 0.0;
    [self refreshNewControlState];
    [self applyTuningToSysctl];
}
- (void)toggleMirror:(id)sender {
    (void)sender;
    _mirror = !_mirror;
    [self applyTuningToSysctl];
    [self showToast:_mirror ? @"水平镜像已开启" : @"水平镜像已关闭"];
}
- (void)toggleRearFlip:(id)sender {
    (void)sender;
    _rearFlip = !_rearFlip;
    [self applyTuningToSysctl];
    [self showToast:_rearFlip ? @"后摄垂直翻转已开启" : @"后摄垂直翻转已关闭"];
}
- (void)showToast:(NSString *)message {
    [_toast showMessage:message duration:2.2];
}
- (void)showStatus:(NSString *)status {
    _statusHidden = NO;
    if (!status.length) { _statusLabel.hidden = YES; return; }
    _statusLabel.stringValue = status;
    _statusLabel.hidden = NO;
}
- (void)hideStatus { _statusHidden = YES; _statusLabel.hidden = YES; }

- (void)resetTuning:(id)sender {
    (void)sender;
    LiuqinTuning t = liuqinTuningBuiltinDefaultsForCamera(_usingFront);
    [_tuningLock lock];
    _cameraTunings[_usingFront ? 1 : 0] = t;
    [_tuningLock unlock];
    [self setValuesFromTuning:t apply:YES];
    [self showToast:_usingFront ? @"已恢复前置默认参数" : @"已恢复后置默认参数"];
}
- (void)saveTuning:(id)sender {
    (void)sender;
    LiuqinTuning t = [self snapshotTuning];
    [_tuningLock lock];
    _cameraTunings[_usingFront ? 1 : 0] = t;
    LiuqinTuning rear = _cameraTunings[0];
    LiuqinTuning front = _cameraTunings[1];
    [_tuningLock unlock];
    if (liuqinTuningSaveDefault(&rear, &front) == 0) {
        [self showToast:@"已设为前后摄默认参数"];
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
    // Bake the display rotation into the pixels and write no orientation/Exif rotation metadata.
    CGImageRef cg = _latest.CGImage;
    CGImageDestinationRef dest = cg ? CGImageDestinationCreateWithURL((__bridge CFURLRef)[NSURL fileURLWithPath:file],
                                                                      CFSTR("public.png"), 1, NULL) : NULL;
    BOOL ok = NO;
    if (dest && cg) {
        CGImageDestinationAddImage(dest, cg, NULL);
        ok = CGImageDestinationFinalize(dest);
    }
    if (dest) CFRelease(dest);
    if (ok) {
        [self showToast:@"照片已保存到 ~/Pictures"];
    } else {
        [self showToast:@"照片保存失败"];
    }
}
- (void)toggleRecording:(id)sender {
    (void)sender;
    if (!atomic_load(&_previewActive)) { [self showToast:@"摄像头尚未就绪"]; return; }
    const BOOL want = !atomic_load(&_wantRecording);
    atomic_store(&_wantRecording, want);
    _recordDot.recording = want;
    _recordCropOverlay.hidden = !want;
    [_recordCropOverlay setNeedsDisplay:YES];
    if (want) [_timerOverlay start]; else [_timerOverlay stop];
}
- (void)recordingFailed:(NSString *)message {
    atomic_store(&_wantRecording, false);
    [_timerOverlay stop];
    _recordCropOverlay.hidden = YES;
    _recordDot.recording = NO;
    [self showToast:message ?: @"录像失败"];
}
- (void)recordingFinishedWithPath:(NSString *)path ok:(BOOL)ok {
    [_timerOverlay stop];
    _recordCropOverlay.hidden = YES;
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

- (void)positionReticle {
    if (!_reticle || !_previewView) return;
    const NSRect p = _previewView.frame;
    const CGFloat size = 66.0;
    const CGFloat half = size * 0.5;
    CGFloat cx = p.origin.x + _focusX * p.size.width;
    CGFloat cy = p.origin.y + (1.0 - _focusY) * p.size.height;
    cx = MAX(p.origin.x + half, MIN(NSMaxX(p) - half, cx));
    cy = MAX(p.origin.y + half, MIN(NSMaxY(p) - half, cy));
    _reticle.frame = NSMakeRect(cx - half, cy - half, size, size);
}

- (void)applyWindowFrameForRotation:(int)rot {
    if (!_window) return;
    const BOOL portrait = (rot == 90 || rot == 270);
    CGFloat contentW = portrait ? 735.0 : 1287.0;
    CGFloat contentH = portrait ? 1287.0 : 735.0;
    NSScreen *screen = _window.screen ?: NSScreen.mainScreen;
    if (screen) {
        const NSRect visible = screen.visibleFrame;
        contentW = MIN(contentW, MAX(480.0, visible.size.width));
        contentH = MIN(contentH, MAX(360.0, visible.size.height - 40.0));
    }
    const NSSize current = _window.contentView.bounds.size;
    if (fabs(current.width - contentW) > 0.5 || fabs(current.height - contentH) > 0.5) {
        [_window setContentSize:NSMakeSize(contentW, contentH)];
    }
    [_window center];
}

- (void)screenParametersChanged:(NSNotification *)notification {
    (void)notification;
    const int rot = LiuqinCurrentDisplayRotation();
    const int old = atomic_load_explicit(&_displayRotation, memory_order_relaxed);
    if (rot != old) {
        atomic_store_explicit(&_displayRotation, rot, memory_order_relaxed);
        _latest = nil;
        [self applyWindowFrameForRotation:rot];
    }
    [self layoutUI];
}

- (void)layoutUI {
    if (!_window || !_previewView || !_sidebar) return;
    const NSRect bounds = _window.contentView.bounds;
    const CGFloat w = bounds.size.width, h = bounds.size.height;
    if (w < 1.0 || h < 1.0) return;
    const int displayRotation = atomic_load_explicit(&_displayRotation, memory_order_relaxed);
    const BOOL portrait = (displayRotation == 90 || displayRotation == 270);

    if (portrait) {
        // Stacked portrait layout: 3:4 preview on top, compact two-column controls below.
        // The preview has the same physical size as the landscape one rotated (980x735 -> 735x980).
        const CGFloat previewH = MIN(w * 4.0 / 3.0, h - 250.0);
        const CGFloat previewW = previewH * 3.0 / 4.0;
        const CGFloat previewX = (w - previewW) / 2.0;
        const CGFloat previewY = h - previewH;
        _previewView.frame = NSMakeRect(previewX, previewY, previewW, previewH);
        _recordCropOverlay.frame = _previewView.frame;
        _recordCropOverlay.portrait = YES;
        [_recordCropOverlay setNeedsDisplay:YES];
        _timerOverlay.frame = NSMakeRect(previewX + (previewW - 148.0) / 2.0, previewY + previewH - 52.0, 148, 34);
        _statusLabel.frame = NSMakeRect(previewX + (previewW - 320.0) / 2.0, previewY + (previewH - 36.0) / 2.0, 320, 36);

        const CGFloat panelH = MAX(1.0, previewY);
        _sidebar.stacked = YES;
        _sidebar.frame = NSMakeRect(0, 0, w, panelH);
        const CGFloat margin = 14.0, labelW = 56.0, valueW = 44.0, colGap = 14.0;
        const CGFloat colW = MAX(160.0, (w - 2.0 * margin - colGap) / 2.0);
        const CGFloat headerY = panelH - 40.0;
        const CGFloat rowY0 = headerY - 32.0;
        const CGFloat rowStep = 31.0;

        _cameraLabel.frame = NSMakeRect(margin, headerY + 11.0, labelW, 18);
        _rearCameraButton.frame = NSMakeRect(margin + 60.0, headerY + 8.0, 84.0, 24.0);
        _frontCameraButton.frame = NSMakeRect(margin + 60.0 + 90.0, headerY + 8.0, 84.0, 24.0);
        _saveButton.frame = NSMakeRect(w - margin - 34.0, headerY + 3.0, 34, 34);
        _resetButton.frame = NSMakeRect(w - margin - 34.0 - 6.0 - 34.0, headerY + 3.0, 34, 34);

        static const int cellRow[7] = {0, 1, 2, 3, 0, 1, 2};
        static const int cellCol[7] = {0, 0, 0, 0, 1, 1, 1};
        for (int k = 0; k < 7; ++k) {
            const CGFloat cellX = margin + cellCol[k] * (colW + colGap);
            const CGFloat rowY = rowY0 - cellRow[k] * rowStep;
            const CGFloat sliderX = cellX + labelW + 4.0;
            if (k == 0) {
                const CGFloat autoW = 42.0, valueW0 = 42.0;
                const CGFloat valueX = cellX + colW - valueW0;
                const CGFloat autoX = valueX - 4.0 - autoW;
                _rowLabels[0].frame = NSMakeRect(cellX, rowY, labelW, 20);
                _wbSlider.frame = NSMakeRect(sliderX, rowY - 2.0, MAX(40.0, autoX - 4.0 - sliderX), 24);
                _wbAutoButton.frame = NSMakeRect(autoX, rowY - 1.0, autoW, 22);
                _wbValueLabel.frame = NSMakeRect(valueX, rowY, valueW0, 20);
            } else if (k == 1) {
                const CGFloat valueX = cellX + colW - valueW;
                _rowLabels[1].frame = NSMakeRect(cellX, rowY, labelW, 20);
                _rgSlider.frame = NSMakeRect(sliderX, rowY - 2.0, MAX(40.0, valueX - 4.0 - sliderX), 24);
                _rgValueLabel.frame = NSMakeRect(valueX, rowY, valueW, 20);
            } else {
                const int i = k - 2;
                const CGFloat valueX = cellX + colW - valueW;
                _rowLabels[i + 2].frame = NSMakeRect(cellX, rowY, labelW, 20);
                _sliders[i].frame = NSMakeRect(sliderX, rowY - 2.0, MAX(40.0, valueX - 4.0 - sliderX), 24);
                _valueLabels[i].frame = NSMakeRect(valueX, rowY, valueW, 20);
            }
        }

        const CGFloat bottomY = 16.0;
        _rearFlipButton.frame = NSMakeRect(margin, bottomY + 18.0, 40, 40);
        _flipButton.frame = NSMakeRect(margin + 48.0, bottomY + 18.0, 40, 40);
        const CGFloat groupW = 76.0 + 16.0 + 36.0;
        const CGFloat groupX = (w - groupW) / 2.0;
        _shutter.frame = NSMakeRect(groupX, bottomY, 76, 76);
        _recordDot.frame = NSMakeRect(groupX + 76.0 + 16.0, bottomY + 20.0, 36, 36);
        _toast.frame = NSMakeRect(margin, bottomY + 84.0, MAX(80.0, w - 2.0 * margin), 28);
        [self positionReticle];
        return;
    }

    const CGFloat minSidebar = 307.0;
    CGFloat sidebarW = w - h * 4.0 / 3.0;
    if (sidebarW < minSidebar) sidebarW = minSidebar;
    if (sidebarW > w - 240.0) sidebarW = MAX(180.0, w * 0.24);
    const CGFloat regionW = MAX(1.0, w - sidebarW);
    const CGFloat imageAspect = 4.0 / 3.0;
    const CGFloat previewW = MIN(regionW, h * imageAspect);
    const CGFloat previewH = previewW / imageAspect;
    const CGFloat previewY = (h - previewH) / 2.0;

    _previewView.frame = NSMakeRect(0, previewY, previewW, previewH);
    _recordCropOverlay.frame = _previewView.frame;
    _recordCropOverlay.portrait = NO;
    [_recordCropOverlay setNeedsDisplay:YES];
    _timerOverlay.frame = NSMakeRect((previewW - 148.0) / 2.0, previewY + previewH - 52.0, 148, 34);
    _statusLabel.frame = NSMakeRect((previewW - 320.0) / 2.0, previewY + (previewH - 36.0) / 2.0, 320, 36);

    _sidebar.stacked = NO;
    _sidebar.frame = NSMakeRect(regionW, 0, sidebarW, h);
    const CGFloat sw = sidebarW, sh = h;
    const CGFloat margin = 14.0, sliderX = 76.0, valueW = 50.0;
    const CGFloat theValueX = sw - margin - valueW;
    const CGFloat rowStep = 54.0;
    const CGFloat cameraRowY = sh - 44.0;
    const CGFloat rowY0 = cameraRowY - rowStep;

    _cameraLabel.frame = NSMakeRect(margin, cameraRowY, 58, 20);
    _rearCameraButton.frame = NSMakeRect(sliderX, cameraRowY - 2.0, 100.0, 24.0);
    _frontCameraButton.frame = NSMakeRect(sliderX + 108.0, cameraRowY - 2.0, 100.0, 24.0);

    {
        const CGFloat rowY = rowY0;
        const CGFloat valueW0 = 34.0, autoW = 46.0;
        const CGFloat vx0 = sw - 10.0 - valueW0;
        const CGFloat autoX = vx0 - 8.0 - autoW;
        _rowLabels[0].frame = NSMakeRect(margin, rowY, 58, 20);
        _wbSlider.frame = NSMakeRect(sliderX, rowY - 2.0, MAX(50.0, autoX - 8.0 - sliderX), 24);
        _wbAutoButton.frame = NSMakeRect(autoX, rowY - 1.0, autoW, 22);
        _wbValueLabel.frame = NSMakeRect(vx0, rowY, valueW0, 20);
    }
    {
        const CGFloat rowY = rowY0 - rowStep;
        _rowLabels[1].frame = NSMakeRect(margin, rowY, 58, 20);
        _rgSlider.frame = NSMakeRect(sliderX, rowY - 2.0, MAX(50.0, theValueX - 8.0 - sliderX), 24);
        _rgValueLabel.frame = NSMakeRect(theValueX, rowY, valueW, 20);
    }
    for (int i = 0; i < 5; ++i) {
        const CGFloat rowY = rowY0 - (i + 2) * rowStep;
        _rowLabels[i + 2].frame = NSMakeRect(margin, rowY, 58, 20);
        _sliders[i].frame = NSMakeRect(sliderX, rowY - 2.0, MAX(50.0, theValueX - 8.0 - sliderX), 24);
        _valueLabels[i].frame = NSMakeRect(theValueX, rowY, valueW, 20);
    }

    const CGFloat leftX = 18.0;
    _rearFlipButton.frame = NSMakeRect(leftX, 114, 40, 40);
    _flipButton.frame = NSMakeRect(leftX + 48.0, 114, 40, 40);
    const CGFloat groupW = 76.0 + 16.0 + 36.0;
    const CGFloat groupX = sw - 18.0 - groupW;
    _shutter.frame = NSMakeRect(groupX, 96, 76, 76);
    _recordDot.frame = NSMakeRect(groupX + 76.0 + 16.0, 138, 36, 36);
    _saveButton.frame = NSMakeRect(sw - margin - 40.0, 16, 40, 40);
    _resetButton.frame = NSMakeRect(sw - margin - 40.0 - 10.0 - 40.0, 16, 40, 40);
    _toast.frame = NSMakeRect(12, 214, MAX(80.0, sw - 24.0), 32);
    [self positionReticle];
}

- (void)hideReticle:(NSTimer *)timer {
    (void)timer;
    _reticle.hidden = YES;
    _reticleTimer = nil;
}

- (void)previewClicked:(NSClickGestureRecognizer *)recognizer {
    if (recognizer.state != NSGestureRecognizerStateEnded || !_previewView) return;
    const NSPoint p = [recognizer locationInView:_previewView];
    const NSRect b = _previewView.bounds;
    if (b.size.width < 1.0 || b.size.height < 1.0) return;
    double fx = (p.x - b.origin.x) / b.size.width;
    double fy = 1.0 - (p.y - b.origin.y) / b.size.height;
    if (fx < 0.0) fx = 0.0; else if (fx > 1.0) fx = 1.0;
    if (fy < 0.0) fy = 0.0; else if (fy > 1.0) fy = 1.0;
    [_focusLock lock];
    _focusX = fx;
    _focusY = fy;
    [_focusLock unlock];
    _reticle.hidden = NO;
    [self positionReticle];
    [_reticleTimer invalidate];
    _reticleTimer = [NSTimer scheduledTimerWithTimeInterval:2.6 target:self selector:@selector(hideReticle:) userInfo:nil repeats:NO];
    if (!_usingFront) liuqin_cam_sysctl_set("kern.liuqin_cam_af_trigger", 1);
}
- (void)windowDidResize:(NSNotification *)notification { (void)notification; [self layoutUI]; }
- (void)windowDidEnterFullScreen:(NSNotification *)notification { (void)notification; [self layoutUI]; }
- (void)windowDidExitFullScreen:(NSNotification *)notification { (void)notification; [self layoutUI]; }

- (void)refreshCameraButtons {
    if (_rearCameraButton) _rearCameraButton.active = !_usingFront;
    if (_frontCameraButton) _frontCameraButton.active = _usingFront;
}
- (void)switchCameraAfterSelectionChange {
    if (atomic_load(&_wantRecording)) {
        atomic_store(&_wantRecording, false);
        [_timerOverlay stop];
        _recordCropOverlay.hidden = YES;
        _recordDot.recording = NO;
    }
    atomic_store(&_previewActive, false);
    _latest = nil;
    [self showStatus:@"正在切换摄像头…"];
    atomic_store(&_wantedSensor, _usingFront ? kSm8475CameraFront : kSm8475CameraRear);
}
- (void)rememberActiveTuning {
    LiuqinTuning current = [self snapshotTuning];
    [_tuningLock lock];
    _cameraTunings[_usingFront ? 1 : 0] = current;
    [_tuningLock unlock];
}
- (void)loadActiveCameraTuning {
    [_tuningLock lock];
    LiuqinTuning t = _cameraTunings[_usingFront ? 1 : 0];
    [_tuningLock unlock];
    [self setValuesFromTuning:t apply:NO];
}
- (void)selectRearCamera:(id)sender {
    (void)sender;
    if (!_usingFront) return;
    [self rememberActiveTuning];
    _usingFront = NO;
    [self loadActiveCameraTuning];
    [self refreshCameraButtons];
    [self switchCameraAfterSelectionChange];
}
- (void)selectFrontCamera:(id)sender {
    (void)sender;
    if (_usingFront) return;
    [self rememberActiveTuning];
    _usingFront = YES;
    [self loadActiveCameraTuning];
    [self refreshCameraButtons];
    [self switchCameraAfterSelectionChange];
}

- (void)buildUI {
    const int displayRotation = LiuqinCurrentDisplayRotation();
    atomic_store_explicit(&_displayRotation, displayRotation, memory_order_relaxed);
    const BOOL portrait = (displayRotation == 90 || displayRotation == 270);
    CGFloat kContentW = portrait ? 735.0 : 1287.0;
    CGFloat kContentH = portrait ? 1287.0 : 735.0;
    if (NSScreen.mainScreen) {
        const NSRect visible = NSScreen.mainScreen.visibleFrame;
        kContentW = MIN(kContentW, MAX(480.0, visible.size.width - 24.0));
        kContentH = MIN(kContentH, MAX(360.0, visible.size.height - 48.0));
    }
    _window = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, kContentW, kContentH)
                                          styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
                                                    NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable
                                            backing:NSBackingStoreBuffered defer:NO];
    _window.title = @"Liuqin Camera";
    _window.titlebarAppearsTransparent = YES;
    _window.backgroundColor = LiuqinColor(20, 24, 30, 1.0);
    _window.appearance = [NSAppearance appearanceNamed:NSAppearanceNameDarkAqua];
    _window.releasedWhenClosed = NO;
    _window.collectionBehavior = NSWindowCollectionBehaviorFullScreenPrimary;
    _window.contentMinSize = NSMakeSize(MIN(1024.0, kContentW), MIN(640.0, kContentH));
    _window.delegate = self;
    [[NSNotificationCenter defaultCenter] addObserver:self selector:@selector(screenParametersChanged:)
                                                 name:NSApplicationDidChangeScreenParametersNotification object:nil];

    NSView *root = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, kContentW, kContentH)];
    root.wantsLayer = YES;
    root.layer.backgroundColor = LiuqinColor(20, 24, 30, 1.0).CGColor;
    _window.contentView = root;

    _previewView = [[NSImageView alloc] initWithFrame:NSMakeRect(0, 0, 980, kContentH)];
    _previewView.imageScaling = NSImageScaleProportionallyUpOrDown;
    _previewView.imageAlignment = NSImageAlignCenter;
    _previewView.wantsLayer = YES;
    _previewView.layer.backgroundColor = LiuqinColor(9, 11, 15, 1.0).CGColor;
    [root addSubview:_previewView];
    NSClickGestureRecognizer *click = [[NSClickGestureRecognizer alloc] initWithTarget:self action:@selector(previewClicked:)];
    click.numberOfClicksRequired = 1;
    [_previewView addGestureRecognizer:click];

    _recordCropOverlay = [[LiuqinRecordingCropOverlay alloc] initWithFrame:_previewView.frame];
    [root addSubview:_recordCropOverlay];

    _reticle = [[LiuqinFocusReticle alloc] initWithFrame:NSMakeRect(0, 0, 66, 66)];
    _reticle.hidden = YES;
    [root addSubview:_reticle];

    _timerOverlay = [[LiuqinTimerOverlay alloc] initWithFrame:NSMakeRect((980.0 - 148.0) / 2.0, kContentH - 52.0, 148, 34)];
    [root addSubview:_timerOverlay];

    _statusLabel = [self makeLabel:@"" font:LiuqinChineseFont(13.0, NSFontWeightMedium) color:LiuqinColor(240, 244, 249, 1.0)];
    _statusLabel.alignment = NSTextAlignmentCenter;
    _statusLabel.lineBreakMode = NSLineBreakByTruncatingTail;
    _statusLabel.frame = NSMakeRect((980.0 - 320.0) / 2.0, (kContentH - 36.0) / 2.0, 320, 36);
    _statusLabel.wantsLayer = YES;
    _statusLabel.layer.backgroundColor = LiuqinColor(8, 11, 16, 0.74).CGColor;
    _statusLabel.layer.cornerRadius = 18.0;
    _statusLabel.layer.borderWidth = 1.0;
    _statusLabel.layer.borderColor = LiuqinColor(255, 255, 255, 0.14).CGColor;
    _statusLabel.hidden = YES;
    [root addSubview:_statusLabel];

    _sidebar = [[LiuqinSidebarView alloc] initWithFrame:NSMakeRect(980, 0, 307, kContentH)];
    [root addSubview:_sidebar];

    _cameraLabel = [self makeLabel:@"摄像头" font:LiuqinChineseFont(13.0, NSFontWeightMedium) color:LiuqinColor(234, 239, 246, 1.0)];
    [_sidebar addSubview:_cameraLabel];
    _rearCameraButton = [[LiuqinTextButton alloc] initWithFrame:NSMakeRect(76, kContentH - 46, 100, 24) title:@"后置"];
    _rearCameraButton.target = self;
    _rearCameraButton.action = @selector(selectRearCamera:);
    _rearCameraButton.toolTip = @"后置摄像头";
    [_sidebar addSubview:_rearCameraButton];
    _frontCameraButton = [[LiuqinTextButton alloc] initWithFrame:NSMakeRect(184, kContentH - 46, 100, 24) title:@"前置"];
    _frontCameraButton.target = self;
    _frontCameraButton.action = @selector(selectFrontCamera:);
    _frontCameraButton.toolTip = @"前置摄像头";
    [_sidebar addSubview:_frontCameraButton];
    [self refreshCameraButtons];

    {
        NSTextField *label = [self makeLabel:@"白平衡" font:LiuqinChineseFont(13.0, NSFontWeightMedium) color:LiuqinColor(234, 239, 246, 1.0)];
        [_sidebar addSubview:label];
        _rowLabels[0] = label;
        _wbSlider = [[LiuqinSlider alloc] initWithFrame:NSMakeRect(76, 600, 120, 24)];
        _wbSlider.minValue = -100.0;
        _wbSlider.maxValue = 100.0;
        _wbSlider.doubleValue = _wbAuto ? 0.0 : _wbBalance * 100.0;
        _wbSlider.dimmed = _wbAuto;
        _wbSlider.target = self;
        _wbSlider.action = @selector(sliderChanged:);
        _wbSlider.toolTip = @"手动白平衡";
        [_sidebar addSubview:_wbSlider];
        _wbAutoButton = [[LiuqinTextButton alloc] initWithFrame:NSMakeRect(158, 600, 46, 22) title:@"自动"];
        _wbAutoButton.target = self;
        _wbAutoButton.action = @selector(whiteBalanceAutoTapped:);
        _wbAutoButton.active = _wbAuto;
        _wbAutoButton.toolTip = @"自动白平衡";
        [_sidebar addSubview:_wbAutoButton];
        _wbValueLabel = [self makeLabel:@"" font:[NSFont monospacedDigitSystemFontOfSize:10.5 weight:NSFontWeightRegular]
                                   color:LiuqinColor(165, 176, 190, 1.0)];
        _wbValueLabel.alignment = NSTextAlignmentRight;
        [_sidebar addSubview:_wbValueLabel];
    }
    {
        NSTextField *label = [self makeLabel:@"红绿" font:LiuqinChineseFont(13.0, NSFontWeightMedium) color:LiuqinColor(234, 239, 246, 1.0)];
        [_sidebar addSubview:label];
        _rowLabels[1] = label;
        _rgSlider = [[LiuqinSlider alloc] initWithFrame:NSMakeRect(76, 546, 150, 24)];
        _rgSlider.minValue = -100.0;
        _rgSlider.maxValue = 100.0;
        _rgSlider.doubleValue = _wbGreenRed * 100.0;
        _rgSlider.target = self;
        _rgSlider.action = @selector(sliderChanged:);
        _rgSlider.toolTip = @"红绿平衡";
        [_sidebar addSubview:_rgSlider];
        _rgValueLabel = [self makeLabel:@"" font:[NSFont monospacedDigitSystemFontOfSize:11.5 weight:NSFontWeightRegular]
                                   color:LiuqinColor(165, 176, 190, 1.0)];
        _rgValueLabel.alignment = NSTextAlignmentRight;
        [_sidebar addSubview:_rgValueLabel];
    }

    NSArray<NSString *> *titles = @[@"曝光补偿", @"对比度", @"饱和度", @"白阶", @"黑阶"];
    const double minVals[5] = {-2.0, 0.25, 0.0, 16.0, 0.0};
    const double maxVals[5] = {2.0, 4.0, 4.0, 255.0, 128.0};
    for (int i = 0; i < 5; ++i) {
        NSTextField *label = [self makeLabel:titles[i] font:LiuqinChineseFont(13.0, NSFontWeightMedium) color:LiuqinColor(234, 239, 246, 1.0)];
        [_sidebar addSubview:label];
        _rowLabels[i + 2] = label;

        LiuqinSlider *slider = [[LiuqinSlider alloc] initWithFrame:NSMakeRect(76, 400 - i * 54, 150, 24)];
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
        [_sidebar addSubview:val];
        _valueLabels[i] = val;
    }
    [self refreshValueLabels];

    _resetButton = [[LiuqinIconButton alloc] initWithFrame:NSMakeRect(203, 16, 40, 40) kind:LiuqinIconReset];
    _resetButton.target = self;
    _resetButton.action = @selector(resetTuning:);
    _resetButton.toolTip = @"恢复内置默认参数";
    [_sidebar addSubview:_resetButton];

    _saveButton = [[LiuqinIconButton alloc] initWithFrame:NSMakeRect(253, 16, 40, 40) kind:LiuqinIconSave];
    _saveButton.target = self;
    _saveButton.action = @selector(saveTuning:);
    _saveButton.toolTip = @"设为摄像头默认参数（对所有调用该摄像头的 App 生效）";
    [_sidebar addSubview:_saveButton];

    _flipButton = [[LiuqinIconButton alloc] initWithFrame:NSMakeRect(66, 114, 40, 40) kind:LiuqinIconFlip];
    _flipButton.target = self;
    _flipButton.action = @selector(toggleMirror:);
    _flipButton.toolTip = @"左右翻转";
    [_sidebar addSubview:_flipButton];

    _rearFlipButton = [[LiuqinIconButton alloc] initWithFrame:NSMakeRect(18, 114, 40, 40) kind:LiuqinIconFlipV];
    _rearFlipButton.target = self;
    _rearFlipButton.action = @selector(toggleRearFlip:);
    _rearFlipButton.toolTip = @"上下翻转（后摄）";
    [_sidebar addSubview:_rearFlipButton];

    _shutter = [[LiuqinShutterView alloc] initWithFrame:NSMakeRect(161, 96, 76, 76)];
    _shutter.target = self;
    _shutter.action = @selector(takePhoto:);
    _shutter.toolTip = @"拍照";
    [_sidebar addSubview:_shutter];

    _recordDot = [[LiuqinRecordDot alloc] initWithFrame:NSMakeRect(253, 138, 36, 36)];
    _recordDot.target = self;
    _recordDot.action = @selector(toggleRecording:);
    _recordDot.recording = NO;
    [_sidebar addSubview:_recordDot];

    _toast = [[LiuqinToastView alloc] initWithFrame:NSMakeRect(12, 214, 283, 32)];
    [_sidebar addSubview:_toast];

    NSMenu *menu = [NSMenu new];
    NSMenuItem *appItem = [NSMenuItem new];
    [menu addItem:appItem];
    appItem.submenu = [NSMenu new];
    [appItem.submenu addItemWithTitle:@"退出 Liuqin Camera" action:@selector(terminate:) keyEquivalent:@"q"];
    NSApp.mainMenu = menu;

    [self refreshNewControlState];
    [self applyWindowFrameForRotation:displayRotation];
    [self layoutUI];
    [_window makeKeyAndOrderFront:nil];
    [NSApp activateIgnoringOtherApps:YES];
}

- (void)applicationDidFinishLaunching:(NSNotification *)notification {
    (void)notification;
    [self buildUI];
    [self applyTuningToSysctl];
    [self startRawCapture];
}

#pragma mark - Camera (user-space RAW ISP via Sm8475Camera user client)

- (void)applyTuningToRawClient:(LiuqinCameraClient *)client {
    const LiuqinTuning t = [self snapshotTuning];
    client.exposureCompensation = t.exposure_ev;
    client.contrast = t.contrast;
    client.saturation = t.saturation;
    client.blackLevel = t.black_level;
    client.whiteLevel = t.white_level;
    client.whiteBalanceAuto = t.wb_auto >= 0.5f;
    client.whiteBalanceBalance = t.wb_balance;
    client.whiteBalanceGreenRed = t.wb_green_red;
    client.mirror = t.flip_h >= 0.5f;
    client.rearFlip = t.rear_flip >= 0.5f;
}

- (void)startRawCapture {
    atomic_store(&_rawStop, false);
    atomic_store(&_wantedSensor, _usingFront ? kSm8475CameraFront : kSm8475CameraRear);
    dispatch_async(_captureQueue, ^{ [self captureLoop]; });
}

- (void)captureLoop {
    int currentSensor = 0;
    LiuqinCameraClient *client = nil;
    while (!atomic_load(&_rawStop)) {
        @autoreleasepool {
            const int wanted = atomic_load(&_wantedSensor);
            if (wanted != currentSensor || !client) {
                if (client) { [client close]; client = nil; }
                currentSensor = 0;
                if (atomic_load(&_rawStop)) break;
                LiuqinCameraClient *next = [LiuqinCameraClient new];
                if (![next open]) {
                    dispatch_async(dispatch_get_main_queue(), ^{ [self showStatus:@"正在等待相机接口…"]; });
                    usleep(300000);
                    continue;
                }
                if (![next start:(unsigned)wanted]) {
                    const kern_return_t err = next.lastError;
                    [next close];
                    dispatch_async(dispatch_get_main_queue(), ^{
                        [self showStatus:[NSString stringWithFormat:@"相机启动失败（0x%x）", err]];
                    });
                    usleep(400000);
                    continue;
                }
                client = next;
                currentSensor = wanted;
                atomic_store(&_previewActive, false);
                dispatch_async(dispatch_get_main_queue(), ^{
                    self->_latest = nil;
                    [self showStatus:@"正在等待画面…"];
                });
            }

            [self applyTuningToRawClient:client];
            NSBitmapImageRep *image = [client frameWithVideoCallback:^(const uint8_t *bgra, uint32_t width,
                                                                        uint32_t height, size_t stride,
                                                                        uint64_t hostTimeNs) {
                const BOOL want = atomic_load(&_wantRecording);
                if (want && !self->_recorder) {
                    self->_recorder = [LiuqinVideoRecorder new];
                    const int rotate = atomic_load_explicit(&self->_displayRotation, memory_order_relaxed);
                    if (![self->_recorder startWithRotation:rotate]) {
                        self->_recorder = nil;
                        atomic_store(&_wantRecording, false);
                        dispatch_async(dispatch_get_main_queue(), ^{ [self recordingFailed:@"录像启动失败"]; });
                    }
                } else if (!want && self->_recorder) {
                    const BOOL ok = [self->_recorder finish];
                    NSString *path = self->_recorder.path;
                    self->_recorder = nil;
                    dispatch_async(dispatch_get_main_queue(), ^{ [self recordingFinishedWithPath:path ok:ok]; });
                }
                if (self->_recorder && bgra) {
                    [self->_recorder appendBGRA:bgra width:width height:height stride:stride hostTimeNs:hostTimeNs];
                }
            }];
            if (!image) {
                if (atomic_load(&_wantedSensor) != currentSensor) continue;
                usleep(4000);
                continue;
            }
            [self publishRawPreview:image];
        }
    }
    if (client) [client close];
}

- (void)publishRawPreview:(NSBitmapImageRep *)rep {
    if (!rep) return;
    const int rotate = atomic_load_explicit(&_displayRotation, memory_order_relaxed);
    NSBitmapImageRep *finalRep = rep;
    if (rotate != 0) {
        CIImage *ci = [CIImage imageWithCGImage:rep.CGImage];
        if (ci) ci = [ci imageByApplyingOrientation:LiuqinOrientationForRotation(rotate)];
        CGImageRef cg = ci ? [_ciContext createCGImage:ci fromRect:ci.extent] : NULL;
        if (cg) {
            NSBitmapImageRep *rotated = [[NSBitmapImageRep alloc] initWithCGImage:cg];
            CGImageRelease(cg);
            if (rotated) finalRep = rotated;
        }
    }
    NSImage *image = [[NSImage alloc] initWithSize:NSMakeSize(finalRep.pixelsWide, finalRep.pixelsHigh)];
    if (!image) return;
    [image addRepresentation:finalRep];
    const BOOL first = !atomic_load(&_previewActive);
    atomic_store(&_previewActive, true);
    dispatch_async(dispatch_get_main_queue(), ^{
        self->_latest = finalRep;
        self->_previewView.image = image;
        if (first && !self->_statusHidden) [self hideStatus];
    });
}

- (void)applicationWillTerminate:(NSNotification *)notification {
    (void)notification;
    atomic_store(&_wantRecording, false);
    atomic_store(&_rawStop, true);
}
- (BOOL)applicationShouldTerminateAfterLastWindowClosed:(NSApplication *)app { (void)app; return YES; }
@end

int main(void) { @autoreleasepool {
    NSApplication *app = NSApplication.sharedApplication;
    [app setActivationPolicy:NSApplicationActivationPolicyRegular];
    app.appearance = [NSAppearance appearanceNamed:NSAppearanceNameDarkAqua];
    LiuqinCameraApp *delegate = [LiuqinCameraApp new];
    app.delegate = delegate;
    [app run];
} return 0; }
