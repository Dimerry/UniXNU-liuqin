/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <assert.h>
#include <stdio.h>
#include "ShengBattmgr.h"
#include "BatteryReserve.h"
#include "LiuqinStatus.h"

static uint32_t word(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static void put(uint8_t *p, uint32_t value)
{
    for (unsigned i = 0; i < 4; ++i) p[i] = (uint8_t)(value >> (8 * i));
}

enum {BATTERY = 0x30, USB = 0x32, BOARD = 0x50};
static const struct {int opcode, id; int32_t value;} profile[BmFields] = {
    [BmStatus] = {BATTERY, 0, 1}, [BmPresent] = {BATTERY, 2, 1}, [BmCapacity] = {BATTERY, 4, 7350},
    [BmVoltage] = {BATTERY, 7, 4100000}, [BmCurrent] = {BATTERY, 9, -500000}, [BmTemperature] = {BATTERY, 13, -120},
    [BmCharge] = {BATTERY, 15, 6300000}, [BmTimeToEmpty] = {BATTERY, 21, 6000}, [BmTimeToFull] = {BATTERY, 20, 1200},
    [BmFull] = {BATTERY, 18, 8600000}, [BmDesign] = {BATTERY, 17, 8600000}, [BmCycles] = {BATTERY, 16, 44},
    [BmChargeType] = {BATTERY, 3, 1}, [BmThermalLevel] = {BATTERY, 10, 2}, [BmChargeCurrent] = {BATTERY, 12, 1000000},
    [BmUsbOnline] = {USB, 0, 1}, [BmUsbType] = {USB, 6, 1}, [BmUsbAdapter] = {USB, 7, 1},
    [BmUsbVoltage] = {USB, 1, 9000000}, [BmUsbCurrent] = {USB, 3, 1000000},
    [BmUsbLimit] = {USB, 5, 500000}, [BmUsbMax] = {USB, 4, 3000000},
    [BmRealType] = {BOARD, 0x06, 8}, [BmPowerMax] = {BOARD, 0x2e, 27}, [BmPdVerified] = {BOARD, 0x13, 0},
    [BmInputSuspend] = {BOARD, 0x25, 0}, [BmAuthentic] = {BOARD, 0x03, 1}, [BmSlaveAuthentic] = {BOARD, 0x8b, 0},
    [BmGauge1Remaining] = {BOARD, 0x78, 1}, [BmGauge1Full] = {BOARD, 0x79, 100},
    [BmGauge2Remaining] = {BOARD, 0x98, 1}, [BmGauge2Full] = {BOARD, 0x99, 100},
};

typedef struct {
    int online, type, adapter, real_type, status, suspended;
    int replace, error, timeout;
    int32_t value;
} Supply;

static ShengBatterySnapshot sample(ShengBattmgr *b, Supply v)
{
    uint8_t frame[24];
    const uint32_t prev = b->cycles_done;
    sheng_battmgr_refresh(b, 1);
    while (b->cycles_done == prev) {
        const int field = b->cursor;
        assert(sheng_battmgr_next(b, frame) == sizeof frame);
        assert(word(frame + 8) == (uint32_t)profile[field].opcode);
        assert(word(frame + 16) == (uint32_t)profile[field].id);
        assert(sheng_battmgr_next(b, frame) == 0);
        if (field == v.timeout) {
            sheng_battmgr_timeout(b);
            assert(b->last_timeout == field);
            continue;
        }

        int32_t value = profile[field].value;
        switch (field) {
        case BmUsbOnline: value = v.online; break;
        case BmUsbType: value = v.type; break;
        case BmUsbAdapter: value = v.adapter; break;
        case BmRealType: value = v.real_type; break;
        case BmStatus: value = v.status; break;
        case BmInputSuspend: value = v.suspended; break;
        }
        if (field == v.replace) value = v.value;
        put(frame + 12, word(frame + 16) ^ 0xffu);
        put(frame + 16, (uint32_t)value);
        put(frame + 20, field == v.error);
        assert(sheng_battmgr_receive(b, frame, sizeof frame) == BmIgnored);
        assert(b->in_flight);
        put(frame + 12, (uint32_t)profile[field].id);
        assert(sheng_battmgr_receive(b, frame, sizeof frame - 1) == BmIgnored);
        assert(sheng_battmgr_receive(b, frame, sizeof frame) != BmIgnored);
    }

    ShengBatterySnapshot s;
    sheng_battmgr_snapshot(b, &s);
    return s;
}

int main(void)
{
    ShengBattmgr b;
    sheng_battmgr_init(&b);
    Supply pd = {1, 8, 8, 8, 1, 0, -1, -1, -1, 0};
    ShengBatterySnapshot s = sample(&b, pd);
    assert(s.percent == 74 && s.charge_known && s.charging && !s.fully_charged);
    assert(s.voltage_mv == 4100 && s.current_ma == 500 && s.temperature == -120);
    assert(s.adapter_watts == 27 && s.adapter_ma == 3000);
    uint8_t frame[24];
    assert(sheng_battmgr_next(&b, frame) == 0);
    for (int port = 1; port <= 3; port += 2) {
        sheng_battmgr_init(&b);
        Supply cable = pd;
        cable.type = cable.adapter = cable.real_type = port;
        for (int i = 0; i < 3; ++i) {
            sample(&b, cable);
            assert(sheng_battmgr_next(&b, frame) == sizeof frame);
            assert(word(frame + 8) == SHENG_BATTMGR_OP_USB_SET && word(frame + 16) == 5);
            assert(word(frame + 20) == (port == 1 ? 900000u : 1500000u));
            sheng_battmgr_timeout(&b);
        }
        sample(&b, cable);
        assert(sheng_battmgr_next(&b, frame) == 0);
    }
    puts("USB SDP/CDP retry bound, PD and battery telemetry: PASS");
}
