// SPDX-License-Identifier: BSD-2-Clause-Patent
// Freestanding active-stylus state machine (hover, proximity, single/double-click, drag,
// barrel right-click, eraser, 4096-level pressure, tilt) for Xiaomi Pad 6 Pro (liuqin).
// Adapted from onepluspad-2pro-macos PenEvents.h (BSD-2-Clause-Patent) for 0..32767
// normalized coordinates so host unit tests exercise the exact kernel logic.
#ifndef LIUQIN_PEN_TRACKER_H
#define LIUQIN_PEN_TRACKER_H

#include <stdint.h>

namespace liuqin_pen {

constexpr uint32_t kCoordMax = 32767u;
constexpr uint32_t kPressureMax = 4095u;
constexpr int32_t kTiltMax = 90;
// ~1.1 mm on a 237 mm wide display in 0..32767 normalized coordinates (Android 8 dp tap slop).
constexpr int32_t kTapSlop = 152;

constexpr uint8_t kFlagTip    = 1u << 0;
constexpr uint8_t kFlagBarrel = 1u << 1;
constexpr uint8_t kFlagEraser = 1u << 2;

struct PenSample {
    int32_t x = 0;        // 0..32767 in 0-deg display coordinates
    int32_t y = 0;        // 0..32767 in 0-deg display coordinates
    uint32_t pressure = 0; // 0..4095
    int32_t tiltX = 0;    // -90..90 degrees (rotated to current display orientation)
    int32_t tiltY = 0;    // -90..90 degrees (rotated to current display orientation)
    uint8_t flags = 0;    // kFlagTip | kFlagBarrel | kFlagEraser
};

struct PenEvent {
    enum Kind : uint8_t { Enter, Leave, Move, Down, Drag, Up } kind;
    bool eraser;
    bool right;
    uint16_t press;   // monotonic eventNum shared across Down -> Drag* -> Up
    int32_t clicks;   // 1, 2, 3... for stationary multi-clicks; 0 once dragged past slop
    PenSample sample;
};

class PenTracker {
    PenSample last{};
    int32_t tapX = 0, tapY = 0;
    uint64_t tapMs = 0;
    int32_t clicks = 0;
    uint16_t press = 0;
    bool near = false, down = false, eraser = false, right = false;

    PenEvent make(PenEvent::Kind kind) const { return {kind, eraser, right, press, clicks, last}; }
    bool beside() const {
        const int32_t dx = last.x - tapX, dy = last.y - tapY;
        return dx <= kTapSlop && dx >= -kTapSlop && dy <= kTapSlop && dy >= -kTapSlop;
    }

public:
    bool inRange() const { return near; }

    template <class Emit>
    void frame(const PenSample &sample, uint64_t nowMs, uint32_t clickMs, Emit emit) {
        const bool tip = (sample.flags & kFlagTip) != 0;
        const bool barrel = (sample.flags & kFlagBarrel) != 0;
        const bool rubber = (sample.flags & kFlagEraser) != 0;
        if (near && rubber != eraser) {
            leave(emit);
            clicks = 0;
        }
        last = sample;
        if (!near) {
            near = true;
            eraser = rubber;
            emit(make(PenEvent::Enter));
        }
        if (down) {
            down = tip;
            if (!beside()) clicks = 0;
            emit(make(tip ? PenEvent::Drag : PenEvent::Up));
        } else if (tip) {
            clicks = (clicks && barrel == right && nowMs >= tapMs && (nowMs - tapMs) < clickMs && beside()) ? (clicks + 1) : 1;
            down = true;
            right = barrel;
            press = static_cast<uint16_t>((press % 32767u) + 1u);
            tapX = last.x;
            tapY = last.y;
            tapMs = nowMs;
            emit(make(PenEvent::Down));
        } else {
            emit(make(PenEvent::Move));
        }
    }

    template <class Emit>
    bool leave(Emit emit) {
        if (!near) return false;
        last.flags = 0;
        last.pressure = 0;
        if (down) emit(make(PenEvent::Up));
        emit(make(PenEvent::Leave));
        near = down = false;
        return true;
    }
};

// IEEE-754 binary32 bits of float(value) / max in [0.0, 1.0] using pure integer math (no kernel FPU).
constexpr uint32_t unitFloat(uint32_t value, uint32_t max) {
    if (!value || !max) return 0u;
    if (value >= max) return 0x3f800000u;
    unsigned shift = 23;
    while (((uint64_t(value) << shift) / max) >> 23 == 0) ++shift;
    return ((150u - shift) << 23) | (uint32_t((uint64_t(value) << shift) / max) & 0x7fffffu);
}

// Ergonomic concave pressure curve: Xiaomi Smart Pen Gen 2 on NT36532 reaches ~1600-2300/4095 under
// firm writing force. Map raw [0..pmax] (default pmax=2048) smoothly onto 16-bit [0..65535] via
// f(t) = (3*t - t^2)/2 (C1-smooth, strictly monotonic, pure 64-bit integer math) so light touch stays
// delicate while Pen / Fountain Pen / Pencil tools achieve their full 0..100% dynamic range.
constexpr uint32_t kDefaultPressureMax = 2048u;

constexpr uint16_t scalePressure16(uint32_t raw, uint32_t pmax = kDefaultPressureMax) {
    if (!raw) return 0u;
    if (pmax < 256u) pmax = 256u;
    if (pmax > kPressureMax) pmax = kPressureMax;
    const uint64_t u = raw >= pmax ? pmax : raw;
    const uint64_t m = pmax;
    const uint64_t num = 3ull * u * m - u * u;
    const uint64_t den = 2ull * m * m;
    const uint64_t scaled = (num * 65535ull + (den >> 1)) / den;
    if (scaled == 0ull) return 1u;
    return scaled >= 65535ull ? 65535u : static_cast<uint16_t>(scaled);
}

}  // namespace liuqin_pen

#endif
