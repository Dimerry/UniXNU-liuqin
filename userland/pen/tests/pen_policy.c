// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "../PenPolicy.h"
#undef NDEBUG
#include <assert.h>

int main(void) {
    PenSide s = {0};
    assert(pen_side("connected=0 address=a1b2c3d4e5f6\n", &s) && s.address == 0xa1b2c3d4e5f6 && !s.connected);
    assert(pen_side("connected=1 address=0\n", &s) && !s.address && s.connected);
    assert(!pen_side("", &s) && !pen_side(NULL, &s) && !pen_side("connected=1", &s) && !pen_side("connected=0 address=1a1b2c3d4e5f6", &s));
    const uint8_t octets[6] = {0xa1, 0xb2, 0xc3, 0xd4, 0xe5, 0xf6};
    const uint64_t a = 0xa1b2c3d4e5f6, back = 0xf6e5d4c3b2a1;
    assert(pen_address(octets) == a && pen_address_text("A1:b2:C3-d4:e5:f6") == a && pen_address_text("Public a1:b2:c3:d4:e5:f6") == a);
    assert(!pen_address_text("a1:b2:c3:d4:e5") && !pen_address_text("a1b2c3d4e5f6a1b2c") && !pen_address_text("g1:b2:c3:d4:e5:f6") && !pen_address_text(NULL));
    assert(pen_same(a, a) && pen_same(a, back) && !pen_same(a, a + 1) && !pen_same(0, 0) && !pen_same(a, 0));
    assert(pen_match(a, a, NULL, -90) == kPenYes && pen_match(a, 5, "Xiaomi Smart Pen", -40) == kPenMaybe);
    assert(pen_match(a, 0, "Xiaomi Focus Pen Pro", kPenNear) == kPenMaybe && pen_match(a, 0, "xiaomi smart pen", kPenNear - 1) == kPenNo);
    assert(pen_match(a, 0, "Xiaomi Smart Pen", 127) == kPenNo);    // 127: no reading
    assert(pen_match(a, 5, "Xiaomi Watch", -30) == kPenNo && pen_match(a, 5, NULL, -30) == kPenNo);
    assert(!pen_takes_maybe(1, kPenPatience - 1) && pen_takes_maybe(1, kPenPatience) && !pen_takes_maybe(2, 50) && !pen_takes_maybe(0, 50));

    PenAsk ask = {0};
    const PenSide none = {0, false}, there = {a, false}, on = {a, true}, half = {0xc3d4e5f6, false};
    assert(!pen_asks(&ask, none, false) && !pen_asks(&ask, half, false) && !pen_asks(&ask, there, false) && pen_asks(&ask, there, false));
    for (int i = 0; i < 20; ++i) assert(!pen_asks(&ask, there, false));       // once while it lies there
    assert(!pen_asks(&ask, none, false) && !pen_asks(&ask, there, false) && pen_asks(&ask, there, false));   // put back: again
    ask = (PenAsk){0};
    for (int i = 0; i < 20; ++i) assert(!pen_asks(&ask, there, true));
    ask = (PenAsk){0};
    for (int i = 0; i < 20; ++i) assert(!pen_asks(&ask, on, false));
    for (int end = 0; end < kEndCount; ++end)
        assert(*pen_end_text((PenEnd)end, false) && *pen_end_text((PenEnd)end, true) && *pen_end_name((PenEnd)end));
    puts("pen pairing policy PASS");
}
