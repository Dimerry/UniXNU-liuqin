// SPDX-License-Identifier: BSD-2-Clause-Patent
#import "LiuqinCameraClient.h"
#import "LiuqinTuningStore.h"
#import <AVFoundation/AVFoundation.h>
#import <Accelerate/Accelerate.h>
#import <CoreMedia/CoreMedia.h>
#import <CoreVideo/CoreVideo.h>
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

// Contrast-autofocus metric: luma gradient energy in a focus window around the selected point
// (default center), normalized by mean luma so exposure changes do not dominate the focus peak.
// BGRA byte order (B,G,R,A).
static double liuqinSharpnessBgra(const uint8_t *bgra, uint32_t w, uint32_t h, size_t stride,
                                  double focusX, double focusY, double *meanOut) {
    const int rad = 2;
    if (!bgra || w < 64 || h < 64) { if (meanOut) *meanOut = 0.0; return 0.0; }
    if (!(focusX >= 0.0 && focusX <= 1.0)) focusX = 0.5;
    if (!(focusY >= 0.0 && focusY <= 1.0)) focusY = 0.5;
    const double roiW = (double)w * 0.34, roiH = (double)h * 0.34;
    int x0 = (int)lround(focusX * (double)w - roiW * 0.5);
    int x1 = (int)lround(focusX * (double)w + roiW * 0.5);
    int y0 = (int)lround(focusY * (double)h - roiH * 0.5);
    int y1 = (int)lround(focusY * (double)h + roiH * 0.5);
    if (x0 < rad) x0 = rad;
    if (y0 < rad) y0 = rad;
    if (x1 > (int)w - rad) x1 = (int)w - rad;
    if (y1 > (int)h - rad) y1 = (int)h - rad;
    if (x1 - x0 < 16 || y1 - y0 < 16) { if (meanOut) *meanOut = 0.0; return 0.0; }
    const uint32_t step = 2u;
    const int32_t radBytes = (int32_t)(rad * 4u);
    uint64_t grad = 0, luma = 0, n = 0;
    for (int y = y0; y < y1; y += (int)step) {
        const uint8_t *row = bgra + (size_t)y * stride;
        for (int x = x0; x < x1; x += (int)step) {
            const uint8_t *p = row + (size_t)x * 4u;
            const int32_t l = (54 * p[2] + 183 * p[1] + 19 * p[0] + 128) >> 8;
            const int32_t lx = (54 * p[2 + radBytes] + 183 * p[1 + radBytes] + 19 * p[0 + radBytes] + 128) >> 8;
            const int32_t lm = (54 * p[2 - radBytes] + 183 * p[1 - radBytes] + 19 * p[0 - radBytes] + 128) >> 8;
            const uint8_t *pu = p + (size_t)rad * stride;
            const uint8_t *pd = p - (size_t)rad * stride;
            const int32_t lyu = (54 * pu[2] + 183 * pu[1] + 19 * pu[0] + 128) >> 8;
            const int32_t lyd = (54 * pd[2] + 183 * pd[1] + 19 * pd[0] + 128) >> 8;
            grad += (uint64_t)(abs(lx - lm) + abs(lyu - lyd));
            luma += (uint64_t)l;
            ++n;
        }
    }
    if (!n) { if (meanOut) *meanOut = 0.0; return 0.0; }
    const double mean = (double)luma / (double)n;
    if (meanOut) *meanOut = mean;
    return (double)grad * 256.0 / ((double)luma + 1.0);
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
    } else if (_iconKind == LiuqinIconFlip) {
        // Horizontal mirror/flip: two mirrored wedges across a dashed vertical axis, one filled
        // and one outlined, the familiar photo-editor mirror symbol.
        CGContextRef cg = NSGraphicsContext.currentContext.CGContext;
        CGContextSaveGState(cg);
        NSColor *ink = self.active ? LiuqinColor(77, 194, 224, 1.0) : LiuqinColor(214, 224, 236, self.pressed ? 0.65 : 0.90);
        CGContextSetLineCap(cg, kCGLineCapRound);
        CGContextSetLineJoin(cg, kCGLineJoinRound);
        // Dashed vertical mirror line.
        CGContextSetStrokeColorWithColor(cg, [ink colorWithAlphaComponent:0.55].CGColor);
        CGContextSetLineWidth(cg, 1.4);
        const CGFloat dash[2] = {3.0, 2.6};
        CGContextSetLineDash(cg, 0.0, dash, 2);
        CGContextMoveToPoint(cg, 20.0, 9.5);
        CGContextAddLineToPoint(cg, 20.0, 30.5);
        CGContextStrokePath(cg);
        CGContextSetLineDash(cg, 0.0, NULL, 0);
        // Left, outlined half.
        CGContextSetStrokeColorWithColor(cg, ink.CGColor);
        CGContextSetLineWidth(cg, 1.8);
        CGContextMoveToPoint(cg, 17.2, 13.4);
        CGContextAddLineToPoint(cg, 10.6, 20.0);
        CGContextAddLineToPoint(cg, 17.2, 26.6);
        CGContextAddLineToPoint(cg, 17.2, 13.4);
        CGContextStrokePath(cg);
        // Right, filled half.
        CGContextSetFillColorWithColor(cg, ink.CGColor);
        CGContextMoveToPoint(cg, 22.8, 13.4);
        CGContextAddLineToPoint(cg, 29.4, 20.0);
        CGContextAddLineToPoint(cg, 22.8, 26.6);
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

@interface LiuqinCameraApp : NSObject <NSApplicationDelegate, NSWindowDelegate>
@property(atomic, strong) LiuqinCameraClient *client;
@end

@implementation LiuqinCameraApp {
    NSWindow *_window;
    NSImageView *_previewView;
    NSTextField *_statusLabel;
    LiuqinTimerOverlay *_timerOverlay;
    LiuqinToastView *_toast;
    LiuqinFocusReticle *_reticle;
    NSTimer *_reticleTimer;
    NSLock *_focusLock;
    double _focusX, _focusY;   // normalized focus point, y from top
    BOOL _focusRequested;
    LiuqinSidebarView *_sidebar;
    NSTextField *_rowLabels[7];
    LiuqinSlider *_sliders[5];
    NSTextField *_valueLabels[5];
    LiuqinSlider *_wbSlider, *_rgSlider;
    LiuqinTextButton *_wbAutoButton;
    NSTextField *_wbValueLabel, *_rgValueLabel;
    LiuqinShutterView *_shutter;
    LiuqinRecordDot *_recordDot;
    LiuqinIconButton *_flipButton;
    LiuqinIconButton *_resetButton;
    LiuqinIconButton *_saveButton;
    double _values[5];
    BOOL _wbAuto;
    double _wbBalance;    // -1..1
    double _wbGreenRed;   // -1..1
    BOOL _mirror;
    NSLock *_tuningLock;
    NSBitmapImageRep *_latest;
    dispatch_queue_t _queue;
    atomic_uint _generation;
    atomic_bool _wantRecording;
    BOOL _previewActive;
    // Contrast-detect autofocus (GT9764, positions 0..1023) driven from the capture thread.
    BOOL _afDisabled;
    int _afPhase;         // 0 idle, 1 coarse scan, 2 refine scan
    int _afIndex, _afCount;
    int _afPositions[24];
    int _afWait, _afTake, _afTaken;
    double _afSum, _afBest, _afBestScore, _afBestPos;
    int _afCooldown;
    double _frameScore, _frameMean, _afLastMean;
    int _afFramesSeen;
}

- (instancetype)init {
    self = [super init];
    if (self) {
        _tuningLock = [NSLock new];
        _focusLock = [NSLock new];
        _focusX = 0.5;
        _focusY = 0.5;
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
        _wbAuto = t.wb_auto >= 0.5f;
        _wbBalance = t.wb_balance;
        _wbGreenRed = t.wb_green_red;
        _mirror = t.flip_h >= 0.5f;
        _afCooldown = 6;
        _afBestScore = -1.0;
        _frameScore = _frameMean = _afLastMean = 0.0;
    }
    return self;
}

- (LiuqinIspTuning)tuningLocked {
    LiuqinIspTuning t = {
        (float)_values[0], (float)_values[1], (float)_values[2], (float)_values[4], (float)_values[3],
        _wbAuto ? 1.0f : 0.0f, (float)_wbBalance, (float)_wbGreenRed, _mirror ? 1.0f : 0.0f,
    };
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
    client.whiteBalanceAuto = t.wb_auto >= 0.5f;
    client.whiteBalanceBalance = t.wb_balance;
    client.whiteBalanceGreenRed = t.wb_green_red;
    client.mirror = t.flip_h >= 0.5f;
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
    _flipButton.active = _mirror;
    [self refreshValueLabels];
}
- (void)pushTuningToClient {
    [_tuningLock lock];
    LiuqinIspTuning snap = [self tuningLocked];
    LiuqinCameraClient *client = self.client;
    [_tuningLock unlock];
    [self applyTuning:snap toClient:client];
}
- (void)setValuesFromTuning:(LiuqinIspTuning)t applyToClient:(BOOL)apply {
    _values[0] = t.exposure_ev;
    _values[1] = t.contrast;
    _values[2] = t.saturation;
    _values[3] = t.white_level;
    _values[4] = t.black_level;
    _wbAuto = t.wb_auto >= 0.5f;
    _wbBalance = t.wb_balance;
    _wbGreenRed = t.wb_green_red;
    _mirror = t.flip_h >= 0.5f;
    const double ranges[5][2] = {{-2.0, 2.0}, {0.25, 3.0}, {0.0, 3.0}, {16.0, 255.0}, {0.0, 128.0}};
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
    if (apply) [self pushTuningToClient];
}
- (void)sliderChanged:(LiuqinSlider *)sender {
    if (sender == _wbSlider) {
        // Clicking the grey automatic bar switches white balance to manual at that position.
        _wbAuto = NO;
        _wbBalance = sender.doubleValue / 100.0;
        if (_wbBalance < -1.0) _wbBalance = -1.0;
        if (_wbBalance > 1.0) _wbBalance = 1.0;
        [self refreshNewControlState];
        [self pushTuningToClient];
        return;
    }
    if (sender == _rgSlider) {
        _wbGreenRed = sender.doubleValue / 100.0;
        if (_wbGreenRed < -1.0) _wbGreenRed = -1.0;
        if (_wbGreenRed > 1.0) _wbGreenRed = 1.0;
        [self refreshValueLabels];
        [self pushTuningToClient];
        return;
    }
    NSInteger idx = -1;
    for (int i = 0; i < 5; ++i) if (_sliders[i] == sender) { idx = i; break; }
    if (idx < 0) return;
    _values[idx] = sender.doubleValue;
    [self refreshValueLabels];
    [self pushTuningToClient];
}
- (void)whiteBalanceAutoTapped:(id)sender {
    (void)sender;
    _wbAuto = YES;
    _wbBalance = 0.0;
    [self refreshNewControlState];
    [self pushTuningToClient];
}
- (void)toggleMirror:(id)sender {
    (void)sender;
    _mirror = !_mirror;
    _flipButton.active = _mirror;
    [self pushTuningToClient];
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

- (void)layoutUI {
    if (!_window || !_previewView || !_sidebar) return;
    const NSRect bounds = _window.contentView.bounds;
    const CGFloat w = bounds.size.width, h = bounds.size.height;
    if (w < 1.0 || h < 1.0) return;

    // Keep the left preview at 4:3 while preserving a usable (~307 px) sidebar. In fullscreen,
    // where the 3:2 panel leaves only ~160 px for a full-height 4:3 preview, the preview is
    // pillarboxed vertically and the sidebar keeps its controls usable.
    const CGFloat minSidebar = 307.0;
    CGFloat sidebarW = w - h * 4.0 / 3.0;
    if (sidebarW < minSidebar) sidebarW = minSidebar;
    if (sidebarW > w - 240.0) sidebarW = MAX(180.0, w * 0.24);
    const CGFloat regionW = MAX(1.0, w - sidebarW);
    const CGFloat previewW = MIN(regionW, h * 4.0 / 3.0);
    const CGFloat previewH = previewW * 3.0 / 4.0;
    const CGFloat previewY = (h - previewH) / 2.0;

    _previewView.frame = NSMakeRect(0, previewY, previewW, previewH);
    _timerOverlay.frame = NSMakeRect((previewW - 148.0) / 2.0, previewY + previewH - 52.0, 148, 34);
    _statusLabel.frame = NSMakeRect((previewW - 320.0) / 2.0, previewY + (previewH - 36.0) / 2.0, 320, 36);

    _sidebar.frame = NSMakeRect(regionW, 0, sidebarW, h);
    const CGFloat sw = sidebarW, sh = h;
    const CGFloat margin = 14.0, sliderX = 76.0, valueW = 50.0;
    const CGFloat theValueX = sw - margin - valueW;
    const CGFloat rowY0 = sh - 70.0;
    const CGFloat rowStep = 54.0;

    // Row 0: white balance. The slider and the automatic button share the widened row.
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

    // Row 1: green-red tint trim.
    {
        const CGFloat rowY = rowY0 - rowStep;
        _rowLabels[1].frame = NSMakeRect(margin, rowY, 58, 20);
        _rgSlider.frame = NSMakeRect(sliderX, rowY - 2.0, MAX(50.0, theValueX - 8.0 - sliderX), 24);
        _rgValueLabel.frame = NSMakeRect(theValueX, rowY, valueW, 20);
    }

    // Rows 2..6: exposure, contrast, saturation, white level, black level.
    for (int i = 0; i < 5; ++i) {
        const CGFloat rowY = rowY0 - (i + 2) * rowStep;
        _rowLabels[i + 2].frame = NSMakeRect(margin, rowY, 58, 20);
        _sliders[i].frame = NSMakeRect(sliderX, rowY - 2.0, MAX(50.0, theValueX - 8.0 - sliderX), 24);
        _valueLabels[i].frame = NSMakeRect(theValueX, rowY, valueW, 20);
    }

    // Bottom transport and buttons, centered/anchored to the current sidebar width.
    const CGFloat cx = sw / 2.0;
    _flipButton.frame = NSMakeRect(cx - 96.0, 114, 40, 40);
    _shutter.frame = NSMakeRect(cx - 38.0, 96, 76, 76);
    _recordDot.frame = NSMakeRect(cx + 36.0, 138, 36, 36);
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
    _focusRequested = YES;
    [_focusLock unlock];
    _reticle.hidden = NO;
    [self positionReticle];
    [_reticleTimer invalidate];
    _reticleTimer = [NSTimer scheduledTimerWithTimeInterval:2.6 target:self selector:@selector(hideReticle:) userInfo:nil repeats:NO];
}

- (void)windowDidResize:(NSNotification *)notification { (void)notification; [self layoutUI]; }
- (void)windowDidEnterFullScreen:(NSNotification *)notification { (void)notification; [self layoutUI]; }
- (void)windowDidExitFullScreen:(NSNotification *)notification { (void)notification; [self layoutUI]; }

- (void)buildUI {
    const CGFloat kContentW = 1287.0, kContentH = 735.0;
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
    _window.contentMinSize = NSMakeSize(1024, 640);
    _window.delegate = self;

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

    // Row 0: white balance (automatic by default; the grey bar can still be clicked for manual).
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

    // Row 1: green-red tint trim.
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
    const double maxVals[5] = {2.0, 3.0, 3.0, 255.0, 128.0};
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

    _flipButton = [[LiuqinIconButton alloc] initWithFrame:NSMakeRect(58, 114, 40, 40) kind:LiuqinIconFlip];
    _flipButton.target = self;
    _flipButton.action = @selector(toggleMirror:);
    _flipButton.active = _mirror;
    _flipButton.toolTip = @"左右翻转（保存后写入公共 ISP）";
    [_sidebar addSubview:_flipButton];

    _shutter = [[LiuqinShutterView alloc] initWithFrame:NSMakeRect(116, 96, 76, 76)];
    _shutter.target = self;
    _shutter.action = @selector(takePhoto:);
    _shutter.toolTip = @"拍照";
    [_sidebar addSubview:_shutter];

    _recordDot = [[LiuqinRecordDot alloc] initWithFrame:NSMakeRect(190, 138, 36, 36)];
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

    [self layoutUI];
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

- (void)afStartScanWithClient:(LiuqinCameraClient *)client {
    if (_afDisabled || !client) return;
    // 17 coarse positions, then a 5-point refinement around the peak: smaller visible steps and
    // one skipped frame settle per move (2 frames/position instead of 5).
    const int coarseCount = 17;
    for (int i = 0; i < coarseCount; ++i)
        _afPositions[i] = (int)lround((double)i * (double)1023 / (double)(coarseCount - 1));
    _afCount = coarseCount;
    _afIndex = 0;
    _afPhase = 1;
    _afBest = -1.0;
    _afBestScore = -1.0;
    _afBestPos = 0;
    _afSum = 0.0;
    _afTaken = 0;
    _afWait = 1;
    _afTake = 1;
    if (![client setLensPosition:(uint32_t)_afPositions[0]]) {
        _afDisabled = YES;
        _afPhase = 0;
        return;
    }
}

- (void)afAdvanceWithClient:(LiuqinCameraClient *)client {
    if (_afPhase == 1) {
        // Refine around the best coarse position with 32-code steps.
        const int center = (int)_afBestPos;
        int fine[5] = {center - 64, center - 32, center, center + 32, center + 64};
        int count = 0;
        for (int i = 0; i < 5; ++i) {
            int p = fine[i];
            if (p < 0) p = 0;
            if (p > (int)1023) p = (int)1023;
            if (count == 0 || _afPositions[count - 1] != p) _afPositions[count++] = p;
        }
        _afCount = count;
        _afIndex = 0;
        _afPhase = 2;
        _afBest = -1.0;
        _afBestPos = 0;
        _afSum = 0.0;
        _afTaken = 0;
        _afWait = 1;
        _afTake = 1;
        (void)[client setLensPosition:(uint32_t)_afPositions[0]];
        return;
    }
    if (_afPhase == 2) {
        (void)[client setLensPosition:(uint32_t)_afBestPos];
        _afPhase = 0;
        _afBestScore = _afBest;
        _afCooldown = 90;
        return;
    }
    _afPhase = 0;
}

- (void)afStepWithClient:(LiuqinCameraClient *)client score:(double)score mean:(double)mean {
    if (_afDisabled || !client || !_previewActive) return;
    BOOL tapRequested = NO;
    [_focusLock lock];
    if (_focusRequested) { _focusRequested = NO; tapRequested = YES; }
    [_focusLock unlock];
    if (tapRequested) {
        _afPhase = 0;
        _afCooldown = 0;
        [self afStartScanWithClient:client];
        return;
    }
    if (_afPhase == 0) {
        if (_afCooldown > 0) { --_afCooldown; _afLastMean = mean; return; }
        const BOOL sceneChanged = (_afBestScore <= 0.0) || (score < _afBestScore * 0.68) ||
                                  (fabs(mean - _afLastMean) > 28.0);
        _afLastMean = mean;
        if (sceneChanged) [self afStartScanWithClient:client];
        return;
    }
    if (_afWait > 0) { --_afWait; return; }
    _afSum += score;
    if (++_afTaken < _afTake) return;
    const double avg = _afSum / (double)_afTake;
    if (avg > _afBest) { _afBest = avg; _afBestPos = _afPositions[_afIndex]; }
    _afSum = 0.0;
    _afTaken = 0;
    if (++_afIndex >= _afCount) {
        [self afAdvanceWithClient:client];
        return;
    }
    if (![client setLensPosition:(uint32_t)_afPositions[_afIndex]]) {
        _afDisabled = YES;
        _afPhase = 0;
        return;
    }
    _afWait = 1;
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
        _afDisabled = NO;
        _afPhase = 0;
        _afCooldown = 6;
        _afBestScore = -1.0;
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
                double mean = 0.0;
                [_focusLock lock];
                const double fx = _focusX, fy = _focusY;
                [_focusLock unlock];
                _frameScore = liuqinSharpnessBgra(bgra, w, h, stride, fx, fy, &mean);
                _frameMean = mean;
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
            [self afStepWithClient:client score:_frameScore mean:_frameMean];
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
