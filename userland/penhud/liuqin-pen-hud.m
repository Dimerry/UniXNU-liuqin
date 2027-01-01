// SPDX-License-Identifier: BSD-2-Clause-Patent
// Apple Pencil-style floating pill HUD for Xiaomi Pad 6 Pro (liuqin) magnetic stylus dock.
// Polls kern.liuqin_pen_charge (ADSP PMIC GLINK XM_PROP_* Hall + reverse wireless charger + pen SOC)
// and presents a non-activating, click-through translucent capsule banner below the menu bar.
//
// CLI flags:
//   --probe        Read and print kern.liuqin_pen_charge, then exit.
//   --test [soc]   Show a live preview banner (no arg: 2-phase handshake -> 82%; 0..100: fixed SOC).

#import <AppKit/AppKit.h>
#import <Foundation/Foundation.h>
#import <QuartzCore/QuartzCore.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysctl.h>

typedef struct {
    int valid;
    int attached;
    int charging;
    int soc;      // -1 unknown / handshaking, or 1..100
    int rawSoc;
    int hall3;
    int hall4;
    int mode;
    int state;
    unsigned int seq;
    int polls;
} PenChargeState;

static int parseKeyInt(const char *buf, const char *key, int *out) {
    const char *p = strstr(buf, key);
    if (!p) return 0;
    p += strlen(key);
    char *end = NULL;
    long v = strtol(p, &end, 10);
    if (end == p) return 0;
    *out = (int)v;
    return 1;
}

static int parseKeyUint(const char *buf, const char *key, unsigned int *out) {
    const char *p = strstr(buf, key);
    if (!p) return 0;
    p += strlen(key);
    char *end = NULL;
    unsigned long v = strtoul(p, &end, 10);
    if (end == p) return 0;
    *out = (unsigned int)v;
    return 1;
}

static PenChargeState readPenChargeState(void) {
    PenChargeState s;
    memset(&s, 0, sizeof s);
    s.soc = -1;
    s.rawSoc = -1;
    s.hall3 = -1;
    s.hall4 = -1;
    s.mode = -1;
    s.state = -1;

    char buf[256];
    size_t len = sizeof(buf) - 1;
    if (sysctlbyname("kern.liuqin_pen_charge", buf, &len, NULL, 0) != 0 || len == 0) {
        return s;
    }
    buf[len] = '\0';

    int ok = 0;
    ok += parseKeyInt(buf, "attached=", &s.attached);
    ok += parseKeyInt(buf, "charging=", &s.charging);
    ok += parseKeyInt(buf, "soc=", &s.soc);
    (void)parseKeyInt(buf, "raw_soc=", &s.rawSoc);
    (void)parseKeyInt(buf, "hall3=", &s.hall3);
    (void)parseKeyInt(buf, "hall4=", &s.hall4);
    (void)parseKeyInt(buf, "mode=", &s.mode);
    (void)parseKeyInt(buf, "state=", &s.state);
    (void)parseKeyUint(buf, "seq=", &s.seq);
    (void)parseKeyInt(buf, "polls=", &s.polls);
    s.valid = (ok >= 3) ? 1 : 0;
    return s;
}

static const CGFloat kHudWidth = 286.0;
static const CGFloat kHudHeight = 56.0;
static const CGFloat kHudRadius = 28.0;

@interface LiuqinPenHudView : NSView
@property (nonatomic, assign) BOOL penAttached;
@property (nonatomic, assign) BOOL penCharging;
@property (nonatomic, assign) NSInteger penSoc; // -1 unknown, or 0..100
@end

@implementation LiuqinPenHudView

- (BOOL)isOpaque {
    return NO;
}

- (BOOL)isDarkAppearance {
    NSAppearanceName match = [self.effectiveAppearance
        bestMatchFromAppearancesWithNames:@[NSAppearanceNameAqua, NSAppearanceNameDarkAqua]];
    return [match isEqualToString:NSAppearanceNameDarkAqua];
}

- (void)drawPenIconInCenter:(NSPoint)center dark:(BOOL)dark charging:(BOOL)charging {
    CGContextRef ctx = NSGraphicsContext.currentContext.CGContext;
    if (!ctx) return;

    // Soft circular emblem behind the stylus.
    NSRect badgeRect = NSMakeRect(center.x - 17.0, center.y - 17.0, 34.0, 34.0);
    NSBezierPath *badge = [NSBezierPath bezierPathWithOvalInRect:badgeRect];
    if (charging) {
        [[NSColor colorWithSRGBRed:0.19 green:0.82 blue:0.35 alpha:(dark ? 0.22 : 0.16)] setFill];
    } else {
        [[NSColor colorWithWhite:(dark ? 1.0 : 0.0) alpha:(dark ? 0.10 : 0.06)] setFill];
    }
    [badge fill];

    if (charging) {
        NSBezierPath *ring = [NSBezierPath bezierPathWithOvalInRect:NSInsetRect(badgeRect, 0.75, 0.75)];
        ring.lineWidth = 1.0;
        [[NSColor colorWithSRGBRed:0.19 green:0.82 blue:0.35 alpha:(dark ? 0.45 : 0.35)] setStroke];
        [ring stroke];
    }

    // Tilted Xiaomi Smart Pen vector glyph.
    CGContextSaveGState(ctx);
    CGContextTranslateCTM(ctx, center.x, center.y);
    CGContextRotateCTM(ctx, (CGFloat)(-38.0 * M_PI / 180.0));

    // Pen body (matte white/pearl barrel).
    NSRect bodyRect = NSMakeRect(-9.5, -2.5, 16.5, 5.0);
    NSBezierPath *body = [NSBezierPath bezierPathWithRoundedRect:bodyRect xRadius:2.2 yRadius:2.2];
    if (dark) {
        [[NSColor colorWithWhite:0.95 alpha:0.98] setFill];
    } else {
        [[NSColor colorWithWhite:0.16 alpha:0.92] setFill];
    }
    [body fill];

    // Subtle specular highlight along upper edge of the barrel.
    NSBezierPath *highlight = [NSBezierPath bezierPathWithRoundedRect:NSMakeRect(-8.0, 0.8, 13.5, 1.0)
                                                              xRadius:0.5
                                                              yRadius:0.5];
    [[NSColor colorWithWhite:1.0 alpha:(dark ? 0.45 : 0.28)] setFill];
    [highlight fill];

    // Signature dark dual-button accent strip on the barrel.
    NSBezierPath *btnStrip = [NSBezierPath bezierPathWithRoundedRect:NSMakeRect(-1.5, -1.0, 4.8, 1.4)
                                                             xRadius:0.7
                                                             yRadius:0.7];
    if (dark) {
        [[NSColor colorWithWhite:0.30 alpha:0.85] setFill];
    } else {
        [[NSColor colorWithWhite:0.82 alpha:0.85] setFill];
    }
    [btnStrip fill];

    // Collar divider near tip.
    NSRect collarRect = NSMakeRect(6.2, -2.5, 1.0, 5.0);
    if (dark) {
        [[NSColor colorWithWhite:0.55 alpha:0.9] setFill];
    } else {
        [[NSColor colorWithWhite:0.45 alpha:0.8] setFill];
    }
    NSRectFillUsingOperation(collarRect, NSCompositingOperationSourceOver);

    // Tapered nib cone.
    NSBezierPath *nib = [NSBezierPath bezierPath];
    [nib moveToPoint:NSMakePoint(7.2, 2.3)];
    [nib lineToPoint:NSMakePoint(11.8, 0.0)];
    [nib lineToPoint:NSMakePoint(7.2, -2.3)];
    [nib closePath];
    if (dark) {
        [[NSColor colorWithWhite:0.78 alpha:0.98] setFill];
    } else {
        [[NSColor colorWithWhite:0.28 alpha:0.92] setFill];
    }
    [nib fill];

    // Graphite micro-tip.
    NSBezierPath *tip = [NSBezierPath bezierPath];
    [tip moveToPoint:NSMakePoint(10.2, 0.8)];
    [tip lineToPoint:NSMakePoint(12.2, 0.0)];
    [tip lineToPoint:NSMakePoint(10.2, -0.8)];
    [tip closePath];
    if (charging) {
        [[NSColor colorWithSRGBRed:0.19 green:0.82 blue:0.35 alpha:1.0] setFill];
    } else if (dark) {
        [[NSColor colorWithWhite:0.42 alpha:1.0] setFill];
    } else {
        [[NSColor colorWithWhite:0.08 alpha:1.0] setFill];
    }
    [tip fill];

    CGContextRestoreGState(ctx);
}

- (void)drawBoltInRect:(NSRect)rect fillColor:(NSColor *)fill outlineColor:(NSColor *)outline {
    CGFloat cx = NSMidX(rect);
    CGFloat cy = NSMidY(rect);
    CGFloat h = NSHeight(rect);
    CGFloat w = NSWidth(rect);

    NSBezierPath *bolt = [NSBezierPath bezierPath];
    [bolt moveToPoint:NSMakePoint(cx + w * 0.14, cy + h * 0.50)];
    [bolt lineToPoint:NSMakePoint(cx - w * 0.44, cy - h * 0.04)];
    [bolt lineToPoint:NSMakePoint(cx - w * 0.02, cy - h * 0.04)];
    [bolt lineToPoint:NSMakePoint(cx - w * 0.16, cy - h * 0.50)];
    [bolt lineToPoint:NSMakePoint(cx + w * 0.44, cy + h * 0.06)];
    [bolt lineToPoint:NSMakePoint(cx + w * 0.02, cy + h * 0.06)];
    [bolt closePath];

    if (outline) {
        bolt.lineWidth = 1.6;
        bolt.lineJoinStyle = NSLineJoinStyleRound;
        [outline setStroke];
        [bolt stroke];
    }
    [fill setFill];
    [bolt fill];
}

- (void)drawRect:(NSRect)dirtyRect {
    (void)dirtyRect;
    const BOOL dark = [self isDarkAppearance];
    const BOOL charging = self.penCharging;
    const BOOL attached = self.penAttached;
    const NSInteger soc = self.penSoc;
    const BOOL full = (soc >= 100);
    const NSColor *chargeGreen = [NSColor colorWithSRGBRed:0.19 green:0.82 blue:0.35 alpha:1.0];

    // Subtle glass hairline border around capsule.
    NSRect borderRect = NSInsetRect(self.bounds, 0.5, 0.5);
    NSBezierPath *border = [NSBezierPath bezierPathWithRoundedRect:borderRect
                                                           xRadius:(kHudRadius - 0.5)
                                                           yRadius:(kHudRadius - 0.5)];
    border.lineWidth = 1.0;
    [[NSColor colorWithWhite:(dark ? 1.0 : 0.0) alpha:(dark ? 0.17 : 0.09)] setStroke];
    [border stroke];

    // 1. Left: Xiaomi Smart Pen emblem.
    [self drawPenIconInCenter:NSMakePoint(30.0, kHudHeight * 0.5) dark:dark charging:charging];

    // 2. Center: Title + live status subtitle.
    NSString *title = @"Xiaomi Smart Pen";
    NSString *subtitle = nil;
    NSColor *subtitleColor = NSColor.secondaryLabelColor;
    if (charging && full) {
        subtitle = @"已充满";
        subtitleColor = (NSColor *)chargeGreen;
    } else if (charging && soc >= 0) {
        subtitle = @"正在无线充电";
        subtitleColor = (NSColor *)chargeGreen;
    } else if (charging) {
        subtitle = @"正在充电 · 读取电量…";
        subtitleColor = (NSColor *)chargeGreen;
    } else if (attached && full) {
        subtitle = @"已吸附 · 已充满";
        subtitleColor = (NSColor *)chargeGreen;
    } else if (attached && soc >= 0) {
        subtitle = @"已磁吸吸附";
    } else if (attached) {
        subtitle = @"已吸附 · 连接中…";
    } else {
        subtitle = @"未吸附";
    }

    NSDictionary *titleAttrs = @{
        NSFontAttributeName: [NSFont systemFontOfSize:13.0 weight:NSFontWeightSemibold],
        NSForegroundColorAttributeName: NSColor.labelColor,
    };
    NSDictionary *subAttrs = @{
        NSFontAttributeName: [NSFont systemFontOfSize:11.0 weight:NSFontWeightMedium],
        NSForegroundColorAttributeName: subtitleColor,
    };
    [title drawAtPoint:NSMakePoint(56.0, 29.5) withAttributes:titleAttrs];
    [subtitle drawAtPoint:NSMakePoint(56.0, 12.5) withAttributes:subAttrs];

    // 3. Right: Percentage + Apple-style battery capsule.
    NSString *pctText = (soc >= 0) ? [NSString stringWithFormat:@"%ld%%", (long)soc] : @"--%";
    NSDictionary *pctAttrs = @{
        NSFontAttributeName: [NSFont monospacedDigitSystemFontOfSize:13.5 weight:NSFontWeightSemibold],
        NSForegroundColorAttributeName: (soc >= 0) ? NSColor.labelColor : NSColor.tertiaryLabelColor,
    };
    NSSize pctSize = [pctText sizeWithAttributes:pctAttrs];
    CGFloat pctX = 233.0 - pctSize.width;
    CGFloat pctY = floor((kHudHeight - pctSize.height) * 0.5) + 0.5;
    [pctText drawAtPoint:NSMakePoint(pctX, pctY) withAttributes:pctAttrs];

    NSRect batRect = NSMakeRect(238.0, 20.5, 28.0, 15.0);
    NSBezierPath *batOutline = [NSBezierPath bezierPathWithRoundedRect:batRect xRadius:4.0 yRadius:4.0];
    batOutline.lineWidth = 1.25;
    NSColor *outlineColor = [NSColor colorWithWhite:(dark ? 1.0 : 0.0) alpha:(dark ? 0.45 : 0.35)];
    [outlineColor setStroke];
    [batOutline stroke];

    // Positive battery terminal nub.
    NSRect nubRect = NSMakeRect(NSMaxX(batRect) + 1.5, NSMidY(batRect) - 2.8, 2.0, 5.6);
    NSBezierPath *nub = [NSBezierPath bezierPathWithRoundedRect:nubRect xRadius:1.0 yRadius:1.0];
    [outlineColor setFill];
    [nub fill];

    // Inner fill bar.
    NSRect innerMax = NSInsetRect(batRect, 2.3, 2.3);
    if (soc >= 0) {
        CGFloat frac = (CGFloat)soc / 100.0;
        if (frac < 0.0) frac = 0.0;
        if (frac > 1.0) frac = 1.0;
        CGFloat fillW = innerMax.size.width * frac;
        if (soc > 0 && fillW < 2.5) fillW = 2.5;
        if (fillW > 0.0) {
            NSRect fillRect = NSMakeRect(innerMax.origin.x, innerMax.origin.y, fillW, innerMax.size.height);
            NSBezierPath *fillPath = [NSBezierPath bezierPathWithRoundedRect:fillRect xRadius:2.0 yRadius:2.0];
            NSColor *fillColor = (NSColor *)chargeGreen;
            if (!charging) {
                if (soc <= 10) {
                    fillColor = NSColor.systemRedColor;
                } else if (soc <= 20) {
                    fillColor = NSColor.systemOrangeColor;
                }
            }
            [fillColor setFill];
            [fillPath fill];
        }
        if (charging) {
            NSColor *halo = [NSColor colorWithWhite:(dark ? 0.0 : 0.0) alpha:(dark ? 0.45 : 0.25)];
            [self drawBoltInRect:NSMakeRect(NSMidX(batRect) - 4.5, NSMidY(batRect) - 6.0, 9.0, 12.0)
                       fillColor:NSColor.whiteColor
                    outlineColor:halo];
        }
    } else if (charging || attached) {
        // Handshaking SOC: soft emerald tint + green charging bolt.
        NSBezierPath *tintPath = [NSBezierPath bezierPathWithRoundedRect:innerMax xRadius:2.0 yRadius:2.0];
        [[NSColor colorWithSRGBRed:0.19 green:0.82 blue:0.35 alpha:(dark ? 0.22 : 0.16)] setFill];
        [tintPath fill];
        [self drawBoltInRect:NSMakeRect(NSMidX(batRect) - 4.2, NSMidY(batRect) - 5.5, 8.4, 11.0)
                   fillColor:(NSColor *)chargeGreen
                outlineColor:nil];
    }
}

@end

@interface LiuqinPenHudController : NSObject <NSApplicationDelegate>
@property (nonatomic, strong) NSPanel *panel;
@property (nonatomic, strong) LiuqinPenHudView *hudView;
@property (nonatomic, assign) BOOL visible;
@property (nonatomic, assign) uint64_t animGen;
@property (nonatomic, strong) dispatch_source_t pollTimer;
@property (nonatomic, strong) dispatch_source_t dismissTimer;
@property (nonatomic, strong) dispatch_source_t sigusr1Source;
@property (nonatomic, assign) BOOL hasBaseline;
@property (nonatomic, assign) BOOL notifiedFullThisAttach;
@property (nonatomic, assign) PenChargeState lastState;
@property (nonatomic, assign) BOOL testMode;
@property (nonatomic, assign) NSInteger testSoc; // -2 => 2-phase demo, -1..100 => fixed
@end

@implementation LiuqinPenHudController

- (NSRect)targetFrameWithYOffset:(CGFloat)yOffset {
    NSScreen *screen = NSScreen.mainScreen ?: NSScreen.screens.firstObject;
    NSRect vis = screen ? screen.visibleFrame : NSMakeRect(0, 0, 1440, 900);
    CGFloat x = round(NSMinX(vis) + (NSWidth(vis) - kHudWidth) * 0.5);
    CGFloat y = round(NSMaxY(vis) - 16.0 - kHudHeight + yOffset);
    return NSMakeRect(x, y, kHudWidth, kHudHeight);
}

- (void)ensurePanel {
    if (self.panel) return;

    NSRect startFrame = [self targetFrameWithYOffset:18.0];
    NSPanel *p = [[NSPanel alloc]
        initWithContentRect:startFrame
                  styleMask:(NSWindowStyleMaskBorderless | NSWindowStyleMaskNonactivatingPanel)
                    backing:NSBackingStoreBuffered
                      defer:NO];
    p.opaque = NO;
    p.backgroundColor = NSColor.clearColor;
    p.hasShadow = YES;
    p.level = NSStatusWindowLevel + 2;
    p.collectionBehavior = (NSWindowCollectionBehaviorCanJoinAllSpaces |
                            NSWindowCollectionBehaviorFullScreenAuxiliary |
                            NSWindowCollectionBehaviorStationary |
                            NSWindowCollectionBehaviorIgnoresCycle);
    p.ignoresMouseEvents = YES;
    p.hidesOnDeactivate = NO;
    p.releasedWhenClosed = NO;
    p.alphaValue = 0.0;

    NSVisualEffectView *fx = [[NSVisualEffectView alloc] initWithFrame:NSMakeRect(0, 0, kHudWidth, kHudHeight)];
    fx.material = NSVisualEffectMaterialPopover;
    fx.blendingMode = NSVisualEffectBlendingModeBehindWindow;
    fx.state = NSVisualEffectStateActive;
    fx.wantsLayer = YES;
    fx.layer.cornerRadius = kHudRadius;
    fx.layer.masksToBounds = YES;

    LiuqinPenHudView *view = [[LiuqinPenHudView alloc] initWithFrame:fx.bounds];
    view.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
    [fx addSubview:view];

    p.contentView = fx;
    self.panel = p;
    self.hudView = view;
}

- (void)cancelDismissTimer {
    if (self.dismissTimer) {
        dispatch_source_cancel(self.dismissTimer);
        self.dismissTimer = nil;
    }
}

- (void)scheduleDismissAfter:(double)seconds quitAfter:(BOOL)quitAfter {
    [self cancelDismissTimer];
    dispatch_source_t t = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, dispatch_get_main_queue());
    uint64_t delayNs = (uint64_t)(seconds * (double)NSEC_PER_SEC);
    dispatch_source_set_timer(t, dispatch_time(DISPATCH_TIME_NOW, (int64_t)delayNs), DISPATCH_TIME_FOREVER, 50 * NSEC_PER_MSEC);
    __weak typeof(self) weakSelf = self;
    dispatch_source_set_event_handler(t, ^{
        __strong typeof(self) strongSelf = weakSelf;
        if (!strongSelf) return;
        [strongSelf cancelDismissTimer];
        [strongSelf hideHudAndQuit:quitAfter];
    });
    self.dismissTimer = t;
    dispatch_resume(t);
}

- (void)showHudAttached:(BOOL)attached charging:(BOOL)charging soc:(NSInteger)soc
               duration:(double)duration quitAfter:(BOOL)quitAfter {
    [self ensurePanel];
    self.hudView.penAttached = attached;
    self.hudView.penCharging = charging;
    self.hudView.penSoc = soc;
    [self.hudView setNeedsDisplay:YES];

    NSRect finalFrame = [self targetFrameWithYOffset:0.0];
    self.animGen++;

    if (!self.visible) {
        self.visible = YES;
        [self.panel setFrame:[self targetFrameWithYOffset:18.0] display:NO];
        self.panel.alphaValue = 0.0;
        [self.panel orderFrontRegardless];
        [self.panel invalidateShadow];

        [NSAnimationContext runAnimationGroup:^(NSAnimationContext *ctx) {
            ctx.duration = 0.30;
            ctx.timingFunction = [CAMediaTimingFunction functionWithControlPoints:0.22f :1.0f :0.36f :1.0f];
            [self.panel.animator setFrame:finalFrame display:YES];
            [self.panel.animator setAlphaValue:1.0];
        } completionHandler:^{
            [self.panel invalidateShadow];
        }];
    } else {
        // Already visible: keep centered on active screen (handles live rotation too).
        if (!NSEqualRects(self.panel.frame, finalFrame)) {
            [self.panel setFrame:finalFrame display:YES];
        }
        [self.panel orderFrontRegardless];
        [self.panel invalidateShadow];
    }

    [self scheduleDismissAfter:duration quitAfter:quitAfter];
}

- (void)hideHudAndQuit:(BOOL)quitAfter {
    [self cancelDismissTimer];
    if (!self.visible || !self.panel) {
        if (quitAfter) [NSApp terminate:nil];
        return;
    }
    self.visible = NO;
    uint64_t gen = ++self.animGen;
    NSRect endFrame = [self targetFrameWithYOffset:14.0];

    [NSAnimationContext runAnimationGroup:^(NSAnimationContext *ctx) {
        ctx.duration = 0.26;
        ctx.timingFunction = [CAMediaTimingFunction functionWithName:kCAMediaTimingFunctionEaseIn];
        [self.panel.animator setFrame:endFrame display:YES];
        [self.panel.animator setAlphaValue:0.0];
    } completionHandler:^{
        if (self.animGen == gen) {
            [self.panel orderOut:nil];
        }
        if (quitAfter) {
            [NSApp terminate:nil];
        }
    }];
}

- (void)pollOnce {
    PenChargeState cur = readPenChargeState();
    if (!cur.valid) return;

    if (!self.hasBaseline) {
        self.hasBaseline = YES;
        self.lastState = cur;
        self.notifiedFullThisAttach = (cur.attached && cur.soc >= 100);
        return;
    }

    const PenChargeState prev = self.lastState;
    self.lastState = cur;

    const BOOL becameAttached = (!prev.attached && cur.attached);
    const BOOL becameDetached = (prev.attached && !cur.attached);
    const BOOL socArrived = (cur.attached && prev.soc < 0 && cur.soc >= 0);
    const BOOL socChanged = (cur.attached && cur.soc >= 0 && cur.soc != prev.soc);
    const BOOL becameFull = (cur.attached && !self.notifiedFullThisAttach && cur.soc >= 100);

    if (becameAttached) {
        self.notifiedFullThisAttach = (cur.soc >= 100);
        [self showHudAttached:(cur.attached != 0)
                     charging:(cur.charging != 0)
                          soc:cur.soc
                     duration:(cur.soc >= 0 ? 3.5 : 5.0)
                    quitAfter:NO];
    } else if (becameDetached) {
        self.notifiedFullThisAttach = NO;
        if (self.visible) {
            [self hideHudAndQuit:NO];
        }
    } else if (socArrived) {
        if (cur.soc >= 100) self.notifiedFullThisAttach = YES;
        // SOC handshake finished right after snapping pen on: update in-place (or reveal if timed out).
        [self showHudAttached:(cur.attached != 0)
                     charging:(cur.charging != 0)
                          soc:cur.soc
                     duration:3.4
                    quitAfter:NO];
    } else if (becameFull) {
        self.notifiedFullThisAttach = YES;
        [self showHudAttached:(cur.attached != 0)
                     charging:(cur.charging != 0)
                          soc:cur.soc
                     duration:3.5
                    quitAfter:NO];
    } else if (self.visible && (socChanged || cur.charging != prev.charging)) {
        [self showHudAttached:(cur.attached != 0)
                     charging:(cur.charging != 0)
                          soc:cur.soc
                     duration:3.2
                    quitAfter:NO];
    }
}

- (void)screenParametersChanged:(NSNotification *)note {
    (void)note;
    if (self.visible && self.panel) {
        [self.panel setFrame:[self targetFrameWithYOffset:0.0] display:YES];
        [self.panel invalidateShadow];
    }
}

- (void)applicationDidFinishLaunching:(NSNotification *)note {
    (void)note;
    [[NSNotificationCenter defaultCenter] addObserver:self selector:@selector(screenParametersChanged:)
                                                 name:NSApplicationDidChangeScreenParametersNotification object:nil];

    if (self.testMode) {
        if (self.testSoc == -2) {
            // 2-phase realistic demo: handshake -> 82% charging.
            [self showHudAttached:YES charging:YES soc:-1 duration:6.0 quitAfter:NO];
            dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(1200 * NSEC_PER_MSEC)),
                           dispatch_get_main_queue(), ^{
                               [self showHudAttached:YES charging:YES soc:82 duration:3.5 quitAfter:YES];
                           });
        } else {
            BOOL charging = (self.testSoc < 0 || self.testSoc < 100);
            [self showHudAttached:YES charging:charging soc:self.testSoc duration:3.5 quitAfter:YES];
        }
        return;
    }

    // Read initial baseline silently so boot with pen already attached does not spam.
    [self pollOnce];

    // Poll kern.liuqin_pen_charge every 400 ms on main queue (single sysctl, ~0% CPU).
    dispatch_source_t timer = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, dispatch_get_main_queue());
    dispatch_source_set_timer(timer,
                              dispatch_time(DISPATCH_TIME_NOW, 400 * NSEC_PER_MSEC),
                              400 * NSEC_PER_MSEC,
                              80 * NSEC_PER_MSEC);
    __weak typeof(self) weakSelf = self;
    dispatch_source_set_event_handler(timer, ^{
        __strong typeof(self) strongSelf = weakSelf;
        [strongSelf pollOnce];
    });
    self.pollTimer = timer;
    dispatch_resume(timer);

    // SIGUSR1 re-displays current pen charge status on demand.
    signal(SIGUSR1, SIG_IGN);
    dispatch_source_t sig = dispatch_source_create(DISPATCH_SOURCE_TYPE_SIGNAL, SIGUSR1, 0, dispatch_get_main_queue());
    dispatch_source_set_event_handler(sig, ^{
        __strong typeof(self) strongSelf = weakSelf;
        if (!strongSelf) return;
        PenChargeState cur = readPenChargeState();
        if (cur.valid) {
            [strongSelf showHudAttached:(cur.attached != 0)
                               charging:(cur.charging != 0)
                                    soc:cur.soc
                               duration:3.5
                              quitAfter:NO];
        }
    });
    self.sigusr1Source = sig;
    dispatch_resume(sig);
}

@end

int main(int argc, const char *argv[]) {
    @autoreleasepool {
        BOOL testMode = NO;
        NSInteger testSoc = -2;

        for (int i = 1; i < argc; ++i) {
            if (strcmp(argv[i], "--probe") == 0) {
                PenChargeState s = readPenChargeState();
                if (!s.valid) {
                    fprintf(stderr, "liuqin-pen-hud: kern.liuqin_pen_charge unavailable\n");
                    return 1;
                }
                printf("attached=%d charging=%d soc=%d raw_soc=%d hall3=%d hall4=%d mode=%d state=%d seq=%u polls=%d\n",
                       s.attached, s.charging, s.soc, s.rawSoc, s.hall3, s.hall4, s.mode, s.state, s.seq, s.polls);
                return 0;
            }
            if (strcmp(argv[i], "--test") == 0) {
                testMode = YES;
                if (i + 1 < argc) {
                    char *end = NULL;
                    long v = strtol(argv[i + 1], &end, 10);
                    if (end != argv[i + 1] && *end == '\0' && v >= -1 && v <= 100) {
                        testSoc = (NSInteger)v;
                        i++;
                    }
                }
            }
        }

        NSApplication *app = [NSApplication sharedApplication];
        [app setActivationPolicy:NSApplicationActivationPolicyAccessory];
        LiuqinPenHudController *delegate = [[LiuqinPenHudController alloc] init];
        delegate.testMode = testMode;
        delegate.testSoc = testSoc;
        app.delegate = delegate;
        [app run];
    }
    return 0;
}
