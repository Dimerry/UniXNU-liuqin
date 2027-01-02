// SPDX-License-Identifier: BSD-2-Clause-Patent
// Copyright (c) 2026 Leo Zhang; Copyright (c) 2026, UniXNU contributors.
// The pen from the controller's 14 bytes to the NXEventExt in the HID report. The tracker's cases are those of yzddmr6/onepluspad-2pro-macos,
// drivers/board/erhai/touch/tests/pen-events.cpp.
#include "MockHid.h"
#include "../LiuqinPen.cpp"
#include "../TouchReload.h"
#include <cmath>
#include <cstddef>
#include <cstdlib>
using namespace liuqinpen;

extern "C" {
volatile uint32_t native_legacy_turned = 1;
volatile uint32_t native_touch_rot = 0;
static unsigned activity;
void native_hid_pen_activity(void) {++activity;}
volatile uint32_t native_legacy_panel_off;
static bool docked;
bool sheng_battery_pen_docked(void) {return docked;}
static std::vector<PenKey> typed;
void native_hid_key(uint8_t modifiers, uint8_t usage) {typed.push_back({modifiers, usage});}
}
static unsigned checks;
static void expect(const std::string &got, const char *want, int line) {
    if (got != want) {std::fprintf(stderr, "line %d: %s, not %s\n", line, got.c_str(), want); std::exit(1);}
    ++checks;
}
#define CHECK(x) do {if (!(x)) {std::fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); std::exit(1);} ++checks;} while (0)

static float asFloat(uint32_t bits) {float f; std::memcpy(&f, &bits, sizeof f); return f;}
static void block(uint8_t *p, unsigned x, unsigned y, unsigned pressure, int tiltX, int tiltY, unsigned distance, unsigned buttons) {
    const uint8_t bytes[kBytes] = {1, uint8_t(x >> 8), uint8_t(x), uint8_t(y >> 8), uint8_t(y), uint8_t(pressure >> 8), uint8_t(pressure),
                                   uint8_t(tiltX), uint8_t(tiltY), uint8_t(distance >> 8), uint8_t(distance), uint8_t(buttons), 90, 0};
    std::memcpy(p, bytes, kBytes);
    uint8_t sum = 0;
    for (unsigned i = 0; i < kBytes - 1; ++i) sum = uint8_t(sum + p[i]);
    p[kBytes - 1] = uint8_t(-sum);
}

struct Rig {
    PenTracker tracker;
    std::vector<PenEvent> events;
    uint64_t now = 100000;
    void frame(int32_t x, int32_t y, int32_t pressure, uint8_t buttons = 0, uint32_t clickMs = 500) {
        now += 4;
        PenSample s;
        s.x = x; s.y = y; s.pressure = pressure; s.flags = uint8_t((pressure ? kTip : 0) | buttons);
        tracker.frame(s, now, clickMs, [this](const PenEvent &e) {events.push_back(e);});
    }
    bool leave() {return tracker.leave([this](const PenEvent &e) {events.push_back(e);});}
    void tap(int32_t x, int32_t y, uint8_t buttons = 0) {frame(x, y, 3000, buttons); frame(x, y, 0, buttons);}
    std::string kinds() {
        std::string out;
        for (const PenEvent &e : events) out += (e.right ? "ELmDGU" : "ELmdgu")[e.kind];
        events.clear();
        return out;
    }
};

static void checkDecode() {
    uint8_t p[kBytes];
    PenSample s;
    block(p, 9000, 14400, 4095, -20, 30, 0, 3);
    CHECK(sumsToZero(p) && decode(p, kPanelW, kPanelH, s) == PenDecode::Sample);
    CHECK(s.x == 9000 && s.y == 14400 && s.pressure == 4095 && s.tiltX == -20 && s.tiltY == 30);
    CHECK(s.flags == (kTip | kBarrel | kEraser));
    block(p, 0, 0, 0, 90, -90, 7, 0);   // hovering
    CHECK(decode(p, kPanelW, kPanelH, s) == PenDecode::Sample && !s.flags && !s.x && !s.y && s.tiltX == 60 && s.tiltY == -60);
    block(p, kPanelW, kPanelH, 1, 0, 0, 0, 0);
    CHECK(decode(p, kPanelW, kPanelH, s) == PenDecode::Sample && s.x == kPanelW - 1 && s.y == kPanelH - 1);
    block(p, 1800, 1440, 1, 0, 0, 0, 0);   // a firmware that counts whole pixels
    CHECK(decode(p, 1800, 2880, s) == PenDecode::Sample && s.x == kPanelW - 1 && std::abs(s.y - kPanelH / 2) <= 10);
    block(p, kPanelW + 1, 5, 1, 0, 0, 0, 0);
    CHECK(decode(p, kPanelW, kPanelH, s) == PenDecode::Ignore);
    block(p, 5, 5, 4096, 0, 0, 0, 0);
    CHECK(decode(p, kPanelW, kPanelH, s) == PenDecode::Ignore && decode(p, 0, 0, s) == PenDecode::Ignore);
    block(p, 5, 5, 0, 0, 0, 0, 0);
    CHECK(decode(p, kPanelW, kPanelH, s) == PenDecode::Release);
    p[0] = 0xff; CHECK(decode(p, kPanelW, kPanelH, s) == PenDecode::Release);
    p[0] = 0xf0; CHECK(decode(p, kPanelW, kPanelH, s) == PenDecode::Ignore);
    p[0] = 0; CHECK(decode(p, kPanelW, kPanelH, s) == PenDecode::Ignore);
    // The picture's corners, as NativeHidInput.cpp turns a finger: x is the row, y counts from the last column.
    s = {}; s.x = 0; s.y = 0; s.tiltX = 10; s.tiltY = 20;
    PenSample t = turn(s, true);
    CHECK(t.x == 0 && t.y == kPanelW - 1 && t.tiltX == 20 && t.tiltY == -10);
    {
        PenSample q; q.x = 5; q.y = 7; q.tiltX = 10; q.tiltY = 20;
        const int want[4][2] = {{10, 20}, {-20, 10}, {-10, -20}, {20, -10}};
        for (uint32_t i = 0; i < 4; ++i) {
            const PenSample r = turnTilt(q, i * 90);
            CHECK(r.tiltX == want[i][0] && r.tiltY == want[i][1] && r.x == 5 && r.y == 7);
        }
    }
    s.x = kPanelW - 1; s.y = kPanelH - 1; t = turn(s, true);
    CHECK(t.x == kPanelH - 1 && t.y == 0);
    t = turn(s, false);
    CHECK(t.x == s.x && t.y == s.y && t.tiltX == 10);
}

// Where the two keys are, for the shapes a pen's report map may have.
static void checkButtons() {
    PenKeys k;
    // A keyboard of the boot kind with a number: modifiers, one spare byte, lights, six places.
    const uint8_t boot[] = {0x05, 1, 0x09, 6, 0xa1, 1, 0x85, 1, 0x05, 7, 0x19, 0xe0, 0x29, 0xe7, 0x15, 0, 0x25, 1, 0x75, 1, 0x95, 8, 0x81, 2,
                            0x95, 1, 0x75, 8, 0x81, 3, 0x95, 5, 0x75, 1, 0x05, 8, 0x19, 1, 0x29, 5, 0x91, 2, 0x95, 1, 0x75, 3, 0x91, 3,
                            0x95, 6, 0x75, 8, 0x15, 0, 0x25, 0x65, 0x05, 7, 0x19, 0, 0x29, 0x65, 0x81, 0, 0xc0};
    CHECK(k.parse(boot, sizeof boot));
    const uint8_t lower[] = {1, 0, 0, 0x4e, 0, 0, 0, 0, 0}, both[] = {1, 0, 0, 0x4b, 0, 0x4e, 0, 0, 0}, none[] = {1, 0, 0, 0, 0, 0, 0, 0, 0};
    CHECK(k.report(lower, sizeof lower) && k.held() == kLowerButton);
    CHECK(k.report(both, sizeof both) && k.held() == (kLowerButton | kUpperButton));
    const uint8_t other[] = {2, 0x4e}, modifiers[] = {1, 0x4e, 0x4b, 0, 0, 0, 0, 0, 0};
    CHECK(!k.report(other, sizeof other) && k.held() == (kLowerButton | kUpperButton));   // another report says nothing of the keys
    CHECK(k.report(modifiers, sizeof modifiers) && !k.held());
    CHECK(k.report(both, sizeof both) && k.report(none, sizeof none) && !k.held());
    CHECK(k.report(both, sizeof both) && k.report(both, 3) && !k.held());                 // a short one
    CHECK(!k.report(nullptr, 0));
    // The Focus Pen's: report 2, one byte; a force of 16 bits in report 5 before it.
    const uint8_t focus[] = {0x05, 0x0d, 0x09, 2, 0xa1, 1, 0x85, 5, 0x09, 0x30, 0x15, 0, 0x26, 0xff, 0x1f, 0x75, 16, 0x95, 1, 0x81, 2, 0xc0,
                             0x05, 1, 0x09, 6, 0xa1, 1, 0x85, 2, 0x05, 7, 0x19, 0, 0x29, 0x70, 0x15, 0, 0x25, 0x70, 0x75, 8, 0x95, 1, 0x81, 0, 0xc0};
    const uint8_t up[] = {2, 0x4b}, force[] = {5, 0x4e, 0x4b}, loose[] = {2, 0};
    CHECK(k.parse(focus, sizeof focus) && k.report(up, 2) && k.held() == kUpperButton && !k.report(force, 3) && k.report(loose, 2) && !k.held());
    // No numbers, and the two keys by name: places that hold 1 or 2, then a bit each.
    const uint8_t named[] = {0x05, 7, 0x09, 0x4b, 0x09, 0x4e, 0x15, 1, 0x25, 2, 0x75, 8, 0x95, 1, 0x81, 0};
    const uint8_t one[] = {1}, two[] = {2}, three[] = {3};
    CHECK(k.parse(named, sizeof named) && k.report(one, 1) && k.held() == kUpperButton && k.report(two, 1) && k.held() == kLowerButton);
    CHECK(k.report(three, 1) && !k.held());
    const uint8_t bits[] = {0x05, 7, 0x09, 0x4b, 0x09, 0x4e, 0x15, 0, 0x25, 1, 0x75, 1, 0x95, 2, 0x81, 2, 0x95, 6, 0x81, 3};
    CHECK(k.parse(bits, sizeof bits) && k.report(one, 1) && k.held() == kUpperButton && k.report(three, 1) && k.held() == 3);
    const uint8_t wide[] = {0xa4, 0x05, 9, 0xb4, 0x1b, 0x4b, 0, 7, 0, 0x2b, 0x4e, 0, 7, 0, 0x15, 0, 0x25, 1, 0x75, 1, 0x95, 8, 0x81, 2};   // whole usages, a push and a pop
    const uint8_t nine[] = {9};
    CHECK(k.parse(wide, sizeof wide) && k.report(nine, 1) && k.held() == 3);
    // Not a pen's: a mouse, one key alone, a constant, an output, no map, and every one of them cut short.
    const uint8_t mouse[] = {0x05, 9, 0x19, 1, 0x29, 0x60, 0x75, 1, 0x95, 0x60, 0x81, 2};
    const uint8_t alone[] = {0x05, 7, 0x09, 0x4b, 0x75, 8, 0x95, 1, 0x81, 0}, fixed[] = {0x05, 7, 0x19, 0, 0x29, 0x65, 0x75, 8, 0x95, 1, 0x81, 1};
    const uint8_t output[] = {0x05, 7, 0x19, 0, 0x29, 0x65, 0x75, 8, 0x95, 1, 0x91, 0}, pop[] = {0xb4};
    CHECK(!k.parse(mouse, sizeof mouse) && !k.parse(alone, sizeof alone) && !k.parse(fixed, sizeof fixed) && !k.parse(output, sizeof output));
    CHECK(!k.parse(pop, 1) && !k.parse(nullptr, 9) && !k.report(up, 2) && !k.held());
    std::srand(1);
    for (unsigned i = 0; i < 20000; ++i) {   // a damaged map or report: nothing outside is read (the sanitizers look)
        std::vector<uint8_t> map(boot, boot + sizeof boot);
        for (unsigned n = 0; n < 3; ++n) map[size_t(std::rand()) % map.size()] = uint8_t(std::rand());
        map.resize(size_t(std::rand()) % (map.size() + 1));
        PenKeys any;
        any.parse(map.data(), map.size());
        std::vector<uint8_t> r(size_t(std::rand()) % 12, uint8_t(std::rand()));
        any.report(r.data(), r.size());
    }
    ++checks;
    CHECK(penProduct(0x1915, 0x4d81) && penProduct(0x1915, 0xeaea) && penProduct(0x22, 0x4d80) && !penProduct(0x22, 0x5081) && !penProduct(0x05ac, 0x4d81));
}

static void checkTracker() {
    {
        Rig r;
        r.frame(1000, 2000, 0); r.frame(1010, 2010, 1); r.frame(2000, 2100, 4095); r.frame(2010, 2110, 0);
        const std::vector<PenEvent> e = r.events;
        CHECK(r.kinds() == "Emdgu" && r.leave() && r.kinds() == "L" && !r.leave());
        CHECK(e[2].clicks == 1 && e[3].press == e[2].press && e[4].press == e[2].press && !e[4].clicks && !e[4].sample.pressure);
    }
    {
        Rig r;
        r.tap(5000, 5000); r.leave(); r.tap(5000 + kTapSlop, 5000 - kTapSlop);
        CHECK(r.events[1].clicks == 1 && r.events[5].clicks == 2 && r.events[6].clicks == 2 && r.events[5].press != r.events[1].press);
        r.kinds(); r.tap(5000 + 2 * kTapSlop + 1, 5000 - kTapSlop);
        CHECK(r.events[0].clicks == 1);
        r.now += 500; r.kinds(); r.tap(5000 + 2 * kTapSlop + 1, 5000 - kTapSlop);
        CHECK(r.events[0].clicks == 1);
        r.kinds(); r.tap(9000, 9000, kEraser);
        CHECK(r.kinds() == "LEdu");
    }
    {
        Rig r;
        r.frame(100, 100, 0, kBarrel); r.frame(100, 100, 50, kBarrel); r.frame(200, 100, 50); r.frame(200, 100, 0);
        CHECK(r.kinds() == "EmDGU");
    }
    {   // the button above the glass is a right click by itself, and one press of it is one click
        Rig r;
        r.frame(100, 100, 0); r.frame(100, 100, 0, kBarrel); r.frame(100, 100, 0, kBarrel); r.frame(100, 100, 0); r.frame(100, 100, 0);
        CHECK(r.events[2].clicks == 1 && r.events[2].press == r.events[4].press && r.kinds() == "EmDGUm");
        r.frame(100, 100, 0, kBarrel); r.frame(100, 100, 50, kBarrel); r.frame(100, 100, 50); r.frame(100, 100, 0);   // the tip follows
        CHECK(r.kinds() == "DGGU");
        r.frame(100, 100, 50, kBarrel); r.frame(100, 100, 0, kBarrel); r.frame(100, 100, 0, kBarrel); r.frame(100, 100, 0);   // a tap with it held
        CHECK(r.kinds() == "DUmm");
        r.frame(100, 100, 50); r.frame(100, 100, 50, kBarrel); r.frame(100, 100, 0, kBarrel); r.frame(100, 100, 0);   // pressed in a stroke
        CHECK(r.kinds() == "dgum");
    }
    {
        Rig r; PenRange range;
        r.frame(100, 100, 50, kBarrel); range.frame(r.now); r.kinds();
        CHECK(!range.expire(r.now + kPenGoneMs - 1) && range.expire(r.now + kPenGoneMs) && !range.expire(r.now + 2 * kPenGoneMs));
        CHECK(r.leave() && r.kinds() == "UL");
    }
    PalmHold palm;
    CHECK(!palm.blocks(false, 1) && palm.blocks(true, 1) && palm.blocks(false, 1) && palm.blocks(false, 2) && !palm.blocks(false, 0) && !palm.blocks(false, 1));
    PenScan scan; scan.wanted = true;
    scan.answered(false); scan.answered(false); scan.answered(true); scan.answered(false); scan.answered(false); CHECK(scan.wanted);
    scan.answered(false); CHECK(!scan.wanted);
    scan = {}; scan.wanted = true;
    scan.loadedForEmptyFrames(); scan.loadedForEmptyFrames(); scan.seen(); scan.loadedForEmptyFrames(); scan.loadedForEmptyFrames(); CHECK(scan.wanted);
    scan.loadedForEmptyFrames(); CHECK(!scan.wanted);
    // A pen that hovers for a minute is no frame without a finger; without counting it the firmware would be loaded every three seconds.
    touch_reload with = {}, without = {};
    const uint8_t idle[6] = {};
    unsigned loads = 0;
    for (unsigned i = 0; i < 60 * 140; ++i) {
        CHECK(touch_reload_frame(&with, idle, 0 + 1) == TouchKeep);
        loads += touch_reload_frame(&without, idle, 0) != TouchKeep;
    }
    CHECK(loads > 1);
    CHECK(tabletTilt(0) == 0 && tabletTilt(45) == 16383 && tabletTilt(-45) == -16384);
    for (uint32_t v = 1; v < uint32_t(kPanelH - 1); ++v) {
        const double error = asFloat(unitFloat(v, kPanelH - 1)) - double(v) / (kPanelH - 1);
        CHECK(error <= 0 && error > -1.0 / (1 << 23));
    }
    CHECK(asFloat(unitFloat(5, 5)) == 1.0f && unitFloat(0, 5) == 0);
}

// The side buttons near the glass, in front of the tracker.
struct SideRig {
    PenSide side; PenTracker tracker; uint64_t now = 100000; uint32_t choices = kPenChoices;
    std::string out;   // of the tracker: events as Rig::kinds, a rubber's in brackets; 0 to 9 clicks; f a finger, | the one that begins
    void frame(int32_t x, int32_t pressure, uint8_t held = 0, uint8_t fresh = 0, unsigned ms = 4) {
        now += ms;
        PenSample s; s.x = x; s.y = 500; s.pressure = pressure; s.flags = pressure ? kTip : 0;
        const PenSide::Out o = side.frame(s, held, fresh, now, choices);
        const auto emit = [this](const PenEvent &e) {
            const std::string c(1, (e.right ? "ELmDGU" : "ELmdgu")[e.kind]);
            out += e.eraser ? "(" + c + ")" : c;
        };
        if (o.away) {tracker.leave(emit); out += '|';}
        if (o.feed) tracker.frame(s, now, 500, emit);
        for (const uint8_t c : o.clicks) if (c) out += char('0' + c);
        int32_t fx, fy;
        if (side.scrolls(fx, fy)) out += 'f';
    }
    std::string take() {std::string o; o.swap(out); return o;}
};
static void checkSide() {
    constexpr uint8_t L = kLowerButton, U = kUpperButton;
    constexpr int32_t far = 100 + 3 * kTapSlop;
    SideRig r;
    r.frame(100, 0); r.frame(100, 0, U); r.frame(100, 0, U); r.frame(100, 0); r.frame(100, 0);
    expect(r.take(), "Emmmm1m", __LINE__);                                                        // a click, once
    r.frame(100, 0, L); r.frame(100, 0); r.frame(100, 0); expect(r.take(), "mDU", __LINE__);
    r.frame(100, 0, U); r.frame(100, 9, U); r.frame(900, 9, U); r.frame(900, 9); r.frame(900, 0);
    expect(r.take(), "mL(E)(d)(g)(g)(u)(L)Em", __LINE__);                                              // the eraser to the tip's lift, and no undo
    r.frame(900, 0); expect(r.take(), "m", __LINE__);
    r.take(); r.frame(100, 0, U); r.frame(100, 0, U, 0, kPenHoldMs); r.frame(100, 0); expect(r.take(), "mL(E)(m)(L)Em", __LINE__);   // it shows before it touches
    r.frame(100, 9); r.frame(300, 9, 0, 0, kPenLateMs); r.frame(350, 9, U); r.frame(400, 9); r.frame(400, 0); expect(r.take(), "dgggu", __LINE__);        // a finger slips while writing
    r.frame(100, 9); r.frame(300, 9, 0, 0, kPenLateMs); r.frame(300, 9, U); r.frame(400, 0, U); r.frame(400, 9, U); r.frame(400, 0); r.frame(400, 0);
    expect(r.take(), "dgguL(E)(d)(u)(L)Emm", __LINE__);
    r = {}; r.frame(100, 0); r.frame(100, 0, L); r.frame(100, 9, L); r.frame(far, 9, L); r.frame(900, 9, L); r.frame(950, 9); r.frame(990, 9); r.frame(990, 0); r.frame(990, 0);
    expect(r.take(), "EmmL|ffEmm", __LINE__);                                                     // scrolls; let go early, nothing more until the lift
    r.frame(100, 0, L); r.frame(100, 9, L); r.frame(110, 9, L); r.frame(110, 0, L); r.frame(110, 0, L); r.frame(110, 0); r.frame(110, 0);
    expect(r.take(), "mDUmm", __LINE__);                                                          // a tap with it held: one right click
    r.frame(100, 9, L); r.frame(100, 9); r.frame(far, 9); r.frame(far, 0); r.frame(far, 0); expect(r.take(), "mm", __LINE__);       // let go, then moved: nothing
    r.frame(100, 9, L); r.frame(far, 9, L); r.take(); r.side.gone(); r.tracker.leave([](const PenEvent &) {}); r.frame(100, 0, L); r.frame(100, 0);
    expect(r.take(), "Emm", __LINE__);                                                            // gone in a scroll: no click afterwards
    r = {}; r.frame(100, 0, U); r.frame(100, 0, U, U, kPenHoldMs); r.frame(100, 0); expect(r.take(), "Emmm1", __LINE__);   // pressed anew between two frames
    // The button after the tip: within a moment of it, or before it moved.
    r = {}; r.frame(100, 0); r.frame(100, 9); r.frame(300, 9); r.frame(350, 9, L); r.frame(360, 9, L); r.frame(900, 9, L); r.frame(950, 9, L); r.frame(950, 0, L); r.frame(950, 0);
    expect(r.take(), "EmdguL|ffEmm", __LINE__);
    r.frame(100, 9); r.frame(110, 9, 0, 0, 5000); r.frame(110, 9, L); r.frame(110, 9); r.frame(110, 0); r.frame(110, 0); expect(r.take(), "dguL|Emm", __LINE__);   // no click of it
    r.frame(100, 9); r.frame(300, 9); r.frame(350, 9, U); r.frame(400, 9); r.frame(400, 0); r.frame(400, 0); expect(r.take(), "dguL(E)(d)(g)(u)(L)Emm", __LINE__);
    r = {}; r.choices = penChoices(ClickNone, HoldRight, ClickNone, ClickNone, HoldNone, ClickNone);
    r.frame(100, 0); r.frame(100, 9, L); r.frame(900, 9, L); r.frame(900, 9); r.frame(900, 0); expect(r.take(), "EmDGGU", __LINE__);
    r.frame(100, 0, U); r.frame(100, 9, U); r.frame(100, 0, U); r.frame(100, 0); expect(r.take(), "mdum", __LINE__);
    CHECK(penChoicesValid(kPenChoices) && kPenChoices == 0x01411523 && !penChoicesValid(kPenChoices | 15) && !penChoicesValid(0x01441523) && !penChoicesValid(0x01311523) && !penChoicesValid(0x02411523));
    for (unsigned c = ClickUndo; c < ClickCount; ++c) CHECK((penKey(PenClick(c)).usage != 0) == (c != ClickRight));
}

// What IOHIDEventDriver needs to send the report's bytes on as an event of page 0xff00, usage 0x17.
static void checkDescriptor(IOHIDDevice *device) {
    IOMemoryDescriptor *d = nullptr;
    CHECK(!device->newReportDescriptor(&d) && d);
    uint32_t page = 0, usage = 0, size = 0, number = 0;
    std::vector<std::pair<uint32_t, uint32_t>> open;   // usage, type
    unsigned inputs = 0;
    for (size_t i = 0; i < d->length;) {
        const uint8_t tag = d->data[i++];
        const unsigned bytes = (tag & 3) == 3 ? 4 : tag & 3;
        uint32_t value = 0;
        for (unsigned j = 0; j < bytes; ++j) value |= uint32_t(d->data[i++]) << (8 * j);
        switch (tag & 0xfc) {
        case 0x04: page = value; break;
        case 0x08: usage = value; break;
        case 0x74: size = value; break;
        case 0x94: number = value; break;
        case 0xa0: open.push_back({usage, value}); break;
        case 0xc0: open.pop_back(); break;
        case 0x80:
            ++inputs;
            CHECK(page == 0xff00 && usage == 0x17 && size == 8 && number == sizeof(NXEventExt) && (value & 0x102) == 0x102);
            CHECK(open.size() == 2 && open[0] == std::make_pair(0x17u, 1u) && open[1] == std::make_pair(0x23u, 0u));
            break;
        }
    }
    CHECK(inputs == 1 && open.empty());
    d->release();
}

static NXEventExt report(size_t i) {
    CHECK(i < reports.size() && reports[i].size() == sizeof(NXEventExt));
    NXEventExt e; std::memcpy(&e, reports[i].data(), sizeof e); return e;
}
static OSObject *settings(uint64_t flags, uint64_t clickNs) {
    auto *d = new OSDictionary;
    d->values["HIDKeyboardGlobalModifiers"] = OSNumber::withNumber(flags, 32);
    d->values["HIDClickTime"] = OSNumber::withNumber(clickNs, 64);
    return d;
}

static void checkDevice() {
    // IOLLEvent.h of IOHIDFamily-2238.120.5.
    CHECK(offsetof(NXEvent, time) == 12 && offsetof(NXEvent, flags) == 20 && offsetof(NXEvent, service_id) == 28 && offsetof(NXEvent, data) == 40);
    const unsigned before = liveObjects;
    uint8_t p[kBytes];
    block(p, 100, 100, 0, 0, 0, 9, 0);
    CHECK(liuqin_pen_frame(p, kPanelW, kPanelH, 1000) && reports.empty());   // no device yet: known to be near all the same
    liuqin_pen_leave();
    auto *pen = static_cast<LiuqinPen *>(liuqin_pen_allocate());
    CHECK(pen->init() && pen->attach(nullptr) && pen->start(nullptr));
    CHECK(pen->boolProperties["SupportsIOFastPath"] && pen->boolProperties["HIDDefaultBehavior"] && pen->boolProperties["Built-In"]);
    CHECK(pen->numberProperties["HIDServiceGlobalModifiersUsage"] == 1);
    checkDescriptor(pen);
    pen->makeChild = [] {
        auto *interface = new IORegistryEntry;
        interface->makeChild = [] {
            auto *service = new IORegistryEntry;
            service->className = "IOHIDEventService"; service->registryEntryID = 0x77;
            service->makeProperty["HIDEventServiceProperties"] = [] {return settings(0x100000, 300000000);};
            return service;
        };
        return interface;
    };
    liuqin_pen_publish(pen);
    block(p, 4500, 7200, 0, 10, 20, 9, 0);
    CHECK(liuqin_pen_frame(p, kPanelW, kPanelH, 2000) && reports.size() == 2);
    NXEventExt e = report(0);
    CHECK(e.payload.type == NX_TABLETPROXIMITY && e.payload.data.proximity.enterProximity && e.payload.data.proximity.pointerType == NX_TABLET_POINTER_PEN);
    CHECK(e.extension.flags == NX_EVENT_EXTENSION_LOCATION_INVALID && e.payload.service_id == 0x77);
    e = report(1);
    CHECK(e.payload.type == NX_MOUSEMOVED && e.payload.data.mouseMove.subType == NX_SUBTYPE_TABLET_POINT && e.payload.flags == 0x100000);
    CHECK(std::fabs(asFloat(uint32_t(e.payload.location.x)) - 0.25f) < 1e-4f && std::fabs(asFloat(uint32_t(e.payload.location.y)) - 0.75f) < 1e-4f);
    CHECK(pen->doubleClickMs() == 300);
    block(p, 4500, 7200, 2048, 10, 20, 0, 0);
    CHECK(liuqin_pen_frame(p, kPanelW, kPanelH, 2010) && reports.size() == 3);
    e = report(2);
    const NXTabletPointData point = e.payload.data.mouse.tablet.point;
    CHECK(e.payload.type == NX_LMOUSEDOWN && e.payload.data.mouse.click == 1 && e.payload.data.mouse.eventNum == 1);
    CHECK(point.pressure == 2048 * 65535 / 4095 && point.buttons == NX_TABLET_BUTTON_PENTIPMASK && e.payload.data.mouse.pressure == point.pressure >> 8);
    CHECK(point.tilt.x == tabletTilt(20) && point.tilt.y == tabletTilt(10));
    block(p, 4600, 7300, 4095, 10, 20, 0, 0);
    CHECK(liuqin_pen_frame(p, kPanelW, kPanelH, 2020));
    e = report(3);
    CHECK(e.payload.type == NX_LMOUSEDRAGGED && e.payload.data.mouseMove.tablet.point.pressure == 65535);
    // An identity frame says nothing; then the frames stop.
    p[0] = 0xf0;
    CHECK(liuqin_pen_frame(p, kPanelW, kPanelH, 2030) && reports.size() == 4 && native_pen_stats[6] == 1);
    CHECK(liuqin_pen_expire(2100) && !liuqin_pen_expire(2120) && reports.size() == 6);
    CHECK(report(4).payload.type == NX_LMOUSEUP && report(5).payload.type == NX_TABLETPROXIMITY && !report(5).payload.data.proximity.enterProximity);
    CHECK(native_pen_stats[5] == 1 && native_pen_stats[9] == 6 && activity == 6 && native_pen_stats[11] == 0 && native_pen_stats[8] == 4095);
    // A pen with its buttons in the frame: held at the down, the lower one scrolls, the upper one is the eraser.
    block(p, 1, 1, 9, 0, 0, 0, 2);
    liuqin_pen_frame(p, kPanelW, kPanelH, 9000);
    CHECK(reports.size() == 8 && report(6).payload.data.proximity.pointerType == NX_TABLET_POINTER_ERASER && report(7).payload.type == NX_LMOUSEDOWN);
    p[0] = 0xff;
    CHECK(!liuqin_pen_frame(p, kPanelW, kPanelH, 9010) && report(8).payload.type == NX_LMOUSEUP && native_pen_stats[4] == 1);
    int fx = 0, fy = 0;
    size_t at = reports.size();
    block(p, 1000, 1000, 9, 0, 0, 0, 1);
    liuqin_pen_frame(p, kPanelW, kPanelH, 9100);
    CHECK(reports.size() == at && !liuqin_pen_finger(&fx, &fy));
    block(p, 1000, 2000, 9, 0, 0, 0, 1);
    liuqin_pen_frame(p, kPanelW, kPanelH, 9104);
    CHECK(reports.size() == at && liuqin_pen_finger(&fx, &fy) && fx == 1000 && fy == 1000 && native_pen_actions[3] == 1);
    liuqin_pen_frame(p, kPanelW, kPanelH, 9108);
    CHECK(liuqin_pen_finger(&fx, &fy) && fy == 2000);   // the panel's axes, as the fingers
    liuqin_pen_leave();
    CHECK(!liuqin_pen_finger(&fx, &fy));
    // Over Bluetooth, which the frames do not have. Near: the lower one is a right click where the pen is, the upper one undoes.
    const auto press = [](uint8_t held, uint64_t ms) {hostClockNs = ms * 1000000; liuqin_pen_buttons(held, true);};
    block(p, 1, 1, 0, 0, 0, 9, 0);
    at = reports.size();
    liuqin_pen_frame(p, kPanelW, kPanelH, 10000);
    press(kLowerButton, 10001); liuqin_pen_frame(p, kPanelW, kPanelH, 10004);
    press(0, 10100); liuqin_pen_frame(p, kPanelW, kPanelH, 10104); liuqin_pen_frame(p, kPanelW, kPanelH, 10108);
    CHECK(reports.size() == at + 5 && report(at + 3).payload.type == NX_RMOUSEDOWN && report(at + 4).payload.type == NX_RMOUSEUP && typed.empty());
    CHECK(report(at + 3).payload.data.mouse.tablet.point.buttons == NX_TABLET_BUTTON_PENLOWERSIDEMASK);
    press(kUpperButton, 10110); liuqin_pen_frame(p, kPanelW, kPanelH, 10112);
    press(0, 10200); CHECK(typed.empty()); liuqin_pen_frame(p, kPanelW, kPanelH, 10204);
    CHECK(typed.size() == 1 && typed[0].modifiers == 8 && typed[0].usage == 0x1d && native_pen_actions[1] == 1);
    press(kUpperButton, 10300); liuqin_pen_frame(p, kPanelW, kPanelH, 10304); liuqin_pen_frame(p, kPanelW, kPanelH, 10704);
    CHECK(report(reports.size() - 2).payload.data.proximity.pointerType == NX_TABLET_POINTER_ERASER);
    press(0, 10710); liuqin_pen_frame(p, kPanelW, kPanelH, 10712);
    CHECK(report(reports.size() - 2).payload.data.proximity.pointerType == NX_TABLET_POINTER_PEN && typed.size() == 1);
    // A press begun near the glass and let go away from it is not one of both.
    press(kUpperButton, 10800); liuqin_pen_frame(p, kPanelW, kPanelH, 10804); liuqin_pen_leave(); press(0, 10900);
    CHECK(typed.size() == 1);
    // Away: pages. Not long presses, not on the tablet's side, not with the display off, not when the pen goes.
    press(kLowerButton, 20000); press(0, 20100); press(kUpperButton, 20200); press(0, 20300);
    CHECK(typed.size() == 3 && typed[1].usage == 0x4e && typed[2].usage == 0x4b && !typed[2].modifiers && native_pen_actions[2] == 2);
    press(kLowerButton, 21000); press(0, 21000 + kPenHoldMs);
    docked = true; press(kLowerButton, 22000); press(0, 22100); docked = false;
    native_legacy_panel_off = 1; press(kLowerButton, 23000); press(0, 23100); native_legacy_panel_off = 0;
    press(kLowerButton, 24000); liuqin_pen_buttons(0, false);
    CHECK(typed.size() == 3);
    // The user's choice.
    CHECK(!liuqin_pen_choose(0) && native_pen_actions[0] == kPenChoices);
    CHECK(liuqin_pen_choose(penChoices(ClickNone, HoldNone, ClickScreenshot, ClickRedo, HoldRight, ClickNone)));
    press(kLowerButton, 25000); press(0, 25100); press(kUpperButton, 25200); press(0, 25300);
    CHECK(typed.size() == 4 && typed[3].modifiers == 10 && typed[3].usage == 0x21 && liuqin_pen_choose(kPenChoices));
    const size_t sent = reports.size();
    pen->stop(nullptr);
    liuqin_pen_frame(p, kPanelW, kPanelH, 9200);
    CHECK(reports.size() == sent && native_pen_stats[10] == uint32_t(kIOReturnNotReady));
    liuqin_pen_publish(nullptr);
    liuqin_pen_leave();
    pen->release();
    CHECK(liveObjects == before);
}

int main() {
    checkDecode();
    checkButtons();
    checkTracker();
    checkSide();
    checkDevice();
    std::printf("pen: %u checks\n", checks);
}
