// SPDX-License-Identifier: BSD-2-Clause-Patent
// Copyright (c) 2026-2027, UniXNU contributors.
// What unixnu-pen-pair decides, apart from Bluetooth and the screen: tests/pen_policy.c runs it.
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

// kern.unixnu_pen_address (package/BootDiagExport.c): the address is 0 while no pen lies on the tablet's side.
typedef struct {
    uint64_t address;
    bool connected;     // LiuqinPenButtons.cpp has the Bluetooth side of a pen
} PenSide;
static inline bool pen_side(const char *text, PenSide *out) {
    unsigned connected = 0;
    unsigned long long address = 0;
    if (!text || sscanf(text, "connected=%u address=%llx", &connected, &address) != 2 || address >> 48) return false;
    *out = (PenSide){address, connected != 0};
    return true;
}

// Six octets or text with separators, as CoreBluetooth gives an address; 0 for anything else.
static inline uint64_t pen_address(const uint8_t *octets) {
    uint64_t out = 0;
    for (unsigned i = 0; i < 6; ++i) out = out << 8 | octets[i];
    return out;
}
static inline uint64_t pen_address_text(const char *text) {
    if (!text) return 0;
    if (!strncasecmp(text, "Public ", 7)) text += 7;
    if (strlen(text) != 17) return 0;
    uint64_t out = 0;
    for (unsigned i = 0; i < 17; ++i) {
        const char c = text[i];
        if (i % 3 == 2) {
            if (c != ':' && c != '-') return 0;
            continue;
        }
        const int digit = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (digit < 0) return 0;
        out = out << 4 | (unsigned)digit;
    }
    return out;
}
// The firmware's number is the address or the address the other way round: nobody has said which for this tablet.
static inline bool pen_same(uint64_t side, uint64_t seen) {
    uint64_t turned = 0;
    for (unsigned i = 0; i < 6; ++i) turned = turned << 8 | (seen >> (8 * i) & 0xff);
    return side && seen && (side == seen || side == turned);
}
static inline bool pen_named(const char *name) {
    return name && (!strncasecmp(name, "Xiaomi Smart Pen", 16) || !strncasecmp(name, "Xiaomi Focus Pen", 16) || !strncasecmp(name, "Mi Smart Pen", 12));
}

// The pen on the tablet's side by its address. When none has come with it for kPenPatience seconds, the only pen heard by name that lies as
// near as the tablet's side does: the address that macOS shows may be another than the firmware's.
enum { kPenPatience = 12, kPenNear = -60 };
typedef enum { kPenNo, kPenMaybe, kPenYes } PenMatch;
static inline PenMatch pen_match(uint64_t side, uint64_t seen, const char *name, int rssi) {
    if (pen_same(side, seen)) return kPenYes;
    return pen_named(name) && rssi >= kPenNear && rssi < 0 ? kPenMaybe : kPenNo;
}
static inline bool pen_takes_maybe(unsigned others, double seconds) { return others == 1 && seconds >= kPenPatience; }

// Whether the agent asks about the pen on the side: once each time it is put there, never while one is connected, and not about one that
// was paired here or that the user does not want to be asked about.
typedef struct {
    uint64_t last;      // the one on the side as of the look before
    unsigned looks;     // how often in a row it was there
} PenAsk;
enum { kPenLooks = 2 };  // the firmware reads the address in two parts
static inline bool pen_asks(PenAsk *ask, PenSide now, bool known) {
    if (now.address != ask->last) *ask = (PenAsk){now.address, 0};
    if (!now.address || ask->looks > kPenLooks) return false;
    return ++ask->looks == kPenLooks && !known && !now.connected ? (ask->looks = kPenLooks + 1, true) : false;
}

// How a try ends, and what the user reads then.
typedef enum { kEndDone, kEndPaired, kEndOff, kEndDenied, kEndNoCalls, kEndNotHeard, kEndConnection, kEndPairing, kEndCount } PenEnd;
static inline const char *pen_end_text(PenEnd end, bool chinese) {
    static const char *const text[kEndCount][2] = {
        [kEndDone] = {"The pen is connected. Its lower side button is the right click, the upper one undoes. MiPadTools can change that.",
                      "触控笔已连接。下面的侧键是右键，上面的侧键是撤销，可以在 MiPadTools 里改。"},
        [kEndPaired] = {"The pen is paired. Take it off the tablet and press a side button to connect it.", "触控笔已配对。取下笔，按一下侧键就会连上。"},
        [kEndOff] = {"Bluetooth is off. Turn it on, take the pen off and put it back.", "蓝牙没有打开。请打开蓝牙，把笔取下再吸回去。"},
        [kEndDenied] = {"macOS does not let the pairing program use Bluetooth.", "macOS 不让配对程序使用蓝牙，请反馈这个问题。"},
        [kEndNoCalls] = {"This version of macOS does not have the pairing calls this program uses.", "这个版本的 macOS 没有配对程序要用的接口，请反馈这个问题。"},
        [kEndNotHeard] = {"The pen was not heard over Bluetooth. Take it off, press a side button and put it back.",
                          "蓝牙没有收到这支笔。请取下笔，按一下侧键，再吸回去重试。"},
        [kEndConnection] = {"The pen did not take the connection. Take it off, put it back and try again.", "笔没有接受连接。请取下笔再吸回去重试。"},
        [kEndPairing] = {"The pen connected but was not paired. Take it off, put it back and try again.", "笔连上了，但没有配对成功。请取下笔再吸回去重试。"},
    };
    return text[end][chinese];
}
static inline const char *pen_end_name(PenEnd end) {
    static const char *const names[kEndCount] = {"done", "paired", "bluetooth-off", "denied", "no-calls", "not-heard", "no-connection", "no-pairing"};
    return names[end];
}
