// SPDX-License-Identifier: BSD-2-Clause-Patent
// Copyright (c) 2026-2027, UniXNU contributors.
// What the pen's two side buttons do: a short press near the glass, a hold near the glass, and a short press away from it, each of them
// the user's choice in MiPadTools. Kernel independent: tests/liuqin_pen_host.cpp runs it.
#ifndef LIUQIN_PEN_ACTIONS_H
#define LIUQIN_PEN_ACTIONS_H
#include "LiuqinPen.h"
#include "LiuqinPenButtons.h"

namespace liuqinpen {
// The numbers are MiPadTools' too (status/0011-pen-buttons.patch, src/PenButtons.h): scripts/check-status.py compares them.
enum PenClick : uint8_t {ClickNone, ClickUndo, ClickRedo, ClickRight, ClickPageUp, ClickPageDown, ClickLeft, ClickRightArrow, ClickScreenshot,
                         ClickMissionControl, ClickCount};
enum PenHold : uint8_t {HoldNone, HoldEraser, HoldScroll, HoldRight, HoldCount};

// The choices in one number, four bits each from the lowest: the lower button's click, hold and click away from the glass, then the upper
// one's; above them the form's number, 1.
constexpr uint32_t kPenChoicesForm = 1;
constexpr uint32_t penChoices(PenClick lower, PenHold lowerHold, PenClick lowerAway, PenClick upper, PenHold upperHold, PenClick upperAway) {
    return uint32_t(lower) | uint32_t(lowerHold) << 4 | uint32_t(lowerAway) << 8 | uint32_t(upper) << 12 | uint32_t(upperHold) << 16 |
           uint32_t(upperAway) << 20 | kPenChoicesForm << 24;
}
constexpr uint32_t kPenChoices = penChoices(ClickRight, HoldScroll, ClickPageDown, ClickUndo, HoldEraser, ClickPageUp);
constexpr PenClick nearClick(uint32_t choices, unsigned button) {return PenClick(choices >> (12 * button) & 15);}
constexpr PenHold nearHold(uint32_t choices, unsigned button) {return PenHold(choices >> (12 * button + 4) & 15);}
constexpr PenClick awayClick(uint32_t choices, unsigned button) {return PenClick(choices >> (12 * button + 8) & 15);}
constexpr bool penChoicesValid(uint32_t choices) {
    for (unsigned b = 0; b < 2; ++b)
        if (nearClick(choices, b) >= ClickCount || nearHold(choices, b) >= HoldCount || awayClick(choices, b) >= ClickCount ||
            awayClick(choices, b) == ClickRight) return false;   // there is no place to click
    return choices >> 24 == kPenChoicesForm;
}

// A key of the keyboard page with its modifiers (bit 0 control, 1 shift, 2 option, 3 command); 0 for what is not a key.
struct PenKey {uint8_t modifiers, usage;};
constexpr PenKey penKey(PenClick click) {
    switch (click) {
    case ClickUndo: return {8, 0x1d};              // command Z
    case ClickRedo: return {8 | 2, 0x1d};
    case ClickPageUp: return {0, 0x4b};
    case ClickPageDown: return {0, 0x4e};
    case ClickLeft: return {0, 0x50};
    case ClickRightArrow: return {0, 0x4f};
    case ClickScreenshot: return {8 | 2, 0x21};    // command shift 4: a part of the screen, which the pen then draws
    case ClickMissionControl: return {1, 0x52};    // control up
    default: return {0, 0};
    }
}

constexpr uint32_t kPenHoldMs = 400;   // longer is a hold
constexpr uint32_t kPenLateMs = 250;

// The buttons while the pen is near, one call for each of its frames. Bit 0 is the lower button, bit 1 the upper one.
// - A short press without the tip is a click, done when the button is let go.
// - The tip coming down while a button is held is its hold, however short. So is waiting: then the eraser shows before it touches.
// - A hold lasts until the tip lifts, whatever the button does meanwhile, so that letting go early does not draw.
// - A button pressed while the tip writes does nothing until the tip lifts: fingers slip. One pressed before the tip has moved, or within
//   kPenLateMs of its coming down, is a hold as if it had been first: over Bluetooth a press arrives later than the tip's frames.
// - Scrolling is a finger of the touch screen at the tip, once the tip has moved; macOS makes the scrolling of it. A tap is the click.
class PenSide {
public:
    struct Out {
        uint8_t clicks[2] = {};   // PenClick of each button, but for the right click, which is in the flags
        bool feed = true;         // the sample goes on to the tracker
        bool away = false;        // the tracker's pen leaves first: a finger takes over
    };
    // HELD now; FRESH: pressed since the last call, also when the button was held then. SAMPLE's flags become those for the tracker.
    Out frame(PenSample &sample, uint8_t held, uint8_t fresh, uint64_t nowMs, uint32_t choices) {
        Out out;
        const bool tip = sample.flags & kTip;
        bool rightClick = false;
        const auto click = [&](unsigned b) {
            const PenClick c = nearClick(choices, b);
            if (c == ClickRight) rightClick = true;
            else out.clicks[b] = c;
        };
        for (unsigned b = 0; b < 2; ++b) {
            Button &k = buttons[b];
            const uint8_t bit = uint8_t(1u << b);
            if ((held & bit) && (!k.held || (fresh & bit))) k = {true, down || tip, nowMs};
            else if (!(held & bit) && k.held) {
                k.held = false;
                if (!k.spent && !tip && nowMs - k.sinceMs < kPenHoldMs) click(b);
            }
        }
        if (tip && !down) {
            mode = HoldNone;
            moving = late = false;
            downMs = nowMs;
            for (unsigned b = 0; b < 2; ++b) if (buttons[b].held) {
                buttons[b].spent = true;
                if (mode == HoldNone && (mode = nearHold(choices, b)) != HoldNone) owner = b;
            }
            fromX = sample.x; fromY = sample.y;
            over = travelled = false;
        } else if (tip && mode == HoldNone) {
            travelled |= wandered(sample);
            for (unsigned b = 0; b < 2; ++b) {
                if (!buttons[b].held || buttons[b].sinceMs != nowMs || (travelled && nowMs - downMs >= kPenLateMs)) continue;
                if ((mode = nearHold(choices, b)) == HoldNone) continue;
                owner = b;
                late = true;
                out.away = mode == HoldScroll;     // the tracker has the tip down: it lets go
                fromX = sample.x; fromY = sample.y;
                break;
            }
        } else if (!tip && down && mode == HoldScroll && !moving && !over && !late) click(owner);
        down = tip;
        finger = false;
        uint8_t flags = tip ? kTip : 0;
        if (tip) {
            if (mode == HoldScroll) {
                out.feed = false;
                const bool moved = wandered(sample);
                x = sample.x; y = sample.y;
                if (!buttons[owner].held) over |= moving || moved;   // let go: the rest of the stroke is nothing
                else if (!moving && !over && moved) {
                    moving = true;
                    out.away = !late;          // it has left already
                    x = fromX; y = fromY;      // the finger comes down where the tip did, so that what was under it stays under it
                }
                finger = moving && !over;
            } else if (mode == HoldEraser) flags |= kEraser;
            else if (mode == HoldRight) flags |= kBarrel;
        } else {
            for (unsigned b = 0; b < 2; ++b) if (buttons[b].held && nowMs - buttons[b].sinceMs >= kPenHoldMs) {
                buttons[b].spent = true;
                const PenHold hold = nearHold(choices, b);
                flags |= hold == HoldEraser ? kEraser : hold == HoldRight ? kBarrel : 0;
            }
            if (rightClick) flags |= kBarrel;   // one frame of it: the tracker makes a press of it, and lets go with the next
        }
        sample.flags = flags;
        if (!tip) sample.pressure = 0;
        return out;
    }
    // The pen went: what is held stays known, its stroke ends.
    void gone() {down = finger = false; mode = HoldNone;}
    // The finger that scrolls, in the panel's axes.
    bool scrolls(int32_t &atX, int32_t &atY) const {atX = x; atY = y; return finger;}

private:
    struct Button {bool held, spent; uint64_t sinceMs;} buttons[2] = {};
    PenHold mode = HoldNone;      // of the stroke
    unsigned owner = 0;           // whose hold it is
    int32_t fromX = 0, fromY = 0, x = 0, y = 0;
    uint64_t downMs = 0;
    bool down = false, moving = false, over = false, finger = false;
    bool travelled = false;       // the tip went further than a tap since it came down
    bool late = false;            // the button came after the tip
    bool wandered(const PenSample &s) const {
        const int32_t dx = s.x - fromX, dy = s.y - fromY;
        return dx > kTapSlop || dx < -kTapSlop || dy > kTapSlop || dy < -kTapSlop;
    }
};

// The presses away from the glass, from the Bluetooth side, which is another thread than the frames'.
class PenAway {
    uint64_t sinceMs[2] = {};
public:
    // Which buttons were pressed shortly and just let go.
    uint8_t change(uint8_t before, uint8_t held, uint64_t nowMs) {
        uint8_t out = 0;
        for (unsigned b = 0; b < 2; ++b) {
            const uint8_t bit = uint8_t(1u << b);
            if (held & ~before & bit) sinceMs[b] = nowMs;
            else if (before & ~held & bit && nowMs - sinceMs[b] < kPenHoldMs) out |= bit;
        }
        return out;
    }
};
}  // namespace liuqinpen
#endif
