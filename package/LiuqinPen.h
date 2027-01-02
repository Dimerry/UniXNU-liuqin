// SPDX-License-Identifier: BSD-2-Clause-Patent
// Copyright (c) 2026 Leo Zhang; Copyright (c) 2026, UniXNU contributors.
// The pen's half of an NT36532 frame, and the tablet events that macOS gets of it. Kernel independent: tests/liuqin_pen_host.cpp runs it.
//
// - The frame (bytes 65 to 78 of the event buffer) and the command that turns the pen's scan on: jcs66/UniXNU-liuqin-ipados27,
//   package/TouchProbe.cpp, where a Lenovo pen writes on this tablet with the Tianma panel.
// - PenTracker, PenRange, tabletTilt, unitFloat and the turn of the picture: yzddmr6/onepluspad-2pro-macos 58fbb28c,
//   drivers/board/erhai/touch/PenFrame.h and PenEvents.h (after lenzhang/UniXNU-xiaomipad8pro 751a0a12), where pressure and tilt reach
//   the programs of macOS with an NT36536 and the same 14 bytes.
#ifndef LIUQIN_PEN_H
#define LIUQIN_PEN_H
#include <stddef.h>
#include <stdint.h>

namespace liuqinpen {
constexpr size_t kOffset = 65, kBytes = 14;                 // in the event buffer, behind the fingers
constexpr int32_t kPanelW = 18000, kPanelH = 28800;         // TB_PANEL_X_MAX, TB_PANEL_Y_MAX: tenths of the portrait panel's pixels
constexpr int32_t kPressureMax = 4095, kTiltMax = 60;
constexpr uint8_t kTip = 1u << 0, kBarrel = 1u << 1, kEraser = 1u << 2;

template <class T> constexpr T clamp(T x, T lo, T hi) {return x < lo ? lo : x > hi ? hi : x;}

struct PenSample {
    int32_t x = 0, y = 0;
    int32_t pressure = 0, tiltX = 0, tiltY = 0;
    uint8_t flags = 0;
};

enum class PenDecode : uint8_t {Ignore, Sample, Release};
// Byte 0 is 1 with a position, 0xff without a pen and 0xf0 with the pen's identity, which says nothing of where it is. Then big-endian
// x, y and pressure, two signed tilts in degrees, the big-endian distance, the buttons, the battery and a byte that other Novatek parts
// use as a checksum; whether this firmware does is not known, so it does not decide. xMax, yMax: the finger coordinates' range.
inline PenDecode decode(const uint8_t *p, unsigned xMax, unsigned yMax, PenSample &sample) {
    if (p[0] == 0xff) return PenDecode::Release;
    if (p[0] != 1) return PenDecode::Ignore;
    const auto be = [](const uint8_t *v) {return unsigned(v[0]) << 8 | v[1];};
    const unsigned x = be(p + 1), y = be(p + 3), pressure = be(p + 5), distance = be(p + 9);
    if (xMax < 2 || yMax < 2 || x > xMax || y > yMax || pressure > unsigned(kPressureMax)) return PenDecode::Ignore;
    if (!pressure && !distance) return PenDecode::Release;
    sample.x = clamp(int32_t(uint64_t(x) * (kPanelW - 1) / (xMax - 1)), 0, kPanelW - 1);
    sample.y = clamp(int32_t(uint64_t(y) * (kPanelH - 1) / (yMax - 1)), 0, kPanelH - 1);
    sample.pressure = int32_t(pressure);
    sample.tiltX = clamp(int32_t(int8_t(p[7])), -kTiltMax, kTiltMax);
    sample.tiltY = clamp(int32_t(int8_t(p[8])), -kTiltMax, kTiltMax);
    sample.flags = uint8_t((pressure ? kTip : 0) | (p[11] & 1 ? kBarrel : 0) | (p[11] & 2 ? kEraser : 0));
    return PenDecode::Sample;
}
inline bool sumsToZero(const uint8_t *p) {
    uint8_t sum = 0;
    for (size_t i = 0; i < kBytes; ++i) sum = uint8_t(sum + p[i]);
    return sum == 0;
}

// The picture is landscape on a portrait panel: panel column x, row y shows picture pixel (y, width-1-x), as for the fingers
// (NativeHidInput.cpp).
inline PenSample turn(PenSample s, bool turned) {
    if (!turned) return s;
    const int32_t x = s.x, tx = s.tiltX;
    s.x = s.y; s.y = kPanelW - 1 - x;
    s.tiltX = s.tiltY; s.tiltY = -tx;
    return s;
}
// The display turned in System Settings or by userland/rotate: SkyLight turns the place by itself, the tilt it takes as it comes
// (Dimerry/UniXNU-liuqin, TouchProbe.cpp / kern.liuqin_touch_rot).
inline PenSample turnTilt(PenSample s, uint32_t degrees) {
    const int32_t x = s.tiltX, y = s.tiltY;
    if (degrees == 90) {s.tiltX = -y; s.tiltY = x;}
    else if (degrees == 180) {s.tiltX = -x; s.tiltY = -y;}
    else if (degrees == 270) {s.tiltX = y; s.tiltY = -x;}
    return s;
}

// How far a tap wanders, and the next of a double-click lands beside it: 1.27 mm (Android's TOUCH_SLOP of 8 dp) of 8.2 um each.
constexpr int32_t kTapSlop = 155;

struct PenEvent {
    enum Kind : uint8_t {Enter, Leave, Move, Down, Drag, Up} kind;
    bool eraser, right;
    uint16_t press;     // the number a down shares with its drags and its up
    int32_t clicks;     // 0 once the press wandered: a stroke, not a click
    PenSample sample;
};

// The button held while the tip comes down makes a right click of it. Pressed above the glass it is one by itself, as on other tablets.
class PenTracker {
    PenSample last{};
    int32_t tapX = 0, tapY = 0;
    uint64_t tapMs = 0;
    int32_t clicks = 0;
    uint16_t press = 0;
    bool near = false, down = false, eraser = false, right = false;
    bool byButton = false;   // the button made the press: it ends with the button, a press of the tip with the tip
    bool held = false;       // the button as of the frame before

    PenEvent event(PenEvent::Kind kind) const {return {kind, eraser, right, press, clicks, last};}
    bool beside() const {
        const int32_t dx = last.x - tapX, dy = last.y - tapY;
        return dx <= kTapSlop && dx >= -kTapSlop && dy <= kTapSlop && dy >= -kTapSlop;
    }

public:
    template <class Emit> void frame(const PenSample &sample, uint64_t nowMs, uint32_t clickMs, Emit emit) {
        const bool tip = sample.flags & kTip, barrel = sample.flags & kBarrel, rubber = sample.flags & kEraser;
        if (rubber != eraser) {
            leave(emit);
            clicks = 0;
        }
        last = sample;
        if (!near) {
            near = true;
            eraser = rubber;
            held = barrel;   // held while it came near: a click only once the tip is down
            emit(event(PenEvent::Enter));
        }
        const bool pressed = barrel && !held;
        held = barrel;
        if (down) {
            down = tip || (byButton && barrel);
            if (!beside()) clicks = 0;
            emit(event(down ? PenEvent::Drag : PenEvent::Up));
        } else if (tip || pressed) {
            byButton = !tip;
            clicks = clicks && barrel == right && nowMs - tapMs < clickMs && beside() ? clicks + 1 : 1;
            down = true;
            right = barrel;
            press = uint16_t(press % INT16_MAX + 1);
            tapX = last.x; tapY = last.y;
            tapMs = nowMs;
            emit(event(PenEvent::Down));
        } else {
            emit(event(PenEvent::Move));
        }
    }
    // False when the pen was not near.
    template <class Emit> bool leave(Emit emit) {
        if (!near) return false;
        last.flags = 0;
        last.pressure = 0;
        if (down) emit(event(PenEvent::Up));
        emit(event(PenEvent::Leave));
        near = down = false;
        return true;
    }
};

// Without a frame for this long the pen is gone: the frame of its leaving was lost (Linux: hid-uclogic-core.c, inrange_timer).
constexpr uint32_t kPenGoneMs = 100;
struct PenRange {
    bool near = false;
    uint64_t lastMs = 0;
    void frame(uint64_t nowMs) {near = true; lastMs = nowMs;}
    // True once, when the frames stopped.
    bool expire(uint64_t nowMs) {
        if (!near || nowMs - lastMs < kPenGoneMs) return false;
        near = false;
        return true;
    }
};

// A hand rests on the glass while it writes. Fingers are held back while the pen is near, and after it until none is on the glass.
struct PalmHold {
    bool held = false;
    bool blocks(bool penNear, unsigned fingers) {
        held = penNear || (held && fingers);
        return held;
    }
};

// Whether the pen's scan is asked for. Each load of the firmware turns it off. It is given up until the next start when the controller
// did not take the command three times in a row, or when with it on the firmware had to be loaded three times for frames without a finger
// (TouchReload.h) and neither a finger nor the pen was seen between: touch must not go down with the pen.
struct PenScan {
    bool wanted = false;
    unsigned refused = 0, emptyLoads = 0;
    void answered(bool taken) {
        refused = taken ? 0 : refused + 1;
        if (refused >= 3) wanted = false;
    }
    void loadedForEmptyFrames() {if (wanted && ++emptyLoads >= 3) wanted = false;}
    void seen() {emptyLoads = 0;}
};

// 16.16 degrees over +/-90, as IOHIDEventService.cpp scales them for NXTabletPointData.
constexpr int16_t tabletTilt(int32_t degrees) {
    return int16_t((int64_t(degrees) * (1 << 16) * INT16_MAX / 90) >> 16);
}
// The bits of the float value/max, 0..1: the kernel is built without floating point.
constexpr uint32_t unitFloat(uint32_t value, uint32_t max) {
    if (!value) return 0;
    if (value >= max) return 0x3f800000;
    unsigned shift = 23;
    while (((uint64_t(value) << shift) / max) >> 23 == 0) ++shift;
    return ((150 - shift) << 23) | (uint32_t((uint64_t(value) << shift) / max) & 0x7fffff);
}
}  // namespace liuqinpen
#endif
