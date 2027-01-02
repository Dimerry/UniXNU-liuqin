// SPDX-License-Identifier: BSD-2-Clause-Patent
// Copyright (c) 2026 Leo Zhang; Copyright (c) 2026 AloneAtWar / ShengPenDock contributors; Copyright (c) 2026-2027, UniXNU contributors.
// Pairs Xiaomi's pen: when one is put on the tablet's side that was not paired here, macOS asks whether to connect it, as Android does. System
// Settings lists only some of the Bluetooth LE devices that macOS hears; a program hears them all.
//   unixnu-pen-pair          the login's job: waits for a pen and asks
//   unixnu-pen-pair pair     pairs the pen on the side now, without a question; what happens goes to the terminal
//   unixnu-pen-pair forget   asks about every pen again
//
// CoreBluetooth's pairing agent is not public. Which calls pair a pen on macOS 27.3, and their order, are those of
// AloneAtWar/ShengPenDock 7a764305 (src/sheng-pen-dock.m) by way of lenzhang/UniXNU-xiaomipad8pro c065d760 (tooling/native/piano-pen-pair,
// PenRun.h), both BSD-2-Clause-Patent. Each call's shape is looked at before its use. bluetoothd makes the connection, the encryption and
// the bond. Logged are steps, error domains and codes, never an address.
#import <CoreBluetooth/CoreBluetooth.h>
#import <Foundation/Foundation.h>
#import <objc/message.h>
#import <objc/runtime.h>
#include <stdarg.h>
#include <sys/sysctl.h>
#include "PenPolicy.h"

static NSString *const kDomain = @"org.unixnu.pen", *const kKnown = @"KnownPens";
enum { kLookSeconds = 4, kRadioSeconds = 20, kScanSeconds = 60, kConnectSeconds = 15, kPairSeconds = 60, kHidSeconds = 30, kTries = 3 };

static void say(NSString *format, ...) NS_FORMAT_FUNCTION(1, 2);
static void say(NSString *format, ...) {
    va_list list;
    va_start(list, format);
    NSString *text = [[NSString alloc] initWithFormat:format arguments:list];
    va_end(list);
    NSLog(@"%@", text);     // the system's log, and the terminal
}
static NSTimeInterval uptime(void) { return NSProcessInfo.processInfo.systemUptime; }
static bool chinese(void) { return [NSLocale.preferredLanguages.firstObject hasPrefix:@"zh"]; }

static bool readSide(PenSide *side) {
    char text[128] = "";
    size_t size = sizeof text - 1;
    return !sysctlbyname("kern.unixnu_pen_address", text, &size, NULL, 0) && pen_side(text, side);
}

// The pens not to ask about, by address, in the user's own preferences.
static NSUserDefaults *settings(void) { return [[NSUserDefaults alloc] initWithSuiteName:kDomain]; }
static NSString *keyOf(uint64_t address) { return [NSString stringWithFormat:@"%012llx", (unsigned long long)address]; }
static bool isKnown(uint64_t address) { return [[settings() stringArrayForKey:kKnown] containsObject:keyOf(address)]; }
static void remember(uint64_t address) {
    if (!address || isKnown(address)) return;
    NSUserDefaults *store = settings();
    [store setObject:[[store stringArrayForKey:kKnown] ?: @[] arrayByAddingObject:keyOf(address)] forKey:kKnown];
    [store synchronize];    // `pair` ends right after
}

// ---- CoreBluetooth's private part ----

// SHAPE: the first letters of the return type and of every argument, self and _cmd included.
static bool shaped(Class class, NSString *selector, const char *shape) {
    const Method method = class_getInstanceMethod(class, NSSelectorFromString(selector));
    if (!method || method_getNumberOfArguments(method) + 1 != strlen(shape)) return false;
    char type[64];
    method_getReturnType(method, type, sizeof type);
    if (type[0] != shape[0]) return false;
    for (unsigned i = 0; shape[i + 1]; ++i) {
        method_getArgumentType(method, i, type, sizeof type);
        if (type[0] != shape[i + 1]) return false;
    }
    return true;
}
static Class agentClass(void) { return NSClassFromString(@"CBPairingAgent"); }
static bool agentUsable(CBCentralManager *central) {
    Class class = agentClass();
    return class && shaped(object_getClass(central), @"sharedPairingAgent", "@@:") && shaped(class, @"setDelegate:", "v@:@") &&
           shaped(class, @"pairPeer:", "v@:@") && shaped(class, @"isPeerPaired:", "B@:@") &&
           shaped(class, @"respondToPairingRequest:type:accept:data:", "v@:@qB@");
}
static void agentSend(id agent, NSString *selector, id argument) {
    ((void (*)(id, SEL, id))objc_msgSend)(agent, NSSelectorFromString(selector), argument);
}
static uint64_t addressOf(CBCentralManager *central, CBPeripheral *peripheral) {
    if (!shaped(object_getClass(central), @"retrieveAddressForPeripheral:", "@@:@")) return 0;
    id raw = ((id (*)(id, SEL, id))objc_msgSend)(central, NSSelectorFromString(@"retrieveAddressForPeripheral:"), peripheral);
    if ([raw isKindOfClass:NSString.class]) return pen_address_text(((NSString *)raw).UTF8String);
    return [raw isKindOfClass:NSData.class] && ((NSData *)raw).length == 6 ? pen_address(((NSData *)raw).bytes) : 0;
}

// ---- one try, all on the main queue, by a clock and CoreBluetooth's callbacks; every phase has an end ----

typedef enum { kRadio, kScan, kConnect, kPair, kHid, kOver } Phase;
@interface PenTry : NSObject <CBCentralManagerDelegate>
- (instancetype)initWithAddress:(uint64_t)address then:(void (^)(PenEnd end))then;
@end

@implementation PenTry {
    uint64_t wanted;
    void (^ended)(PenEnd);
    Phase phase;
    NSTimeInterval began, due, resume;
    unsigned tries;
    bool scanning, connected, handed;
    CBCentralManager *central;
    CBPeripheral *peer;
    id agent;
    NSMutableDictionary<NSUUID *, CBPeripheral *> *maybe;
    dispatch_source_t clock;
}

- (instancetype)initWithAddress:(uint64_t)address then:(void (^)(PenEnd))then {
    if (!(self = [super init])) return nil;
    wanted = address;
    ended = [then copy];
    maybe = [NSMutableDictionary dictionary];
    [self enter:kRadio limit:kRadioSeconds];
    central = [[CBCentralManager alloc] initWithDelegate:self queue:nil options:@{CBCentralManagerOptionShowPowerAlertKey: @NO}];
    clock = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, dispatch_get_main_queue());
    dispatch_source_set_timer(clock, DISPATCH_TIME_NOW, NSEC_PER_SEC / 2, NSEC_PER_SEC / 10);
    __weak PenTry *weak = self;
    dispatch_source_set_event_handler(clock, ^{ [weak tick]; });
    dispatch_resume(clock);
    return self;
}

- (void)enter:(Phase)next limit:(NSTimeInterval)limit {
    static const char *const names[] = {"radio", "scan", "connect", "pair", "hid", "over"};
    phase = next;
    began = uptime();
    due = began + limit;
    say(@"pen: %s, try %u", names[next], tries);
}

- (void)end:(PenEnd)end {
    if (phase == kOver) return;
    phase = kOver;
    say(@"pen: ends with %s", pen_end_name(end));
    dispatch_source_cancel(clock);
    if (agent) agentSend(agent, @"setDelegate:", nil);
    agent = nil;
    if (central.state == CBManagerStatePoweredOn) {
        if (scanning) [central stopScan];
        if (peer) [central cancelPeripheralConnection:peer];   // this program's hold on the link; the system keeps its own
    }
    central.delegate = nil;
    void (^then)(PenEnd) = ended;
    ended = nil;
    if (then) dispatch_async(dispatch_get_main_queue(), ^{ then(end); });
}

- (void)tick {
    PenSide side;
    if (phase != kOver && readSide(&side) && side.connected) {
        [self end:kEndDone];
        return;
    }
    const NSTimeInterval now = uptime();
    switch (phase) {
    case kRadio:
        if (now > due) [self end:kEndOff];
        break;
    case kScan:
        if (now > due) [self end:connected ? kEndPairing : tries ? kEndConnection : kEndNotHeard];
        else if (!scanning && now >= resume) [self scan];
        else if (scanning && pen_takes_maybe((unsigned)maybe.count, now - began)) {
            say(@"pen: by its name and nearness");
            [self connect:maybe.allValues.firstObject];
        }
        break;
    case kConnect:
        if (now > due) [self lost:nil];
        break;
    case kPair:
        if (now > due) [self end:kEndPairing];
        break;
    case kHid:
        if (now > due) [self end:kEndPaired];
        else if (!handed && now - began > kHidSeconds / 2) {
            handed = true;      // the bond is bluetoothd's: it takes the pen's next connection by itself
            [central cancelPeripheralConnection:peer];
        }
        break;
    case kOver:
        break;
    }
}

- (void)scan {
    scanning = true;
    [central scanForPeripheralsWithServices:nil options:@{CBCentralManagerScanOptionAllowDuplicatesKey: @YES}];
    // A pen that is connected already does not advertise.
    for (CBPeripheral *p in [central retrieveConnectedPeripheralsWithServices:@[[CBUUID UUIDWithString:@"1812"], [CBUUID UUIDWithString:@"180F"]]])
        if (phase == kScan && pen_same(wanted, addressOf(central, p))) [self connect:p];
}

- (void)centralManagerDidUpdateState:(CBCentralManager *)manager {
    if (phase == kOver) return;
    say(@"pen: Bluetooth state %ld, authorization %ld", (long)manager.state, (long)CBManager.authorization);
    if (manager.state == CBManagerStateUnauthorized) [self end:kEndDenied];
    else if (manager.state == CBManagerStatePoweredOn) {
        if (phase != kRadio) return;
        if (agentUsable(manager)) [self enter:kScan limit:kScanSeconds];
        else [self end:kEndNoCalls];
    } else if (phase != kRadio) [self end:kEndOff];    // off while it was at work
}

- (void)centralManager:(CBCentralManager *)manager didDiscoverPeripheral:(CBPeripheral *)p
     advertisementData:(NSDictionary<NSString *, id> *)data RSSI:(NSNumber *)rssi {
    (void)manager;
    if (phase != kScan) return;
    NSString *name = data[CBAdvertisementDataLocalNameKey] ?: p.name;
    switch (pen_match(wanted, addressOf(central, p), name.UTF8String, rssi.intValue)) {
    case kPenYes:
        say(@"pen: by its address, named as a pen %d", pen_named(name.UTF8String));
        [self connect:p];
        break;
    case kPenMaybe:
        if (!maybe[p.identifier]) say(@"pen: one by name, %d dBm", rssi.intValue);
        maybe[p.identifier] = p;
        break;
    case kPenNo:
        break;
    }
}

- (void)connect:(CBPeripheral *)p {
    [central stopScan];
    scanning = false;
    peer = p;
    ++tries;
    [self enter:kConnect limit:kConnectSeconds];
    [central connectPeripheral:p options:nil];
}

- (void)lost:(NSError *)error {
    say(@"pen: connection lost, %@ %ld", error.domain ?: @"none", (long)error.code);
    if (peer) [central cancelPeripheralConnection:peer];
    peer = nil;
    if (tries >= kTries) {
        [self end:connected ? kEndPairing : kEndConnection];
        return;
    }
    [maybe removeAllObjects];
    resume = uptime() + 2;      // the pen advertises again after a moment
    [self enter:kScan limit:kScanSeconds];
}

- (void)centralManager:(CBCentralManager *)manager didConnectPeripheral:(CBPeripheral *)p {
    if (p != peer || phase != kConnect) return;
    connected = true;
    [self enter:kPair limit:kPairSeconds];
    agent = ((id (*)(id, SEL))objc_msgSend)(manager, NSSelectorFromString(@"sharedPairingAgent"));
    if (![agent isKindOfClass:agentClass()]) {
        agent = nil;
        [self end:kEndNoCalls];
        return;
    }
    if (((BOOL (*)(id, SEL, id))objc_msgSend)(agent, NSSelectorFromString(@"isPeerPaired:"), p)) {
        say(@"pen: paired already");
        [self enter:kHid limit:kHidSeconds];
        return;
    }
    agentSend(agent, @"setDelegate:", self);
    agentSend(agent, @"pairPeer:", p);
}

- (void)centralManager:(CBCentralManager *)manager didFailToConnectPeripheral:(CBPeripheral *)p error:(NSError *)error {
    (void)manager;
    if (p == peer && phase == kConnect) [self lost:error];
}
- (void)centralManager:(CBCentralManager *)manager didDisconnectPeripheral:(CBPeripheral *)p error:(NSError *)error {
    (void)manager;
    if (p == peer && (phase == kConnect || phase == kPair)) [self lost:error];
}

// The agent's delegate. Only the plain question (type 0) about this pen gets a yes: a code to compare or type is macOS's own to handle.
- (bool)isPeer:(id)other {
    return peer && [other respondsToSelector:@selector(identifier)] && [[other valueForKey:@"identifier"] isEqual:peer.identifier];
}
- (void)pairingAgent:(id)a peerDidRequestPairing:(id)other type:(NSInteger)type passkey:(id)passkey {
    (void)passkey;
    if (a != agent || phase != kPair || ![self isPeer:other]) return;
    say(@"pen: macOS asks about the pairing, type %ld", (long)type);
    ((void (*)(id, SEL, id, NSInteger, BOOL, id))objc_msgSend)(a, NSSelectorFromString(@"respondToPairingRequest:type:accept:data:"), other,
                                                               type, type == 0, @{});
}
- (void)pairingAgent:(id)a peerDidCompletePairing:(id)other {
    if (a == agent && phase == kPair && [self isPeer:other]) [self enter:kHid limit:kHidSeconds];
}
- (void)pairingAgent:(id)a peerDidFailToCompletePairing:(id)other error:(NSError *)error {
    if (a != agent || phase != kPair || ![self isPeer:other]) return;
    say(@"pen: not paired, %@ %ld", error.domain ?: @"none", (long)error.code);
    [self end:kEndPairing];
}
@end

// ---- the questions ----

// 0 the default button, 1 the alternate, 2 the other, 3 no answer. Not on the main queue: it waits.
static CFOptionFlags ask(NSString *title, NSString *text, NSString *yes, NSString *no, NSString *never, NSTimeInterval seconds) {
    NSMutableDictionary *what = [@{(__bridge NSString *)kCFUserNotificationAlertHeaderKey: title,
                                   (__bridge NSString *)kCFUserNotificationAlertMessageKey: text,
                                   (__bridge NSString *)kCFUserNotificationDefaultButtonTitleKey: yes} mutableCopy];
    if (no) what[(__bridge NSString *)kCFUserNotificationAlternateButtonTitleKey] = no;
    if (never) what[(__bridge NSString *)kCFUserNotificationOtherButtonTitleKey] = never;
    SInt32 error = 0;
    CFOptionFlags answer = kCFUserNotificationCancelResponse;
    CFUserNotificationRef note = CFUserNotificationCreate(NULL, seconds, kCFUserNotificationNoteAlertLevel, &error, (__bridge CFDictionaryRef)what);
    if (!note) return answer;
    if (error || CFUserNotificationReceiveResponse(note, seconds, &answer)) {
        CFUserNotificationCancel(note);
        answer = kCFUserNotificationCancelResponse;
    }
    CFRelease(note);
    return answer & 3;
}

static PenTry *running;
static bool asking;

static void tryPen(uint64_t address) {
    running = [[PenTry alloc] initWithAddress:address then:^(PenEnd end) {
        running = nil;
        if (end == kEndDone || end == kEndPaired) remember(address);
        const bool zh = chinese(), again = end != kEndDone && end != kEndPaired && end != kEndNoCalls && end != kEndDenied;
        asking = true;
        dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
            const CFOptionFlags answer = ask(zh ? @"触控笔" : @"Pen", @(pen_end_text(end, zh)), again ? (zh ? @"再试一次" : @"Try Again") : (zh ? @"好" : @"OK"),
                                             again ? (zh ? @"取消" : @"Cancel") : nil, nil, 120);
            dispatch_async(dispatch_get_main_queue(), ^{
                asking = false;
                if (again && answer == kCFUserNotificationDefaultResponse) tryPen(address);
            });
        });
    }];
}

static void look(void) {
    static PenAsk state;
    PenSide side;
    if (running || asking || !readSide(&side)) return;
    if (!pen_asks(&state, side, isKnown(side.address))) return;
    asking = true;
    const bool zh = chinese();
    const uint64_t address = side.address;
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
        const CFOptionFlags answer = ask(zh ? @"要连接这支触控笔吗？" : @"Connect this pen?",
            zh ? @"写字不需要连接；连接以后，笔的两个侧键才能用。笔和安卓的配对可能会失效，回到安卓时要重新连接。"
               : @"Writing works without it; the two side buttons need it. The pen's pairing with Android may end and has to be made again there.",
            zh ? @"连接" : @"Connect", zh ? @"以后再说" : @"Not Now", zh ? @"不再询问" : @"Don't Ask Again", 120);
        dispatch_async(dispatch_get_main_queue(), ^{
            asking = false;
            if (answer == kCFUserNotificationDefaultResponse) tryPen(address);
            else if (answer == kCFUserNotificationOtherResponse) remember(address);
        });
    });
}

int main(int argc, const char *argv[]) {
    @autoreleasepool {
        const char *verb = argc == 2 ? argv[1] : "";
        if (argc > 2 || (argc == 2 && strcmp(verb, "pair") && strcmp(verb, "forget"))) {
            fputs("usage: unixnu-pen-pair [pair | forget]\n", stderr);
            return 2;
        }
        if (!strcmp(verb, "forget")) {
            NSUserDefaults *store = settings();
            [store removeObjectForKey:kKnown];
            [store synchronize];
            return 0;
        }
        if (!strcmp(verb, "pair")) {
            PenSide side;
            if (!readSide(&side) || !side.address) {
                puts(chinese() ? "没有读到吸在侧边的笔。把笔吸好，等半分钟再试。" : "No pen on the tablet's side was read. Put it there and try again in half a minute.");
                return 1;
            }
            const uint64_t address = side.address;
            running = [[PenTry alloc] initWithAddress:address then:^(PenEnd end) {
                const bool good = end == kEndDone || end == kEndPaired;
                if (good) remember(address);
                puts(pen_end_text(end, chinese()));
                exit(good ? 0 : 1);
            }];
        } else {
            static dispatch_source_t clock;
            clock = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, dispatch_get_main_queue());
            dispatch_source_set_timer(clock, DISPATCH_TIME_NOW, kLookSeconds * NSEC_PER_SEC, NSEC_PER_SEC);
            dispatch_source_set_event_handler(clock, ^{ look(); });
            dispatch_resume(clock);
        }
    }
    dispatch_main();
}
