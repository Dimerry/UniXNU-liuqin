// SPDX-License-Identifier: BSD-2-Clause-Patent
#import <Cocoa/Cocoa.h>
#import <Foundation/Foundation.h>
#include <sys/sysctl.h>
#include <sys/types.h>
#include <math.h>

static int sysctl_get_int(const char *name, int fallback) {
    int v = fallback; size_t sz = sizeof(v);
    if (sysctlbyname(name, &v, &sz, NULL, 0) != 0) return fallback;
    return v;
}
static void sysctl_set_int(const char *name, int v) {
    sysctlbyname(name, NULL, NULL, &v, sizeof(v));
}

@interface CamTune : NSObject
@property int exposureEv;   // *1000
@property int contrast;     // *1000
@property int saturation;   // *1000
@property int blackLevel;   // *1000
@property int whiteLevel;   // *1000
@property int wbAuto;       // 0/1
@property int wbBalance;    // *1000
@property int wbGreenRed;   // *1000
@property int flipH;        // 0/1
@property int rearFlip;     // 0..3
@property int cameraIndex;  // 0 rear, 1 front (UI selection)
@end
@implementation CamTune
@end

static NSString *defaultsPath(void) {
    return [NSHomeDirectory() stringByAppendingPathComponent:@"Library/Preferences/org.liuqin.camera.plist"];
}

@interface AppDelegate : NSObject <NSApplicationDelegate>
@property (strong) NSWindow *win;
@property (strong) CamTune *t;
@property (strong) NSPopUpButton *camPick;
@property (strong) NSButton *wbAutoBtn;
@property (strong) NSButton *flipBtn;
@property (strong) NSButton *rearFlipBtn;
@property (strong) NSDictionary<NSString*, NSSlider*> *sliders;
@property (strong) NSDictionary<NSString*, NSTextField*> *labels;
@end

@implementation AppDelegate
- (void)loadFromSysctl {
    self.t = [CamTune new];
    CamTune *t = self.t;
    t.exposureEv = sysctl_get_int("kern.liuqin_cam_exposure_ev", 0);
    t.contrast   = sysctl_get_int("kern.liuqin_cam_contrast", 1000);
    t.saturation = sysctl_get_int("kern.liuqin_cam_saturation", 1000);
    t.blackLevel = sysctl_get_int("kern.liuqin_cam_black", 16000);
    t.whiteLevel = sysctl_get_int("kern.liuqin_cam_white", 235000);
    t.wbAuto     = sysctl_get_int("kern.liuqin_cam_wb_auto", 1);
    t.wbBalance  = sysctl_get_int("kern.liuqin_cam_wb_balance", 0);
    t.wbGreenRed = sysctl_get_int("kern.liuqin_cam_wb_green_red", 0);
    t.flipH      = sysctl_get_int("kern.liuqin_cam_flip_h", 0);
    t.rearFlip   = sysctl_get_int("kern.liuqin_rear_cam_flip", 2);
    t.cameraIndex = 0;
}
- (void)applyToSysctl {
    CamTune *t = self.t;
    sysctl_set_int("kern.liuqin_cam_exposure_ev", t.exposureEv);
    sysctl_set_int("kern.liuqin_cam_contrast", t.contrast);
    sysctl_set_int("kern.liuqin_cam_saturation", t.saturation);
    sysctl_set_int("kern.liuqin_cam_black", t.blackLevel);
    sysctl_set_int("kern.liuqin_cam_white", t.whiteLevel);
    sysctl_set_int("kern.liuqin_cam_wb_auto", t.wbAuto);
    sysctl_set_int("kern.liuqin_cam_wb_balance", t.wbBalance);
    sysctl_set_int("kern.liuqin_cam_wb_green_red", t.wbGreenRed);
    sysctl_set_int("kern.liuqin_cam_flip_h", t.flipH);
    sysctl_set_int("kern.liuqin_rear_cam_flip", t.rearFlip);
}
- (void)syncUI {
    CamTune *t = self.t;
    [self.sliders[@"ev"] setDoubleValue:t.exposureEv/1000.0];
    [self.sliders[@"contrast"] setDoubleValue:t.contrast/1000.0];
    [self.sliders[@"sat"] setDoubleValue:t.saturation/1000.0];
    [self.sliders[@"black"] setDoubleValue:t.blackLevel/1000.0];
    [self.sliders[@"white"] setDoubleValue:t.whiteLevel/1000.0];
    [self.sliders[@"wbBal"] setDoubleValue:t.wbBalance/1000.0];
    [self.sliders[@"wbGR"] setDoubleValue:t.wbGreenRed/1000.0];
    [self.wbAutoBtn setState:t.wbAuto ? NSControlStateValueOn : NSControlStateValueOff];
    [self.flipBtn setState:t.flipH ? NSControlStateValueOn : NSControlStateValueOff];
    [self.rearFlipBtn setState:(t.rearFlip & 2) ? NSControlStateValueOn : NSControlStateValueOff];
    [self.camPick selectItemAtIndex:t.cameraIndex];
    [self updateLabels];
}
- (void)updateLabels {
    CamTune *t = self.t;
    self.labels[@"ev"].stringValue = [NSString stringWithFormat:@"%.2f EV", t.exposureEv/1000.0];
    self.labels[@"contrast"].stringValue = [NSString stringWithFormat:@"%.2f", t.contrast/1000.0];
    self.labels[@"sat"].stringValue = [NSString stringWithFormat:@"%.2f", t.saturation/1000.0];
    self.labels[@"black"].stringValue = [NSString stringWithFormat:@"%.0f", t.blackLevel/1000.0];
    self.labels[@"white"].stringValue = [NSString stringWithFormat:@"%.0f", t.whiteLevel/1000.0];
    self.labels[@"wbBal"].stringValue = [NSString stringWithFormat:@"%.2f", t.wbBalance/1000.0];
    self.labels[@"wbGR"].stringValue = [NSString stringWithFormat:@"%.2f", t.wbGreenRed/1000.0];
}
- (void)sliderChanged:(NSSlider*)s {
    CamTune *t = self.t;
    switch (s.tag) {
        case 1: t.exposureEv = (int)lround(s.doubleValue*1000); break;
        case 2: t.contrast   = (int)lround(s.doubleValue*1000); break;
        case 3: t.saturation = (int)lround(s.doubleValue*1000); break;
        case 4: t.blackLevel = (int)lround(s.doubleValue*1000); break;
        case 5: t.whiteLevel = (int)lround(s.doubleValue*1000); break;
        case 6: t.wbBalance  = (int)lround(s.doubleValue*1000); break;
        case 7: t.wbGreenRed = (int)lround(s.doubleValue*1000); break;
    }
    [self updateLabels];
    [self applyToSysctl];
}
- (void)toggle:(NSButton*)b {
    CamTune *t = self.t;
    if (b == self.wbAutoBtn) t.wbAuto = (b.state == NSControlStateValueOn);
    if (b == self.flipBtn) t.flipH = (b.state == NSControlStateValueOn);
    if (b == self.rearFlipBtn) t.rearFlip = (b.state == NSControlStateValueOn) ? 2 : 0;
    [self applyToSysctl];
}
- (void)pickCamera:(id)sender {
    self.t.cameraIndex = (int)self.camPick.indexOfSelectedItem;
    // UVC exposes both cameras to macOS; selection is for operator clarity / future routing.
}
- (NSDictionary*)defaultsDict {
    CamTune *t = self.t;
    return @{@"exposureEv":@(t.exposureEv), @"contrast":@(t.contrast), @"saturation":@(t.saturation),
             @"blackLevel":@(t.blackLevel), @"whiteLevel":@(t.whiteLevel), @"wbAuto":@(t.wbAuto),
             @"wbBalance":@(t.wbBalance), @"wbGreenRed":@(t.wbGreenRed), @"flipH":@(t.flipH), @"rearFlip":@(t.rearFlip),
             @"cameraIndex":@(t.cameraIndex)};
}
- (void)saveDefaults:(id)sender {
    NSDictionary *d = [self defaultsDict];
    [d writeToFile:defaultsPath() atomically:YES];
    NSAlert *a = [NSAlert new];
    a.messageText = @"已保存默认参数";
    a.informativeText = defaultsPath();
    [a runModal];
}
- (void)loadDefaults:(id)sender {
    NSDictionary *d = [NSDictionary dictionaryWithContentsOfFile:defaultsPath()];
    if (!d) {
        CamTune *def = [CamTune new];
        def.exposureEv=0; def.contrast=1000; def.saturation=1000; def.blackLevel=16000; def.whiteLevel=235000;
        def.wbAuto=1; def.wbBalance=0; def.wbGreenRed=0; def.flipH=0; def.rearFlip=2; def.cameraIndex=0;
        self.t = def;
    } else {
        CamTune *t = self.t;
        t.exposureEv = [d[@"exposureEv"] intValue];
        t.contrast   = d[@"contrast"] ? [d[@"contrast"] intValue] : 1000;
        t.saturation = d[@"saturation"] ? [d[@"saturation"] intValue] : 1000;
        t.blackLevel = d[@"blackLevel"] ? [d[@"blackLevel"] intValue] : 16000;
        t.whiteLevel = d[@"whiteLevel"] ? [d[@"whiteLevel"] intValue] : 235000;
        t.wbAuto     = d[@"wbAuto"] ? [d[@"wbAuto"] intValue] : 1;
        t.wbBalance  = [d[@"wbBalance"] intValue];
        t.wbGreenRed = [d[@"wbGreenRed"] intValue];
        t.flipH      = [d[@"flipH"] intValue];
        t.rearFlip   = d[@"rearFlip"] ? [d[@"rearFlip"] intValue] : 2;
        t.cameraIndex= [d[@"cameraIndex"] intValue];
    }
    [self syncUI];
    [self applyToSysctl];
}
- (void)reset:(id)sender {
    [[NSFileManager defaultManager] removeItemAtPath:defaultsPath() error:nil];
    [self loadDefaults:nil];
}
- (NSSlider*)makeSliderMin:(double)min max:(double)max val:(double)val tag:(int)tag y:(CGFloat)y super:(NSView*)v label:(NSString*)label key:(NSString*)key {
    NSTextField *l = [NSTextField labelWithString:label];
    l.frame = NSMakeRect(20, y+2, 120, 18);
    [v addSubview:l];
    NSSlider *s = [NSSlider sliderWithValue:val minValue:min maxValue:max target:self action:@selector(sliderChanged:)];
    s.frame = NSMakeRect(150, y, 300, 24);
    s.tag = tag;
    s.continuous = YES;
    [v addSubview:s];
    NSTextField *valL = [NSTextField labelWithString:@""];
    valL.frame = NSMakeRect(460, y+2, 80, 18);
    [v addSubview:valL];
    NSMutableDictionary *sl = [self.sliders mutableCopy]; sl[key]=s; self.sliders=sl;
    NSMutableDictionary *ll = [self.labels mutableCopy]; ll[key]=valL; self.labels=ll;
    return s;
}
- (void)applicationDidFinishLaunching:(NSNotification *)n {
    [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
    [self loadFromSysctl];
    NSDictionary *saved = [NSDictionary dictionaryWithContentsOfFile:defaultsPath()];
    if (saved) { [self loadDefaults:nil]; [self loadFromSysctl]; /* keep live values */ }
    // If saved exists, apply it.
    if (saved) {
        // reload saved values into t and apply
        CamTune *t = self.t;
        t.exposureEv = [saved[@"exposureEv"] intValue];
        t.contrast   = saved[@"contrast"] ? [saved[@"contrast"] intValue] : 1000;
        t.saturation = saved[@"saturation"] ? [saved[@"saturation"] intValue] : 1000;
        t.blackLevel = saved[@"blackLevel"] ? [saved[@"blackLevel"] intValue] : 16000;
        t.whiteLevel = saved[@"whiteLevel"] ? [saved[@"whiteLevel"] intValue] : 235000;
        t.wbAuto     = saved[@"wbAuto"] ? [saved[@"wbAuto"] intValue] : 1;
        t.wbBalance  = [saved[@"wbBalance"] intValue];
        t.wbGreenRed = [saved[@"wbGreenRed"] intValue];
        t.flipH      = [saved[@"flipH"] intValue];
        t.rearFlip   = saved[@"rearFlip"] ? [saved[@"rearFlip"] intValue] : 2;
        t.cameraIndex= [saved[@"cameraIndex"] intValue];
        [self applyToSysctl];
    } else {
        [self loadFromSysctl];
    }
    NSRect r = NSMakeRect(0,0,560,520);
    self.win = [[NSWindow alloc] initWithContentRect:r styleMask:(NSWindowStyleMaskTitled|NSWindowStyleMaskClosable|NSWindowStyleMaskMiniaturizable)
        backing:NSBackingStoreBuffered defer:NO];
    self.win.title = @"Liuqin Camera";
    NSView *v = [self.win contentView];
    self.sliders = @{}; self.labels = @{};

    NSTextField *title = [NSTextField labelWithString:@"Liuqin Camera 控制 / 默认参数"];
    title.font = [NSFont boldSystemFontOfSize:16];
    title.frame = NSMakeRect(20, 480, 400, 24);
    [v addSubview:title];

    NSTextField *camL = [NSTextField labelWithString:@"摄像头（双摄选项）"];
    camL.frame = NSMakeRect(20, 445, 140, 18);
    [v addSubview:camL];
    self.camPick = [[NSPopUpButton alloc] initWithFrame:NSMakeRect(170, 440, 220, 28) pullsDown:NO];
    [self.camPick addItemsWithTitles:@[@"后摄 (S5KJN1 / Rear)", @"前摄 (OV32D40 / Front)"]];
    [self.camPick setTarget:self];
    [self.camPick setAction:@selector(pickCamera:)];
    [v addSubview:self.camPick];

    [self makeSliderMin:-2.0 max:2.0 val:self.t.exposureEv/1000.0 tag:1 y:400 super:v label:@"曝光 EV" key:@"ev"];
    [self makeSliderMin:0.25 max:4.0 val:self.t.contrast/1000.0 tag:2 y:360 super:v label:@"对比度" key:@"contrast"];
    [self makeSliderMin:0.0 max:4.0 val:self.t.saturation/1000.0 tag:3 y:320 super:v label:@"饱和度" key:@"sat"];
    [self makeSliderMin:0 max:127 val:self.t.blackLevel/1000.0 tag:4 y:280 super:v label:@"黑电平" key:@"black"];
    [self makeSliderMin:128 max:255 val:self.t.whiteLevel/1000.0 tag:5 y:240 super:v label:@"白电平" key:@"white"];
    [self makeSliderMin:-1.0 max:1.0 val:self.t.wbBalance/1000.0 tag:6 y:200 super:v label:@"白平衡 蓝↔红" key:@"wbBal"];
    [self makeSliderMin:-1.0 max:1.0 val:self.t.wbGreenRed/1000.0 tag:7 y:160 super:v label:@"白平衡 绿↔红" key:@"wbGR"];

    self.wbAutoBtn = [NSButton checkboxWithTitle:@"自动白平衡 (AWB)" target:self action:@selector(toggle:)];
    self.wbAutoBtn.frame = NSMakeRect(20, 125, 200, 20);
    [v addSubview:self.wbAutoBtn];
    self.flipBtn = [NSButton checkboxWithTitle:@"水平镜像 (ISP)" target:self action:@selector(toggle:)];
    self.flipBtn.frame = NSMakeRect(220, 125, 160, 20);
    [v addSubview:self.flipBtn];
    self.rearFlipBtn = [NSButton checkboxWithTitle:@"后摄垂直翻转 (默认)" target:self action:@selector(toggle:)];
    self.rearFlipBtn.frame = NSMakeRect(380, 125, 170, 20);
    [v addSubview:self.rearFlipBtn];

    NSButton *save = [NSButton buttonWithTitle:@"保存为默认参数" target:self action:@selector(saveDefaults:)];
    save.frame = NSMakeRect(20, 70, 160, 32);
    [v addSubview:save];
    NSButton *load = [NSButton buttonWithTitle:@"加载默认参数" target:self action:@selector(loadDefaults:)];
    load.frame = NSMakeRect(190, 70, 140, 32);
    [v addSubview:load];
    NSButton *reset = [NSButton buttonWithTitle:@"恢复出厂默认" target:self action:@selector(reset:)];
    reset.frame = NSMakeRect(340, 70, 140, 32);
    [v addSubview:reset];

    NSTextField *hint = [NSTextField wrappingLabelWithString:@"通过 sysctl 实时控制内核 ISP 调参（main 方案）。双摄由 Virtual UVC 暴露给系统相机；此处可保存/恢复默认参数。保存位置：~/Library/Preferences/org.liuqin.camera.plist"];
    hint.frame = NSMakeRect(20, 15, 520, 40);
    hint.textColor = [NSColor secondaryLabelColor];
    [v addSubview:hint];

    [self syncUI];
    [self.win center];
    [self.win makeKeyAndOrderFront:nil];
    [NSApp activateIgnoringOtherApps:YES];
}
- (BOOL)applicationShouldTerminateAfterLastWindowClosed:(NSApplication *)s { return YES; }
@end

int main(int argc, const char * argv[]) {
    @autoreleasepool {
        NSApplication *app = [NSApplication sharedApplication];
        AppDelegate *d = [AppDelegate new];
        app.delegate = d;
        [app run];
    }
    return 0;
}
