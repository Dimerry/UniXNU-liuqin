// SPDX-License-Identifier: BSD-2-Clause-Patent
// From yzddmr6/onepluspad-2pro-macos userland/osk (0.16.0, 99d7077).
// The on-screen keyboard after the login. The system runs it as an input method of the palette kind, which works beside the user's own
// input method and hears whenever the focus enters or leaves a client: it rises where text can go, and types as a HID keyboard.
// On the lock screen, while unixnu-osk has it there, no input method hears of a focus: a touch or the button in the corner raises it.
// Whether there is a real keyboard, and the login window, are that one's business too. How large it is: touch_size() in TouchKeys.h.
#import <AppKit/AppKit.h>
#import <Carbon/Carbon.h>
#import <InputMethodKit/InputMethodKit.h>
#import <IOKit/hid/IOHIDKeys.h>
#import <IOKit/hidsystem/IOHIDUserDevice.h>
#import <QuartzCore/QuartzCore.h>
#include <dlfcn.h>
#include <mach/mach_time.h>
#include <notify.h>
#include <sys/sysctl.h>
#include "OskPolicy.h"
#include "TouchKeys.h"

// From one field to the next the focus leaves and enters, up to 0.26 s apart on this tablet: the keyboard waits that long to lower.
static const NSTimeInterval kNextField = 0.3;
// The system ignores a caps lock shorter than 75 ms (IOHIDFamily IOHIDKeyboardFilter.mm, kCapsLockDelayMS).
static const NSTimeInterval kCapsLockHold = 0.1;
// The lock screen has the password's field 78 to 106 points above the bottom of the screen, the user's name up to 138 and the picture
// from 146 on (LoginUIKit 26.5): the keyboard stands on the name.
static const CGFloat kLockBottom = 144, kLockButton = 56, kLockMargin = 24;

@interface NSEvent (UnixNUTouchKeyboard)
// Tells when a finger comes down in another process.
+ (id)addBackgroundTouchMonitorWithHandler:(void (^)(void))handler;
@end

// Of AccessibilityVisuals. The system's own keyboard is on the lock screen by the same means (Assistive Control 27.3).
@interface NSObject (UnixNUWindowSpace)
+ (id)sharedSpaceAtVoiceOverLevel;
- (NSUInteger)level;  // as the window server has it
- (void)addWindow:(NSWindow *)window;
- (void)show;
@end

static NSPanel *newPanel(NSWindowCollectionBehavior where) {
    NSPanel *panel = [[NSPanel alloc] initWithContentRect:NSZeroRect
                                                styleMask:NSWindowStyleMaskBorderless | NSWindowStyleMaskNonactivatingPanel
                                                  backing:NSBackingStoreBuffered defer:NO];
    panel.level = kCGAssistiveTechHighWindowLevel;
    panel.collectionBehavior = where | NSWindowCollectionBehaviorStationary | NSWindowCollectionBehaviorIgnoresCycle;
    panel.hidesOnDeactivate = NO;
    panel.animationBehavior = NSWindowAnimationBehaviorNone;
    panel.opaque = NO;
    panel.backgroundColor = NSColor.clearColor;
    panel.contentView.wantsLayer = YES;
    return panel;
}

// The lock screen's space is above every space a window is in by itself, whatever the window's level. Nil without a space above it:
// the system's keyboard is on the lock screen then.
static NSPanel *newLockPanel(void) {
    enum { kVoiceOver = 6 };
    dlopen("/System/Library/PrivateFrameworks/AccessibilitySupport.framework/Frameworks/AccessibilityVisuals.framework/"
           "AccessibilityVisuals", RTLD_LAZY);
    Class spaces = NSClassFromString(@"AXVWindowSpace");
    id above = [spaces respondsToSelector:@selector(sharedSpaceAtVoiceOverLevel)] ? [spaces sharedSpaceAtVoiceOverLevel] : nil;
    if ([above level] != kVoiceOver) return nil;
    NSPanel *panel = newPanel(0);
    [above addWindow:panel];
    [above show];
    return panel;
}

// The lock screen has no menu bar to raise the keyboard from.
@interface LockButton : NSButton
@end

@implementation LockButton
- (BOOL)acceptsFirstMouse:(NSEvent *)event {
    (void)event;
    return YES;
}
@end

// What each key says on the current keyboard layout, with these modifiers of HIToolbox down.
static NSArray<NSString *> *legendsWith(UInt32 modifiers) {
    TISInputSourceRef source = TISCopyCurrentKeyboardLayoutInputSource();
    CFDataRef layout = TISGetInputSourceProperty(source, kTISPropertyUnicodeKeyLayoutData);
    NSMutableArray *legends = [NSMutableArray new];
    for (unsigned key = 0; key < kTouchKeyCount; ++key) {
        UniChar text[4];
        UniCharCount length = 0;
        UInt32 dead = 0;
        if (layout && kTouchKeys[key].mac != kTouchNoCode)
            UCKeyTranslate((const UCKeyboardLayout *)CFDataGetBytePtr(layout), kTouchKeys[key].mac, kUCKeyActionDown, modifiers >> 8,
                           LMGetKbdType(), kUCKeyTranslateNoDeadKeysMask, &dead, 4, &length, text);
        [legends addObject:kTouchKeys[key].name ? @(kTouchKeys[key].name) : [NSString stringWithCharacters:text length:length]];
    }
    CFRelease(source);
    return legends;
}

@interface KeyView : NSView
- (void)touches:(NSEvent *)event;
- (void)forgetFingers;
@end

@interface KeyTouches : NSGestureRecognizer
@end

@interface Keyboard : NSObject <CAAnimationDelegate>
- (void)press:(unsigned)key at:(NSTimeInterval)time;
- (void)lift:(unsigned)key at:(NSTimeInterval)time;
- (void)enter:(id)controller client:(id<IMKTextInput>)client;
- (void)leave:(id)controller;
- (BOOL)isOn:(unsigned)key;
- (NSString *)legend:(unsigned)key;
- (NSString *)shifted:(unsigned)key;
@end

static Keyboard *keyboard;

@interface TouchKeyboardController : IMKInputController
@end

@implementation TouchKeyboardController
- (void)activateServer:(id)sender {
    [keyboard enter:self client:sender];
}

- (void)deactivateServer:(id)sender {
    (void)sender;
    [keyboard leave:self];
}
@end

// AppKit gives a finger to gesture recognizers only, and to a view without one the clicks it makes of it.
@implementation KeyTouches
- (void)touchesBeganWithEvent:(NSEvent *)event {
    [(KeyView *)self.view touches:event];
    if (self.state == NSGestureRecognizerStatePossible) self.state = NSGestureRecognizerStateBegan;
}

- (void)touchesEndedWithEvent:(NSEvent *)event {
    [(KeyView *)self.view touches:event];
    if (![event touchesMatchingPhase:NSTouchPhaseTouching inView:self.view].count) self.state = NSGestureRecognizerStateEnded;
}

- (void)touchesCancelledWithEvent:(NSEvent *)event {
    [self touchesEndedWithEvent:event];
}
@end

@implementation KeyView {
    NSMutableDictionary<id<NSCopying>, NSNumber *> *fingers;  // the key under each
    NSEvent *seen;
}

- (instancetype)initWithFrame:(NSRect)frame {
    self = [super initWithFrame:frame];
    fingers = [NSMutableDictionary new];
    self.wantsLayer = YES;
    KeyTouches *touches = [[KeyTouches alloc] initWithTarget:nil action:nil];
    touches.allowedTouchTypes = NSTouchTypeMaskDirect;
    [self addGestureRecognizer:touches];
    self.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
    return self;
}

- (BOOL)isFlipped {
    return YES;
}

- (void)forgetFingers {
    [fingers removeAllObjects];
}

- (void)lift:(id<NSCopying>)finger at:(NSTimeInterval)time {
    NSNumber *key = fingers[finger];
    if (!key) return;
    [fingers removeObjectForKey:finger];
    [keyboard lift:key.unsignedIntValue at:time];
}

- (void)press:(id<NSCopying>)finger point:(NSPoint)p at:(NSTimeInterval)time {
    const NSSize size = self.bounds.size;
    const unsigned key = touch_hit((float)p.x, (float)p.y, (float)size.width, (float)size.height);
    [self lift:finger at:time];
    if (key == kTouchKeyCount) return;
    fingers[finger] = @(key);
    [keyboard press:key at:time];
}

// One event can carry a finger that lifts and one that lands, and then comes twice.
- (void)touches:(NSEvent *)event {
    if (event == seen) return;
    seen = event;
    for (NSTouch *t in [event touchesMatchingPhase:NSTouchPhaseEnded | NSTouchPhaseCancelled inView:self])
        [self lift:(id<NSCopying>)t.identity at:event.timestamp];
    for (NSTouch *t in [event touchesMatchingPhase:NSTouchPhaseBegan inView:self])
        [self press:(id<NSCopying>)t.identity point:[t locationInView:self] at:event.timestamp];
}

- (BOOL)acceptsFirstMouse:(NSEvent *)event {
    (void)event;
    return YES;
}

// A pen comes as a mouse, and a mouse may type as well.
- (void)mouseDown:(NSEvent *)event {
    [self press:@"mouse" point:[self convertPoint:event.locationInWindow fromView:nil] at:event.timestamp];
}

- (void)mouseUp:(NSEvent *)event {
    [self lift:@"mouse" at:event.timestamp];
}

// The middle of the text on X, or its left or right end there.
static void drawText(NSString *text, CGFloat size, NSColor *ink, CGFloat x, CGFloat middle, NSTextAlignment side) {
    NSDictionary *look = @{NSFontAttributeName: [NSFont systemFontOfSize:size], NSForegroundColorAttributeName: ink};
    const NSSize extent = [text sizeWithAttributes:look];
    const CGFloat before = side == NSTextAlignmentLeft ? 0 : side == NSTextAlignmentRight ? extent.width : extent.width / 2;
    [text drawAtPoint:NSMakePoint(x - before, middle - extent.height / 2) withAttributes:look];
}

static void drawSymbol(const char *name, CGFloat size, NSColor *ink, CGFloat x, CGFloat middle) {
    NSImageSymbolConfiguration *look = [[NSImageSymbolConfiguration configurationWithPointSize:size weight:NSFontWeightRegular]
        configurationByApplyingConfiguration:[NSImageSymbolConfiguration configurationWithHierarchicalColor:ink]];
    NSImage *image = [[NSImage imageWithSystemSymbolName:@(name) accessibilityDescription:nil] imageWithSymbolConfiguration:look];
    const NSSize extent = image.size;
    [image drawInRect:NSMakeRect(x - extent.width / 2, middle - extent.height / 2, extent.width, extent.height)
             fromRect:NSZeroRect operation:NSCompositingOperationSourceOver fraction:1 respectFlipped:YES hints:nil];
}

// The legends are where a MacBook has them: a word at the bottom, towards the edge of the keyboard, a symbol above it.
- (void)drawRect:(NSRect)dirty {
    const float width = (float)self.bounds.size.width, height = (float)self.bounds.size.height;
    const CGFloat unit = touch_row_height(height), word = unit * 0.2;
    [NSColor.unemphasizedSelectedContentBackgroundColor setFill];
    NSRectFill(dirty);
    for (unsigned key = 0; key < kTouchKeyCount; ++key) {
        const TouchKey *const k = &kTouchKeys[key];
        const TouchRect r = touch_rect(key, width, height);
        NSRect cap = NSInsetRect(NSMakeRect(r.x, r.y, r.w, r.h), unit * 0.05, unit * 0.05);
        // The two halves are one key's width apart from the others, and nearly none from each other.
        if (k->part != kTouchWhole) cap.size.height += unit * 0.04;
        if (k->part == kTouchLower) cap.origin.y -= unit * 0.04;
        if (!NSIntersectsRect(cap, dirty)) continue;
        const BOOL on = [keyboard isOn:key];
        [on ? NSColor.controlAccentColor : NSColor.controlColor setFill];
        [[NSBezierPath bezierPathWithRoundedRect:cap xRadius:unit * 0.12 yRadius:unit * 0.12] fill];

        NSColor *ink = on ? NSColor.alternateSelectedControlTextColor : NSColor.controlTextColor;
        const CGFloat x = NSMidX(cap), middle = NSMidY(cap), low = NSMaxY(cap) - word * 0.9;
        NSString *legend = [keyboard legend:key], *shifted = [keyboard shifted:key];
        if (!k->name) {
            if (shifted.length) {
                drawText(shifted, unit * 0.27, ink, x, middle - unit * 0.18, NSTextAlignmentCenter);
                drawText(legend, unit * 0.27, ink, x, middle + unit * 0.18, NSTextAlignmentCenter);
            } else {
                drawText(legend, unit * 0.36, ink, x, middle, NSTextAlignmentCenter);
            }
        } else if (touch_is_function(key)) {
            drawSymbol(k->symbol, unit * 0.22, ink, x, middle - unit * 0.08);
            drawText(legend, unit * 0.14, ink, x, NSMaxY(cap) - unit * 0.12, NSTextAlignmentCenter);
        } else if (!k->name[0]) {
            if (k->symbol) drawSymbol(k->symbol, unit * (k->usage == kTouchHide ? 0.26 : 0.17), ink, x, middle);
        } else if (k->symbol) {
            drawSymbol(k->symbol, unit * 0.24, ink, x, middle - unit * 0.17);
            drawText(legend, unit * 0.17, ink, x, low, NSTextAlignmentCenter);
        } else if (NSMidX(cap) < width / 2) {
            drawText(legend, word, ink, NSMinX(cap) + unit * 0.13, k->row ? low : middle, NSTextAlignmentLeft);
        } else {
            drawText(legend, word, ink, NSMaxX(cap) - unit * 0.13, low, NSTextAlignmentRight);
        }
    }
}
@end

@implementation Keyboard {
    IMKServer *server;
    IOHIDUserDeviceRef device;
    id elsewhere;
    TouchState state;
    NSTimeInterval since[kTouchKeyCount];
    BOOL capsLock;
    NSArray<NSString *> *legends, *shifted;  // the second: what a key with two of them has above the other, else empty

    NSStatusItem *item;
    NSPanel *desktop, *lockScreen, *panel;  // the last is the one of the two that has the keys
    NSPanel *corner;                        // the lock screen's button
    KeyView *keys;
    BOOL shown, atTop;
    BOOL powerMonitorReady;
    int powerEventSeen;
    NSPanel *powerPanel;
    NSTextField *powerCountdown;
    NSTimer *powerCountdownTimer;
    int powerSecondsLeft;

    __weak id focus;  // the controller of the client that has it
    BOOL takesText;   // that client does
    NSRect caret;     // where, empty when the client does not tell
    BOOL locked, onLock, upOnLock;  // onLock: the lock screen has it, raised or not
    enum { kNoChoice, kRaise, kLower } choice;  // the user's, until the focus changes
}

- (instancetype)init {
    self = [super init];
    lockScreen = newLockPanel();
    corner = newLockPanel();
    [self publish];
    panel = desktop = newPanel(NSWindowCollectionBehaviorCanJoinAllSpaces | NSWindowCollectionBehaviorFullScreenAuxiliary);
    keys = [[KeyView alloc] initWithFrame:panel.contentView.bounds];
    [panel.contentView addSubview:keys];

    NSString *name = [NSBundle.mainBundle objectForInfoDictionaryKey:@"CFBundleDisplayName"];
    item = [NSStatusBar.systemStatusBar statusItemWithLength:NSSquareStatusItemLength];
    item.button.image = [NSImage imageWithSystemSymbolName:@"keyboard" accessibilityDescription:name];
    item.button.toolTip = name;
    item.button.target = self;
    item.button.action = @selector(toggle);
    NSButton *raise = [LockButton buttonWithImage:item.button.image target:self action:@selector(toggle)];
    raise.bezelStyle = NSBezelStyleCircular;
    raise.symbolConfiguration = [NSImageSymbolConfiguration configurationWithPointSize:kLockButton * 0.4 weight:NSFontWeightRegular];
    raise.frame = corner.contentView.bounds;
    raise.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
    [corner.contentView addSubview:raise];
    // White on a dark disc, to be seen on any wallpaper.
    corner.appearance = [NSAppearance appearanceNamed:NSAppearanceNameDarkAqua];
    corner.contentView.layer.backgroundColor = [NSColor colorWithWhite:0 alpha:0.5].CGColor;
    corner.contentView.layer.cornerRadius = kLockButton / 2;

    [NSNotificationCenter.defaultCenter addObserver:self selector:@selector(screenChanged)
                                               name:NSApplicationDidChangeScreenParametersNotification object:nil];
    NSNotificationCenter *workspace = NSWorkspace.sharedWorkspace.notificationCenter;
    [workspace addObserver:self selector:@selector(letGo) name:NSWorkspaceWillSleepNotification object:nil];
    [workspace addObserver:self selector:@selector(letGo) name:NSWorkspaceSessionDidResignActiveNotification object:nil];
    [self listen:(__bridge NSString *)kTISNotifySelectedKeyboardInputSourceChanged with:@selector(relabel)];
    [self listen:@"com.apple.screenIsLocked" with:@selector(lock)];
    [self listen:@"com.apple.screenIsUnlocked" with:@selector(unlock)];
    [self relabel];
    elsewhere = [NSEvent addBackgroundTouchMonitorWithHandler:^{ [self touchedElsewhere]; }];
    powerMonitorReady = NO;
    powerEventSeen = 0;
    [NSTimer scheduledTimerWithTimeInterval:0.35 target:self selector:@selector(updateState:) userInfo:nil repeats:YES];
    server = [[IMKServer alloc] initWithName:@TOUCH_KEYBOARD_ID "_Connection" bundleIdentifier:@TOUCH_KEYBOARD_ID];
    [self followLockScreen];
    return self;
}

// AppKit holds these back from an application that is not active, and this one never is.
- (void)listen:(NSString *)name with:(SEL)selector {
    [NSDistributedNotificationCenter.defaultCenter addObserver:self selector:selector name:name object:nil
                                            suspensionBehavior:NSNotificationSuspensionBehaviorDeliverImmediately];
}

static int oskReadSysctl(const char *name, int *value) {
    size_t len = sizeof *value;
    return sysctlbyname(name, value, &len, NULL, 0);
}
static int oskWriteSysctl(const char *name, int value) {
    return sysctlbyname(name, NULL, NULL, &value, sizeof value);
}

- (void)updateState:(NSTimer *)timer {
    (void)timer;
    int seq = 0;
    if (oskReadSysctl("kern.unixnu_power_longpress", &seq) != 0) return;
    if (!powerMonitorReady) {powerMonitorReady = YES; powerEventSeen = seq; return;}
    if (seq != powerEventSeen) {powerEventSeen = seq; [self showPowerDialog];}
}

#pragma mark Shutdown confirmation

- (void)buildPowerPanel {
    if (powerPanel) return;
    powerPanel = [[NSPanel alloc] initWithContentRect:NSMakeRect(0, 0, 420, 190)
                                             styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskNonactivatingPanel
                                               backing:NSBackingStoreBuffered defer:NO];
    powerPanel.title = @"关机确认";
    powerPanel.level = NSModalPanelWindowLevel;
    powerPanel.collectionBehavior = NSWindowCollectionBehaviorCanJoinAllSpaces |
                                    NSWindowCollectionBehaviorFullScreenAuxiliary |
                                    NSWindowCollectionBehaviorStationary;
    powerPanel.hidesOnDeactivate = NO;
    powerPanel.releasedWhenClosed = NO;
    powerPanel.appearance = [NSAppearance appearanceNamed:NSAppearanceNameDarkAqua];
    NSView *view = powerPanel.contentView;
    NSTextField *hint = [NSTextField labelWithString:@"长按电源键 4 秒"];
    hint.font = [NSFont systemFontOfSize:15 weight:NSFontWeightMedium];
    hint.alignment = NSTextAlignmentCenter;
    hint.frame = NSMakeRect(20, 138, 380, 22);
    [view addSubview:hint];
    powerCountdown = [NSTextField labelWithString:@"60 秒后自动关机"];
    powerCountdown.font = [NSFont monospacedDigitSystemFontOfSize:26 weight:NSFontWeightSemibold];
    powerCountdown.alignment = NSTextAlignmentCenter;
    powerCountdown.frame = NSMakeRect(20, 82, 380, 36);
    [view addSubview:powerCountdown];
    NSButton *shutdown = [NSButton buttonWithTitle:@"立即关机" target:self action:@selector(powerShutdownNow:)];
    shutdown.frame = NSMakeRect(70, 28, 130, 34);
    shutdown.bezelStyle = NSBezelStyleRounded;
    shutdown.keyEquivalent = @"\r";
    [view addSubview:shutdown];
    NSButton *cancel = [NSButton buttonWithTitle:@"取消" target:self action:@selector(powerCancel:)];
    cancel.frame = NSMakeRect(220, 28, 130, 34);
    cancel.bezelStyle = NSBezelStyleRounded;
    cancel.keyEquivalent = @"\033";
    [view addSubview:cancel];
}

- (void)showPowerDialog {
    [self buildPowerPanel];
    powerSecondsLeft = 60;
    powerCountdown.stringValue = @"60 秒后自动关机";
    [powerCountdownTimer invalidate];
    powerCountdownTimer = [NSTimer scheduledTimerWithTimeInterval:1.0 target:self selector:@selector(powerCountdownTick:)
                                                           userInfo:nil repeats:YES];
    [powerPanel center];
    [powerPanel orderFrontRegardless];
    [powerPanel makeKeyAndOrderFront:nil];
    [NSApp activateIgnoringOtherApps:YES];
}

- (void)powerCountdownTick:(NSTimer *)timer {
    (void)timer;
    if (powerSecondsLeft > 0) --powerSecondsLeft;
    powerCountdown.stringValue = [NSString stringWithFormat:@"%d 秒后自动关机", powerSecondsLeft];
    if (powerSecondsLeft <= 0) [self powerPerformShutdown];
}

- (void)powerShutdownNow:(id)sender {
    (void)sender;
    [self powerPerformShutdown];
}

- (void)powerCancel:(id)sender {
    (void)sender;
    [powerCountdownTimer invalidate];
    powerCountdownTimer = nil;
    [powerPanel orderOut:nil];
}

- (void)powerPerformShutdown {
    [powerCountdownTimer invalidate];
    powerCountdownTimer = nil;
    [powerPanel orderOut:nil];
    oskWriteSysctl("kern.unixnu_power_action", 1);
}

#pragma mark Keys

- (void)publish {
    NSDictionary *properties = @{
        @kIOHIDReportDescriptorKey: [NSData dataWithBytes:kTouchDescriptor length:sizeof(kTouchDescriptor)],
        @kIOHIDProductKey: @TOUCH_KEYBOARD_PRODUCT,
        // Every login session has a keyboard, and all of them see each other's.
        @kIOHIDSerialNumberKey: @(getuid()).stringValue,
        @kIOHIDBuiltInKey: @YES,
        // IOHIDEventDriver::parseKeyboardElement takes the Globe key only from a keyboard with this property.
        @"AppleVendorSupported": @YES,
        @OSK_TOUCH_ON_LOCK_KEY: @(lockScreen != nil),
    };
    device = IOHIDUserDeviceCreateWithProperties(NULL, (__bridge CFDictionaryRef)properties, IOHIDUserDeviceOptionsCreateOnActivate);
    if (!device) {
        NSLog(@"the system refused the HID keyboard");
        exit(1);
    }
    IOHIDUserDeviceRegisterSetReportBlock(device, ^(IOHIDReportType type, uint32_t identifier, const uint8_t *report, CFIndex length) {
        (void)type, (void)identifier;
        const BOOL lit = length > 0 && report[0] & 1;
        dispatch_async(dispatch_get_main_queue(), ^{
            self->capsLock = lit;
            [self relabel];
        });
        return kIOReturnSuccess;
    });
    // Not the main queue: the system waits for the answer to a report, and the main thread may be waiting for an application.
    IOHIDUserDeviceSetDispatchQueue(device, dispatch_queue_create(TOUCH_KEYBOARD_ID, DISPATCH_QUEUE_SERIAL));
    IOHIDUserDeviceActivate(device);
}

- (void)send:(TouchReports)out {
    for (unsigned i = 0; i < out.count; ++i)
        IOHIDUserDeviceHandleReportWithTimeStamp(device, mach_absolute_time(), (const uint8_t *)&out.report[i], sizeof(TouchReport));
}

- (void)press:(unsigned)key at:(NSTimeInterval)time {
    since[key] = time;
    if (kTouchKeys[key].usage == kTouchHide) return;
    const uint8_t before = state.now.modifiers;
    [self send:touch_down(&state, key)];
    [self redraw:key from:before];
}

- (void)lift:(unsigned)key at:(NSTimeInterval)time {
    const NSTimeInterval held = time - since[key];
    if (kTouchKeys[key].usage == kTouchHide) {
        [self choose:NO];
        return;
    }
    // The time after which AppKit's press gesture takes a press for more than a click.
    const BOOL tapped = held < NSEvent.doubleClickInterval;
    if (kTouchKeys[key].usage == kTouchCapsLock && held < kCapsLockHold)
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)((kCapsLockHold - held) * NSEC_PER_SEC)), dispatch_get_main_queue(),
                       ^{ [self up:key tapped:tapped]; });
    else
        [self up:key tapped:tapped];
}

- (void)up:(unsigned)key tapped:(BOOL)tapped {
    const uint8_t before = state.now.modifiers;
    [self send:touch_up(&state, key, tapped)];
    [self redraw:key from:before];
}

- (void)letGo {
    [keys forgetFingers];
    [self send:touch_release(&state)];
    [self relabel];
}

- (void)redraw:(unsigned)key from:(uint8_t)modifiers {
    if (modifiers != state.now.modifiers) {
        [self relabel];
        return;
    }
    const TouchRect r = touch_rect(key, (float)keys.bounds.size.width, (float)keys.bounds.size.height);
    [keys setNeedsDisplayInRect:NSMakeRect(r.x, r.y, r.w, r.h)];
}

- (void)engrave {
    NSMutableArray *plain = [legendsWith(0) mutableCopy], *above = [legendsWith(shiftKey) mutableCopy];
    for (unsigned key = 0; key < kTouchKeyCount; ++key) {
        const BOOL letter = [plain[key] rangeOfCharacterFromSet:NSCharacterSet.letterCharacterSet].length > 0;
        if (kTouchKeys[key].name || !letter) continue;
        plain[key] = above[key];
        above[key] = @"";
    }
    legends = plain;
    shifted = above;
}

- (void)relabel {
    const uint8_t down = state.now.modifiers;
    // Bits 1 and 5, 2 and 6: the left and right shift and option.
    // With option, what a key gives. Without it, what a MacBook has on its keys: capitals, and digits and marks below what shift gives.
    const UInt32 option = down & 0x44 ? optionKey : 0;
    if (option) {
        legends = legendsWith((down & 0x22 ? shiftKey : 0) | option | (capsLock ? alphaLock : 0));
        shifted = nil;
    } else {
        [self engrave];
    }
    keys.needsDisplay = YES;
}

- (BOOL)isOn:(unsigned)key {
    return state.fingers[key] || state.now.modifiers & touch_modifier(key) || (capsLock && kTouchKeys[key].usage == kTouchCapsLock);
}

- (NSString *)legend:(unsigned)key {
    return legends[key];
}

- (NSString *)shifted:(unsigned)key {
    return shifted[key];
}

#pragma mark Coming and going

// AppKit looks for a new text field after an event of the application's queue, and what a finger does never passes through that:
// a web page, one view with many fields, would keep the focus change to itself until the next key. An event without a meaning, the
// one a script launches a running application with, makes AppKit look. A tap ends before the press gesture takes it for more than
// a click, most of them long before that.
- (void)touchedElsewhere {
    if (onLock) return [self choose:YES];
    for (NSNumber *after in @[@0.25, @(NSEvent.doubleClickInterval + 0.1)])
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(after.doubleValue * NSEC_PER_SEC)), dispatch_get_main_queue(), ^{
            const pid_t front = NSWorkspace.sharedWorkspace.frontmostApplication.processIdentifier;
            NSAppleEventDescriptor *nothing = [NSAppleEventDescriptor
                appleEventWithEventClass:kASAppleScriptSuite eventID:kASLaunchEvent
                        targetDescriptor:[NSAppleEventDescriptor descriptorWithProcessIdentifier:front]
                                returnID:kAutoGenerateReturnID transactionID:kAnyTransactionID];
            [nothing sendEventWithOptions:NSAppleEventSendNoReply | NSAppleEventSendNeverInteract timeout:0 error:nil];
        });
}

- (void)enter:(id)controller client:(id<IMKTextInput>)client {
    focus = controller;
    // The client is still busy with the focus change it reports.
    dispatch_async(dispatch_get_main_queue(), ^{
        if (self->focus != controller) return;
        // Without a field in the focus the length is INT_MAX. The Finder's icons take text too, to select a file by its name.
        self->takesText = client.length != INT_MAX &&
                          ![client.validAttributesForMarkedText containsObject:@"__NSUsesFloatingInputWindow"];
        self->caret = NSZeroRect;
        [client attributesForCharacterIndex:0 lineHeightRectangle:&self->caret];
        self->choice = kNoChoice;
        [self settleAfter:0];
    });
}

- (void)leave:(id)controller {
    // The next client may enter before this one leaves.
    if (focus != controller) return;
    focus = nil;
    takesText = NO;
    caret = NSZeroRect;
    [self settleAfter:kNextField];
}

- (void)toggle {
    [self choose:!shown];
}

- (void)choose:(BOOL)up {
    if (onLock) upOnLock = up;
    else choice = up ? kRaise : kLower;
    [self settleAfter:0];
}

- (void)lock {
    locked = YES;
    [self letGo];
    [self settleAfter:0];
}

- (void)unlock {
    locked = NO;
    [self settleAfter:0];
}

// unixnu-osk's word, also the one it gave before this application started.
- (void)followLockScreen {
    char name[80];
    osk_lock_screen_name(name, sizeof(name), getuid());
    int token = NOTIFY_TOKEN_INVALID;
    void (^follow)(int) = ^(int from) {
        uint64_t word = 0;
        notify_get_state(from, &word);
        const BOOL on = word && self->lockScreen;
        if (on == self->onLock) return;
        self->onLock = on;
        self->upOnLock = NO;
        [self letGo];
        [self settleAfter:0];
    };
    if (!notify_register_dispatch(name, &token, dispatch_get_main_queue(), follow)) follow(token);
}

- (void)screenChanged {
    [self letGo];
    [self settleAfter:0];
}

- (void)moveTo:(NSPanel *)next {
    if (panel == next) return;
    [panel orderOut:nil];
    [keys.layer removeAnimationForKey:@"slide"];
    shown = NO;
    panel = next;
    keys.frame = panel.contentView.bounds;
    [panel.contentView addSubview:keys];
}

- (void)settleAfter:(NSTimeInterval)delay {
    [self moveTo:onLock ? lockScreen : desktop];
    NSScreen *screen = nil;
    for (NSScreen *s in NSScreen.screens)
        if (CGDisplayIsBuiltin([s.deviceDescription[@"NSScreenNumber"] unsignedIntValue])) screen = s;
    const BOOL raise = screen && (onLock ? upOnLock : !locked && (choice == kNoChoice ? takesText : choice == kRaise));
    if (raise) {
        // System Settings, Keyboard, Keyboard Shortcuts, Function Keys.
        state.plainFunction = [NSUserDefaults.standardUserDefaults boolForKey:@"com.apple.keyboard.fnState"];
        NSRect place = screen.frame;
        // 0 without the setting: defaults write org.unixnu.inputmethod.touchkeyboard WidthPercent 60
        const TouchSize size = touch_size((float)place.size.width, (float)place.size.height,
                                          [NSUserDefaults.standardUserDefaults integerForKey:@"WidthPercent"]);
        place = NSMakeRect(NSMidX(place) - size.width / 2, NSMinY(place), size.width, size.height);
        // As round as the keys, around their gap.
        keys.layer.cornerRadius = touch_row_height(size.height) * 0.17;
        keys.layer.masksToBounds = YES;
        // A caret may have no width, and then intersects nothing.
        atTop = !onLock && !NSEqualRects(caret, NSZeroRect) && NSIntersectsRect(NSInsetRect(caret, -1, -1), place);
        if (onLock) place.origin.y += kLockBottom;
        else if (atTop) place.origin.y = NSMaxY(screen.visibleFrame) - place.size.height;
        [panel setFrame:place display:YES];
    }
    if (screen && onLock && !raise) {
        const NSRect at = NSMakeRect(NSMaxX(screen.frame) - kLockMargin - kLockButton, NSMinY(screen.frame) + kLockMargin, kLockButton,
                                     kLockButton);
        [corner setFrame:at display:YES];
        [corner orderFrontRegardless];
    } else {
        [corner orderOut:nil];
    }
    if (raise == shown) return;
    shown = raise;

    CALayer *layer = keys.layer;
    const CGFloat below = layer.superlayer.contentsAreFlipped ? panel.frame.size.height : -panel.frame.size.height;
    // From the middle of the lock screen there is no edge to slide to: it fades.
    const CGFloat away = onLock ? 0 : atTop ? -below : below, there = onLock ? 1 : 0;
    CABasicAnimation *slide = [CABasicAnimation animationWithKeyPath:onLock ? @"opacity" : @"transform.translation.y"];
    slide.fromValue = [layer animationForKey:@"slide"] ? [layer.presentationLayer valueForKeyPath:slide.keyPath] : @(shown ? away : there);
    slide.toValue = @(shown ? there : away);
    slide.duration = NSAnimationContext.currentContext.duration;
    slide.timingFunction = [CAMediaTimingFunction functionWithName:kCAMediaTimingFunctionEaseInEaseOut];
    slide.beginTime = [layer convertTime:CACurrentMediaTime() fromLayer:nil] + delay;
    slide.fillMode = kCAFillModeBoth;
    slide.removedOnCompletion = shown;
    slide.delegate = self;
    [layer addAnimation:slide forKey:@"slide"];
    // Before the slide is there, the window would show the keyboard already up.
    if (shown) [panel orderFrontRegardless];
}

- (void)animationDidStop:(CAAnimation *)slide finished:(BOOL)finished {
    (void)finished;
    // Only the slide down stays when it is over.
    if (slide.removedOnCompletion || shown) return;
    [panel orderOut:nil];
    [keys.layer removeAnimationForKey:@"slide"];
    [self letGo];
}
@end

// Where the running keyboard has its keys, in points from the top left corner of the main display, for a test to touch them.
static int printLayout(void) {
    CGDirectDisplayID displays[8];
    uint32_t count = 0;
    CGGetActiveDisplayList(8, displays, &count);
    for (uint32_t i = 0; i < count; ++i) {
        const CGRect r = CGDisplayBounds(displays[i]);
        if (!CGDisplayIsBuiltin(displays[i])) continue;
        printf("display %g %g %g %g rotation %g\n", r.origin.x, r.origin.y, r.size.width, r.size.height,
               CGDisplayRotation(displays[i]));
    }
    NSArray *plain = legendsWith(0), *shifted = legendsWith(shiftKey);
    for (NSDictionary *window in CFBridgingRelease(CGWindowListCopyWindowInfo(kCGWindowListOptionOnScreenOnly, kCGNullWindowID))) {
        const pid_t owner = [window[(__bridge id)kCGWindowOwnerPID] intValue];
        if ([window[(__bridge id)kCGWindowLayer] intValue] != kCGAssistiveTechHighWindowLevel ||
            ![[NSRunningApplication runningApplicationWithProcessIdentifier:owner].bundleIdentifier isEqual:@TOUCH_KEYBOARD_ID])
            continue;
        CGRect at = CGRectZero;
        CGRectMakeWithDictionaryRepresentation((__bridge CFDictionaryRef)window[(__bridge id)kCGWindowBounds], &at);
        printf("keyboard %g %g %g %g\n", at.origin.x, at.origin.y, at.size.width, at.size.height);
        for (unsigned key = 0; key < kTouchKeyCount; ++key) {
            const TouchRect r = touch_rect(key, (float)at.size.width, (float)at.size.height);
            printf("key %#x %.1f %.1f %s %s\n", kTouchKeys[key].usage, at.origin.x + r.x + r.w / 2, at.origin.y + r.y + r.h / 2,
                   [plain[key] UTF8String], [shifted[key] UTF8String]);
        }
        return 0;
    }
    puts("keyboard hidden");
    return 1;
}

int main(int argc, char **argv) {
    @autoreleasepool {
        if (argc == 2 && !strcmp(argv[1], "--layout")) return printLayout();
        [NSApplication sharedApplication];
        keyboard = [Keyboard new];
        [NSApp run];
    }
}
