/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The pen's part of package/ShengBattmgr.c against a model of the charging firmware (scripts/check-pen-battery.py). */
#include <stdio.h>
#include <string.h>
#include "ShengBattmgr.h"
static int failed, checks;
#define CHECK(x) do {++checks; if (!(x)) {++failed; printf("FAIL: line %d: %s\n", __LINE__, #x);}} while (0)
static uint32_t board[256], sets;
static int silent_from = 999, refused = -1;   /* numbers from silent_from to 69 get no answer, `refused` an error */
static uint32_t le(const uint8_t *p) {return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24;}
static void put(uint8_t *p, uint32_t v) {for (int i = 0; i < 4; ++i) p[i] = (uint8_t)(v >> 8 * i);}
/* One request and its answer; 0 when nothing was to be sent. */
static int step(ShengBattmgr *b, int *result)
{
    uint8_t q[24], r[24];
    if (!sheng_battmgr_next(b, q)) return 0;
    uint8_t twice[24];
    CHECK(!sheng_battmgr_next(b, twice));   /* one request at a time */
    const uint32_t op = le(q + 8), property = le(q + 16);
    if (op == SHENG_BATTMGR_OP_BOARD_SET || op == SHENG_BATTMGR_OP_USB_SET) ++sets;
    if (op == SHENG_BATTMGR_OP_BOARD_GET && property >= 50 && property < 70 && (int)property >= silent_from) {
        sheng_battmgr_timeout(b); *result = BmAnswer; return 1;
    }
    memcpy(r, q, 12); put(r + 12, property); put(r + 16, 0); put(r + 20, 0);
    if (op == SHENG_BATTMGR_OP_BOARD_GET) {put(r + 16, board[property & 255]); put(r + 20, (int)property == refused);}
    uint8_t wrong[24];
    memcpy(wrong, r, 24); put(wrong + 12, 200);
    CHECK(sheng_battmgr_receive(b, wrong, 24) == BmIgnored);   /* somebody else's answer */
    *result = sheng_battmgr_receive(b, r, 24);
    CHECK(*result != BmIgnored);
    return 1;
}
static ShengPenSnapshot cycle(ShengBattmgr *b)
{
    int result = 0, done = 0, pens = 0, turns = 0;
    sheng_battmgr_refresh(b, 0);
    while (step(b, &result) && ++turns < 200) {
        if (result == BmCycleDone) {++done; CHECK(!pens);}
        if (result == BmPenDone) ++pens;
    }
    CHECK(done == 1 && pens <= 1 && turns < 200);
    ShengPenSnapshot s;
    sheng_battmgr_pen(b, &s);
    return s;
}
static void pen(uint32_t mac, uint32_t hall, uint32_t charge, uint32_t current, uint32_t state)
{
    board[53] = mac; board[54] = 0; board[58] = hall; board[59] = 1; board[57] = charge; board[55] = current; board[65] = state;
}
int main(void)
{
    ShengBattmgr b;
    ShengPenSnapshot s;
    sheng_battmgr_init(&b);
    sheng_battmgr_pen(&b, &s);
    CHECK(s.state == PenAway && s.percent == -1 && !s.near_magnet && !s.in_hand);
    pen(0, 1, 77, 0, 0); s = cycle(&b);                 /* no pen: an old charge in the firmware is not shown */
    CHECK(s.state == PenAway && s.percent == -1 && !s.near_magnet && !s.in_hand);   /* never there: nobody took it */
    pen(0x1234, 0, 255, 90, 4); s = cycle(&b);          /* just put there: its charge is not known yet */
    CHECK(s.state == PenCharging && s.percent == -1 && s.near_magnet);
    pen(0x1234, 0, 42, 90, 4); s = cycle(&b);
    CHECK(s.state == PenCharging && s.percent == 42);
    pen(0x1234, 0, 43, 0, 4); s = cycle(&b);
    CHECK(s.state == PenIdle && s.percent == 43 && !s.in_hand);
    pen(0x1234, 0, 100, 0, 1); s = cycle(&b);
    CHECK(s.state == PenFull && s.percent == 100);
    pen(0, 0, 12, 0, 1); s = cycle(&b);                 /* the wrong way round, or the keyboard's magnets */
    CHECK(s.state == PenAway && s.near_magnet && s.percent == 100);
    pen(0, 1, 42, 0, 0); s = cycle(&b);                 /* taken off: the last one known stays */
    CHECK(s.state == PenAway && s.percent == 100 && s.in_hand);
    refused = 53; s = cycle(&b); CHECK(s.in_hand); refused = -1;
    board[53] = 0; board[54] = 7; board[57] = 60; s = cycle(&b);   /* the address' upper half alone */
    CHECK(s.state == PenIdle && s.percent == 60 && !s.in_hand);
    refused = 65; pen(0x1234, 0, 61, 90, 4); s = cycle(&b);        /* one number the firmware refuses */
    CHECK(s.state == PenIdle && s.percent == 61);
    refused = -1;
    /* the battery's own readings go before the pen's rest, and that one is finished after them */
    sheng_battmgr_refresh(&b, 0);
    int result = 0, pens = 0;
    while (!b.pen_cursor || !b.pen_due) CHECK(step(&b, &result));
    sheng_battmgr_keyboard(&b, 1);
    uint8_t q[24];
    CHECK(sheng_battmgr_next(&b, q) == 24 && le(q + 8) == SHENG_BATTMGR_OP_BOARD_SET);
    uint8_t r[24]; memcpy(r, q, 12); put(r + 12, le(q + 16)); put(r + 16, 1); put(r + 20, 0);
    CHECK(sheng_battmgr_receive(&b, r, 24) == BmAnswer);
    const uint32_t cycles = b.cycles_done;
    while (step(&b, &result)) pens += result == BmPenDone;
    CHECK(b.cycles_done > cycles && pens >= 1 && !b.pen_due && !b.pen_in_flight);
    /* a firmware that does not answer: three tries, each given up at its first question, and the battery is read on */
    silent_from = 53;
    for (int i = 0; i < 5; ++i) {
        const uint32_t before = b.timeouts;
        s = cycle(&b);
        CHECK(b.timeouts == before + (i < 3) && s.state == PenAway && s.percent == 61 && !s.in_hand);   /* silence is no hand */
    }
    silent_from = 999;
    s = cycle(&b);
    CHECK(b.pen_strikes == PenStrikes && s.state == PenAway);
    sheng_battmgr_init(&b); s = cycle(&b);              /* the firmware started again */
    CHECK(s.state == PenCharging && s.percent == 61);
    /* silence in the middle, then answers: counted from the start again */
    silent_from = 58; cycle(&b); cycle(&b); silent_from = 999; cycle(&b); CHECK(!b.pen_strikes);
    CHECK(!sets);                                       /* nothing of it was ever written to the firmware */
    if (!failed) printf("%d", checks);
    return failed != 0;
}
