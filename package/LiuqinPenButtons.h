// SPDX-License-Identifier: BSD-2-Clause-Patent
// Copyright (c) 2026-2027, UniXNU contributors.
// The side buttons of Xiaomi's pens, which the panel's frames do not have: the pen is a Bluetooth keyboard beside them, whose lower button
// is the key Page Down and whose upper one Page Up. Kernel independent: tests/liuqin_pen_host.cpp runs it.
//
// - Products: 0x1915:0xeaea is the first pen and 0x1915:0x4d81 the second, both keys in Xiaomi_Smart_Pen_Keyboard.kl (LineageOS,
//   android_device_xiaomi_elish 581f102c); liuqin's own Android tree names the second one too. 0x0022:0x4d80 is the Focus Pen
//   (lenzhang/UniXNU-xiaomipad8pro, PenKind.h, from where also the idea to take the interface in place of macOS's driver comes).
// - The layout of the reports is the pen's own word, its report map: nobody has shown the second pen's.
#ifndef LIUQIN_PEN_BUTTONS_H
#define LIUQIN_PEN_BUTTONS_H
#include <stddef.h>
#include <stdint.h>

namespace liuqinpen {
constexpr uint32_t kPageKeys = 7, kKeyPageUp = 0x4b, kKeyPageDown = 0x4e;
constexpr uint8_t kLowerButton = 1u << 0, kUpperButton = 1u << 1;

struct PenProduct {uint16_t vendor, product;};
constexpr PenProduct kPenProducts[] = {{0x1915, 0xeaea}, {0x1915, 0x4d81}, {0x0022, 0x4d80}, {0x0022, 0x4d81}};
inline bool penProduct(uint32_t vendor, uint32_t product) {
    for (const PenProduct &p : kPenProducts) if (p.vendor == vendor && p.product == product) return true;
    return false;
}

class PenKeys {
public:
    static constexpr unsigned kFields = 8;
    static constexpr size_t kReportBytes = 64;   // of a report, as far as it is read

    // Whether the report map tells where both keys are.
    bool parse(const uint8_t *map, size_t bytes) {
        struct Globals {uint32_t page, size, number, id; int32_t least;} now = {}, kept[4] = {};
        struct {uint32_t id; uint32_t bits;} ends[16] = {};
        uint32_t usages[16] = {}, usageCount = 0, first = 0, last = 0;
        unsigned depth = 0, endCount = 0;
        bool range = false, numbered = false;
        fieldCount = 0;
        reset();
        for (size_t at = 0; map && at < bytes;) {
            const uint8_t item = map[at++];
            if (item == 0xfe) {   // a long item: its length, its tag, its data
                if (bytes - at < 2 || bytes - at < size_t(map[at]) + 2) return fail();
                at += size_t(map[at]) + 2;
                continue;
            }
            const unsigned length = (item & 3) == 3 ? 4 : item & 3;
            if (bytes - at < length) return fail();
            uint32_t value = 0;
            for (unsigned i = 0; i < length; ++i) value |= uint32_t(map[at + i]) << (8 * i);
            at += length;
            const uint32_t usage = length == 4 ? value : now.page << 16 | value;
            switch (item & 0xfc) {
            case 0x04: now.page = value; break;
            case 0x14: now.least = length == 1 ? int8_t(value) : length == 2 ? int16_t(value) : int32_t(value); break;
            case 0x74: now.size = value; break;
            case 0x94: now.number = value; break;
            case 0x84: now.id = value; numbered = true; break;
            case 0xa4: if (depth == 4) return fail(); kept[depth++] = now; break;
            case 0xb4: if (!depth) return fail(); now = kept[--depth]; break;
            case 0x08: if (usageCount < 16) usages[usageCount++] = usage; break;
            case 0x18: first = usage; break;
            case 0x28: last = usage; range = true; break;
            case 0x80: {
                unsigned e = 0;
                while (e < endCount && ends[e].id != now.id) ++e;
                if (e == 16 || now.size > 32 || now.number > 4096) return fail();
                if (e == endCount) {ends[e].id = now.id; ends[e].bits = 0; ++endCount;}
                const uint32_t start = ends[e].bits + (numbered ? 8 : 0);
                ends[e].bits += now.size * now.number;
                if (ends[e].bits > 65536) return fail();
                constexpr uint32_t keys[] = {kKeyPageDown, kKeyPageUp};
                if (!(value & 1)) for (const uint32_t key : keys) {
                    const uint32_t wanted = kPageKeys << 16 | key;
                    uint32_t index = 0;
                    if (range && wanted >= first && wanted <= last) index = wanted - first;
                    else {
                        while (index < usageCount && usages[index] != wanted) ++index;
                        if (index == usageCount) continue;
                    }
                    const bool array = !(value & 2);
                    if (!array && index >= now.number) continue;
                    if (!now.size || !now.number || fieldCount == kFields) return fail();
                    Field &f = fields[fieldCount++];
                    f.id = numbered ? int32_t(now.id) : -1;
                    f.size = now.size;
                    f.start = array ? start : start + index * now.size;
                    f.number = array ? now.number : 1;
                    f.value = array ? uint32_t(now.least) + index : 0;
                    f.array = array;
                    f.button = key == kKeyPageDown ? kLowerButton : kUpperButton;
                    f.held = false;
                }
                usageCount = first = last = 0; range = false;
                break;
            }
            case 0x90: case 0xa0: case 0xb0: case 0xc0: usageCount = first = last = 0; range = false; break;
            }
        }
        uint8_t both = 0;
        for (unsigned i = 0; i < fieldCount; ++i) both |= fields[i].button;
        return both == (kLowerButton | kUpperButton) || fail();
    }
    // DATA begins with the report's number where the map has numbers. Whether the report has keys at all.
    bool report(const uint8_t *data, size_t bytes) {
        bool mine = false;
        for (unsigned i = 0; i < fieldCount; ++i) {
            Field &f = fields[i];
            if (f.id >= 0 && (!bytes || data[0] != f.id)) continue;
            mine = true;
            f.held = false;
            for (uint32_t n = 0; n < f.number && !f.held; ++n) {
                const uint32_t at = f.start + n * f.size;
                if (at + f.size > bytes * 8) break;
                uint32_t v = 0;
                for (uint32_t b = 0; b < f.size; ++b) v |= uint32_t(data[(at + b) / 8] >> ((at + b) % 8) & 1) << b;
                f.held = f.array ? v == f.value : v != 0;
            }
        }
        return mine;
    }
    uint8_t held() const {
        uint8_t out = 0;
        for (unsigned i = 0; i < fieldCount; ++i) if (fields[i].held) out |= fields[i].button;
        return out;
    }
    void reset() {for (Field &f : fields) f.held = false;}

private:
    struct Field {
        int32_t id;        // the report's number, -1 without one
        uint32_t start, size, number, value;   // bits; an array has `number` places, one of which holds `value` while the key is down
        uint8_t button;
        bool array, held;
    } fields[kFields] = {};
    unsigned fieldCount = 0;
    bool fail() {fieldCount = 0; return false;}
};
}  // namespace liuqinpen
#endif
