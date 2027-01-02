#!/usr/bin/env python3
"""Host checks of fast charging: package/ShengChargeAuth.c against a model of liuqin's charger firmware with Xiaomi's gauges and adapter
(property numbers of Xiaomi's kernel source) and with chargers of other makers, the properties package/ShengBattmgr.c reads, and package/ConnectorTemp.h against a model of
the PMIC's converter. What must hold: fast charging is permitted only after both gauges answered right, to a charger that did so too or that has a PPS contract, and while the
connector's temperature reaches the firmware, the battery is not hot and the system is awake; a fast charge that runs, which the firmware
neither ends when it loses the permission nor keeps from starting again, is ended by the firmware's own limit of the current, and the limit is
lifted afterwards; the input never stays suspended without a reason; and nothing sets a voltage or a current."""
import ctypes
import hashlib
import hmac
import os
import re
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SHIM = r"""
#include <stddef.h>
#include <string.h>
#include <stdint.h>
static void adc_command(volatile uint32_t *channel, uint32_t word);
#define BC_COMMAND(channel, word) adc_command(channel, word)
#include "ConnectorTemp.h"
#include "ShengBattmgr.h"
#include "ShengChargeAuth.h"

static uint32_t core[0x3000 / 4], cnfg[0x4000 / 4], obs[0x1000 / 4], chn[0x1000 / 4];
static uint8_t reg[256]; static unsigned code, polls, faulty; static uint32_t foreign;
static void adc_command(volatile uint32_t *channel, uint32_t word) {
    const unsigned op = word >> 27, at = (word >> 4) & 0xff, bytes = (word & 7) + 1;
    channel[BR_STATUS / 4] = 1;
    if (op == BR_OP_EXT_READL) {
        if (channel != obs + BR_OBS_APID_STRIDE * 5 / 4) foreign++;
        if (at == CT_STATUS && reg[at] == 2 && !polls--) {
            const int right = (reg[0x40] & 15) == 3 && reg[0x44] == 0x47 && (reg[0x45] & 15) == 2 && (reg[0x42] & 0x7c) == 0x18 && !(reg[0x43] & 7);
            reg[at] = faulty ? 0x81 : 1; const unsigned v = right ? code : 0x8000; reg[0x50] = (uint8_t)v; reg[0x51] = (uint8_t)(v >> 8);
        }
        uint32_t v = 0; for (unsigned i = 0; i < bytes; ++i) v |= (uint32_t)reg[at + i] << (8 * i);
        channel[BR_RDATA0 / 4] = v;
        return;
    }
    if (channel != chn || at < 0x40 || at + bytes > 0x48) {foreign++; return;}
    for (unsigned i = 0; i < bytes; ++i) reg[at + i] = (uint8_t)(channel[BR_WDATA0 / 4] >> (8 * i));
    if (at == CT_REQUEST) reg[CT_STATUS] = 2;
}
/* Returns ct_read's last answer, or 100 + how often it was busy in *busy. */
int adc_run(unsigned value, unsigned wait, int fault, int *temperature, unsigned *busy, uint32_t *others) {
    struct ct_adc c = {{core, cnfg, 0}, obs, chn, -1};
    int owner = -1;
    core[(BR_APID_MAP + 4 * 5) / 4] = CT_PPID << 8; cnfg[5] = 0;
    memset(reg, 0xa5, sizeof reg); code = value; polls = wait; faulty = (unsigned)fault; foreign = 0; *busy = 0;
    c.apid = bc_find(&c.arbiter, 16, CT_PPID, &owner);
    int rc = c.apid == 5 && owner == 0 ? ct_start(&c) : -1;
    while (!rc && (rc = ct_read(&c, temperature)) == CT_BUSY && ++*busy < 100) rc = 0;
    *others = foreign + ((reg[0x40] & 0xf0) != 0xa0) + ((reg[0x43] & 0xf8) != 0xa0) + ((reg[0x45] & 0xf0) != 0xa0) + ((reg[0x42] & 0x83) != 0x81);
    return rc;
}
static ShengChargeAuth a;
void auth_init(void (*random)(void *, uint32_t), void (*hmac)(const uint8_t *, uint32_t, const uint8_t *, uint32_t, uint8_t *), int standard) {
    const ShengChargeCrypto crypto = {random, hmac};
    sheng_charge_auth_init(&a, random ? &crypto : NULL, standard);
}
void auth_switch(void (*random)(void *, uint32_t), void (*hmac)(const uint8_t *, uint32_t, const uint8_t *, uint32_t, uint8_t *), int mode, uint64_t now) {
    const ShengChargeCrypto crypto = {random, hmac};
    sheng_charge_auth_switch(&a, &crypto, mode != 0, mode == 1 ? ChargeAnyPps : mode == 3 ? ChargePpsUntried : ChargeXiaomiOnly, now);
}
int auth_enabled(void) {return a.enabled;}
int auth_dark(uint64_t now) {return sheng_charge_auth_dark(&a, now);}
void auth_observe(int online, uint64_t now) {sheng_charge_auth_observe(&a, online, now);}
void auth_reconnect(uint64_t now) {sheng_charge_auth_reconnect(&a, now);}
void auth_connector(int32_t tenths) {sheng_charge_auth_connector(&a, tenths);}
void auth_battery(int32_t hundredths, uint64_t now) {sheng_charge_auth_battery(&a, hundredths, now);}
void auth_sleep(int asleep, uint64_t now) {sheng_charge_auth_sleep(&a, asleep, now);}
int auth_may_sleep(void) {return sheng_charge_auth_may_sleep(&a);}
int auth_level(void) {return a.level;}
unsigned auth_outcomes(void) {return a.outcomes;}
int auth_stops(void) {return (int)a.stops;}
void auth_readback(int32_t value) {sheng_charge_auth_readback(&a, value);}
void auth_host(int ready) {a.host_ready = ready;}
uint32_t auth_guard(uint64_t now, uint8_t *out) {return sheng_charge_auth_guard(&a, now, out);}
uint32_t auth_next(uint64_t now, uint8_t *out) {return sheng_charge_auth_next(&a, now, out);}
int auth_exclusive(void) {return sheng_charge_auth_exclusive(&a);}
int auth_receive(const uint8_t *data, uint32_t bytes, uint64_t now) {return sheng_charge_auth_receive(&a, data, bytes, now);}
void auth_timeout(uint64_t now) {sheng_charge_auth_timeout(&a, now);}
uint32_t auth_wait(uint64_t now) {return sheng_charge_auth_wait_ms(&a, now);}
int auth_state(void) {return (int)a.state;}
int auth_written(void) {return a.written;}
uint32_t auth_blocked(void) {return a.blocked;}
int auth_attempts(void) {return a.attempts;}
int auth_standard(void) {return a.standard;}
int auth_host_wait(void) {const int first = !a.host_asked; if (a.state != ChargeHostRole) return 0; a.host_asked = 1; return 1 + first;}
int auth_active(void) {return sheng_charge_auth_active(&a);}
int auth_retries(void) {return (int)a.retries;}
int auth_last(void) {return a.last_result;}
int auth_finished(void) {return a.state == ChargeDone || a.state == ChargeFailed;}
int auth_failed(void) {return a.state == ChargeFailed;}
int auth_moved(void) {return a.moved;}
int auth_result(void) {return a.result;}
/* The board's properties one slow refresh asks for, in order. */
unsigned refresh_properties(uint8_t *out, unsigned moved) {
    ShengBattmgr b; uint8_t q[24], r[24]; unsigned n = 0;
    sheng_battmgr_init(&b); b.moved = (uint8_t)moved; sheng_battmgr_refresh(&b, 1);
    while (sheng_battmgr_next(&b, q)) {
        memcpy(r, q, 12); memcpy(r + 12, q + 16, 4); memset(r + 16, 0, 8);
        if (q[8] == SHENG_BATTMGR_OP_BOARD_GET) out[n++] = q[16];
        if (sheng_battmgr_receive(&b, r, 24) == BmIgnored) return 0;
    }
    return n;
}
"""
FAILED = CHECKS = 0


def check(condition, text):
    global FAILED, CHECKS
    CHECKS += 1
    if not condition:
        FAILED += 1
        print(f'FAIL: {text}')


SOURCE = (ROOT / 'package/ShengChargeAuth.c').read_text()
TABLES = {name: [bytes.fromhex(x) for x in re.findall(r'"([0-9a-f]+)"', body)]
          for name, body in re.findall(r'(\w+)\[\] = \{(.*?)\};', SOURCE, re.S) if '"' in body}
GAUGE_KEY, SEEDS, ADAPTER_KEYS = TABLES['gauge_keys'][0], TABLES['session_seeds'], TABLES['adapter_keys']
# Numbers of Xiaomi's kernel source for this tablet, written out here on their own.
DIGEST, CONNECTOR, AUTHENTIC, REAL_TYPE, VDM, PORT, ADAPTER_ID, SVID, PERMIT, PDO2, VDM_STATE, PUMP, SUSPEND, FAST, SLAVE = 1, 2, 3, 6, 7, 16, 17, 18, 19, 20, 21, 24, 37, 38, 139
LIMIT = 0x3100 + 10                                       # the battery's property 10, written with another opcode
PPS_LIMITS = (12200, 9800, 8600, 7800, 6750, 5750, 5500, 4750, 3900, 2800, 2500, 2000, 1700, 1200, 700, 280)     # the firmware's table, mA
MAY_WRITE = {DIGEST, CONNECTOR, AUTHENTIC, PERMIT, SUSPEND} | {VDM + i for i in range(1, 8)}
# The board's properties from 119 on, as the owner's firmware answers them: per gauge the design's charge, what remains, the full charge, the
# health twice, cycles, the fast charge flag, the highest current and voltage and so on; and of both the voltage, level, temperature and current.
GAUGES = {119: 4310000, 120: 1565000, 121: 3985000, 122: 96, 123: 95, 124: 226, 125: 0, 126: 5000000, 127: 4480, 128: 31, 129: 1000, 130: 1900000, 131: 32,
          132: 31, 133: 33, 134: 40, 135: 1900000, 138: 1, 140: 3985, 141: 40, 142: 32, 143: -1026000, 144: 25, 145: 27, 146: 0, 147: 3984, 148: 39,
          149: 32, 150: -983000, 151: 4290000, 152: 1448000, 153: 3927000, 154: 97, 155: 96, 156: 226, 157: 0, 158: 5000000, 159: 4480, 160: 31,
          161: 1000, 162: 1900000, 163: 32, 164: 31, 165: 33}


def words(data):
    return b''.join(data[i:i + 4][::-1] for i in range(0, 16, 4))


class Tablet:
    """The firmware with what hangs on it, and the owner's loop (ShengBattery.cpp pump)."""

    def __init__(self, lib, crypto, enabled=True, standard=1, moved=0, gauges=None, **supply):
        self.lib, self.now, self.online = lib, 1000, False
        self.moved, self.slave = moved, SLAVE + moved
        self.answers = {prop + moved: value for prop, value in (GAUGES | (gauges or {})).items()} | {118 + i: 58 for i in range(1, moved + 1)}
        self.supply = dict(real=8, port=31, pdo2=0x9c, svid=0x2717, shy=False, genuine=True, contract_ms=0, host=1) | supply
        self.gauges = [GAUGE_KEY, TABLES['gauge_keys'][1]]
        self.props, self.log, self.problems, self.challenge, self.permit = {AUTHENTIC: 0, self.slave: 0}, [], [], None, None
        self.asked = []                                    # the properties read
        self.connector, self.battery, self.refuse, self.silent, self.host_asked, self.host_since = 300, 3000, {}, {}, 0, 0
        self.attached_ms = self.last_battery = 0
        # A fast charge begins with the permission; from then on, with this charger, without it too, whenever the limit is above 2000 mA.
        self.fast = self.low = self.known = False
        self.limit, self.limit_ms, self.back_ms, self.starts = 5400, 0, 0, 0
        self.deaf = False                                  # a level taken without an effect
        self.lazy, self.weak, self.level = 0, False, 3900  # how many fast charges stay at the lowest current; a charger without more; mV
        self.dark, self.dark_until = 3000, 0               # "no supply" is read while suspended, and for how many ms after it; None: it is not
        self.port, self.eager = True, False                # UCSI tells of the cable; the pumps start without the permission from the first
        self.named, self.host_given = 0, False             # the last vendor, which the firmware keeps when the cable is pulled; the data role in this connection
        lib.auth_init(*(crypto if enabled else (type(crypto[0])(), type(crypto[1])())), standard)

    def attach(self, on=True):
        self.online, self.attached_ms, self.fast, self.known, self.host_given = on, self.now, False, False, False
        self.props[PERMIT] = 1 if self.permit else 0      # the firmware keeps what was written
        self.lib.auth_reconnect(self.now)                  # UCSI: another connection
        if on and self.battery is not None:                # read before the supply is noticed (ShengBattery.cpp handle)
            self.lib.auth_battery(self.battery, self.now)
        self.lib.auth_observe(int(on), self.now)

    def look(self):
        """What the owner makes of the firmware's "online" and of the port."""
        online = self.online and self.now >= self.dark_until
        if online or not self.lib.auth_dark(self.now):
            self.lib.auth_observe(int(online), self.now)
        elif self.port:
            self.lib.auth_observe(int(self.online), self.now)

    def switch(self, crypto, mode):
        self.lib.auth_switch(*crypto, mode, self.now)
        self.lib.auth_observe(int(self.online), self.now)

    def firmware(self):
        """The limit of the battery's current, which a level brings down by 200 mA a second, and the charge pumps."""
        level = 0 if self.deaf else self.props.get(LIMIT, 0)
        # Without both marks 2000 mA, whatever else is permitted (the firmware's set_xm_power_supply_properties).
        marked = self.props[AUTHENTIC] == 1 and self.props[self.slave] == 1
        free, passed = 2000 if not marked else 12200 if self.permit else 5400, self.now - self.limit_ms
        want = min(free, PPS_LIMITS[level])
        self.limit = max(want, min(self.limit, free) - passed / 5) if want < self.limit else want
        self.limit_ms = self.now
        contract = self.online and self.now - self.attached_ms >= self.supply['contract_ms'] and self.supply['real'] == 8
        if not contract or self.props.get(SUSPEND) or self.limit <= 2000:
            self.fast = False
        elif not self.fast and (self.permit or self.known or self.eager) and self.now >= self.back_ms:
            self.low = self.lazy > 0
            self.lazy -= self.low
            self.fast = self.known = True
            self.starts += 1

    def answer(self, frame):
        size, op = len(frame), frame[8]
        prop = struct.unpack_from('<I', frame, 16 if size == 24 else 12)[0]
        number = prop
        if op == 0x31:
            prop = 0x3100 + prop
        if self.challenge and not (prop == DIGEST and op == 0x50):
            self.challenge = None      # any other message in between and the firmware answers the wrong challenge
        if self.silent.get(prop):
            self.silent[prop] -= 1
            return None
        def scalar(value=0, result=0):
            return frame[:12] + struct.pack('<IIi', number, value & 0xffffffff, result)
        if op in (0x31, 0x51):
            if prop not in MAY_WRITE | {LIMIT, self.slave}:
                self.problems.append(f'wrote property {prop}')
            if self.refuse.get(prop):
                self.refuse[prop] -= 1
                return scalar(result=-5)
            value = struct.unpack_from('<i', frame, 20)[0]
            if size == 24:
                self.log.append((self.now, prop, value))
                self.props[prop] = value
                if prop == PERMIT:
                    self.permit = value
                if prop == LIMIT and not 0 <= value <= 15:
                    self.problems.append(f'level {value}')
                if prop == SUSPEND:
                    self.back_ms = self.now + 4000             # as long as it takes the firmware to begin anew
                self.firmware()
                if prop == SUSPEND:
                    if value not in (0, 1):
                        self.problems.append(f'suspend {value}')
                    if self.dark is not None:
                        self.dark_until = float('inf') if value else self.now + self.dark
                        self.look()
            if prop == DIGEST:
                self.challenge = (frame[48], frame[16:48])
                return frame
            if VDM < prop <= VDM + 7:
                command = prop - VDM
                if self.supply['host'] == 0 or self.supply['svid'] != 0x2717 or (self.supply['shy'] and not self.host_given):
                    return scalar()       # no answer from this adapter: the state stays
                if command == 4:
                    self.seed = SEEDS.index(words(frame[16:32]))
                if command == 5:
                    self.words = words(frame[16:32])
                self.props[VDM_STATE] = command
            return scalar()
        if prop == DIGEST:
            if not self.challenge or self.challenge[0] != frame[48]:
                self.problems.append('the gauge was asked without its challenge')
                return frame
            digest = hmac.new(self.gauges[frame[48]], self.challenge[1], hashlib.sha256).digest()
            self.challenge = None
            return frame[:12] + struct.pack('<I', DIGEST) + digest + bytes(4)
        if prop == VDM + 5:
            key = ADAPTER_KEYS[self.seed] if self.supply['genuine'] else bytes(32)
            digest = hmac.new(key, self.words + struct.pack('>I', 0xa661), hashlib.sha256).digest()
            return frame[:12] + struct.pack('<I', prop) + words(digest[:16])
        self.asked.append(prop)
        there = self.online and self.now - self.attached_ms >= self.supply['contract_ms']
        if there and self.supply['svid'] and (self.host_given or not self.supply['shy']):
            self.named = self.supply['svid']
        live = {REAL_TYPE: self.supply['real'] if there else 0, PORT: self.supply['port'] if there else 25,
                PDO2: self.supply['pdo2'] if there else 0, PUMP: (650 if self.low or self.weak else 1400) if self.fast else 39,
                PUMP + 1: (560 if self.low or self.weak else 1350) if self.fast else 39, FAST: int(self.fast), 30: self.level, SVID: self.named, ADAPTER_ID: 0xa661}
        if prop in self.answers and prop != self.slave:
            return scalar(self.answers[prop]) if self.answers[prop] is not None else scalar(result=-5)
        return scalar(live[prop] if prop in live else self.props.get(prop, 0))

    def run(self, ms, observe=True):
        lib, out = self.lib, (ctypes.c_uint8 * 52)()
        end, tick, stuck, outcomes = self.now + ms, self.now, 0, lib.auth_outcomes()
        while self.now < end:
            self.firmware()
            if outcomes != lib.auth_outcomes():            # the owner reads everything anew
                outcomes, self.last_battery = lib.auth_outcomes(), float('-inf')
            if self.now >= tick:
                tick += 1000
                if self.online and self.connector is not None:
                    lib.auth_connector(self.connector)
                if self.battery is not None and self.now - self.last_battery >= 10000:
                    self.last_battery = self.now
                    lib.auth_battery(self.battery, self.now)
                    lib.auth_readback(self.props.get(PERMIT, 0))
                    if observe:
                        self.look()
                if self.dark is not None and self.now < self.dark_until + 1000:
                    self.look()
            n = lib.auth_guard(self.now, out)
            if not n:
                if wants := lib.auth_host_wait():
                    self.host_asked += wants == 2
                    host = self.supply['host']
                    self.host_since = self.now if wants == 2 else self.host_since
                    if callable(host):      # by the try's number and how long it has been waited for
                        host = host(self.host_asked, self.now - self.host_since)
                    self.host_given |= host == 1
                    lib.auth_host(1 if host == 1 else host if host is not None and host < 0 else 0 if host is None else -95)
                n = lib.auth_next(self.now, out)
            if n:
                reply = self.answer(bytes(out[:n]))
                if reply is None:
                    self.now += 2000
                    lib.auth_timeout(self.now)
                    continue
                self.now += 2
                if not lib.auth_receive(reply, len(reply), self.now):
                    self.problems.append('an answer was not taken')
                    lib.auth_timeout(self.now)
                continue
            wait = lib.auth_wait(self.now)
            stuck = stuck + 1 if wait == 1 else 0
            if stuck > 50:
                self.problems.append('the owner is called in a circle')
                return self
            self.now = min(self.now + wait if wait else tick, max(tick, self.now + 1), end)
        return self

    def writes(self, prop):
        return [value for _, p, value in self.log if p == prop]


def main():
    with tempfile.TemporaryDirectory() as folder:
        source, library = Path(folder, 'shim.c'), Path(folder, 'shim.so')
        source.write_text(SHIM)
        subprocess.run([os.environ.get('CC') or 'cc', '-std=c11', '-O1', '-Wall', '-Wextra', '-Werror', '-fPIC', '-shared',
                        '-fsanitize=undefined', '-fno-sanitize-recover=undefined', '-I', str(ROOT / 'package'), str(source),
                        str(ROOT / 'package/ShengChargeAuth.c'), str(ROOT / 'package/ShengBattmgr.c'), '-o', str(library)], check=True)
        lib = ctypes.CDLL(str(library))
        now = ctypes.c_uint64
        random_type = ctypes.CFUNCTYPE(None, ctypes.c_void_p, ctypes.c_uint32)
        hmac_type = ctypes.CFUNCTYPE(None, ctypes.c_void_p, ctypes.c_uint32, ctypes.c_void_p, ctypes.c_uint32, ctypes.c_void_p)
        for name, types in {'switch': [random_type, hmac_type, ctypes.c_int, now], 'observe': [ctypes.c_int, now],
                            'reconnect': [now], 'sleep': [ctypes.c_int, now], 'battery': [ctypes.c_int32, now],
                            'guard': [now, ctypes.c_void_p], 'next': [now, ctypes.c_void_p],
                            'receive': [ctypes.c_char_p, ctypes.c_uint32, now], 'timeout': [now], 'wait': [now]}.items():
            getattr(lib, 'auth_' + name).argtypes = types
        lib.auth_blocked.restype = lib.auth_wait.restype = ctypes.c_uint32
        crypto = (random_type(lambda at, count: ctypes.memmove(at, os.urandom(count), count)),
                  hmac_type(lambda key, kn, message, mn, out: ctypes.memmove(
                      out, hmac.new(ctypes.string_at(key, kn), ctypes.string_at(message, mn), hashlib.sha256).digest(), 32)))
        tablets = []

        def tablet(**more):
            tablets.append(Tablet(lib, crypto, **more))
            return tablets[-1]

        # Xiaomi's charger: permission withdrawn first, both gauges, the adapter hears the verdict (compensation, then verified), permission.
        t = tablet(); t.attach(); t.run(20000)
        order = [(p, v) for _, p, v in t.log if p not in (CONNECTOR, LIMIT)]
        check(t.log[1][1:] == (LIMIT, 0) and t.writes(LIMIT) == [0] and order[0] == (PERMIT, 0) and order[-1] == (PERMIT, 1) and t.writes(PERMIT) == [0, 1], f'order of the writes: {order}')
        check(order[1:3] == [(AUTHENTIC, 1), (SLAVE, 1)] and order[-3:-1] == [(VDM + 7, 1), (VDM + 6, 1)], f'verdicts: {order}')
        check(VDM + 8 not in {p for p, _ in order} and lib.auth_attempts() == 1, 'one try, no reverse authentication')
        fed = [when for when, p, _ in t.log if p == CONNECTOR]
        check(15 <= len(fed) <= 21 and fed[0] < next(when for when, p, v in t.log if (p, v) == (PERMIT, 1)), f'connector fed {len(fed)} times')
        check(lib.auth_blocked() == 0 and lib.auth_finished() and not lib.auth_failed(), 'ends permitted')
        given = next(when for when, p, v in t.log if (p, v) == (PERMIT, 1)) - 1000
        check(given < 12000, f'permitted after {given} ms')

        # What takes the permission back, and what brings it back.
        check(t.fast and not t.writes(SUSPEND), 'a fast charge runs')
        t.battery = 4500; t.run(11000); check(t.permit == 0 and lib.auth_blocked() == 32 and not t.fast, 'battery at 45 degrees')
        check(t.writes(SUSPEND) == [1] and t.writes(LIMIT)[-1] == 11, f'the input suspended and the limit lowered: {t.writes(LIMIT)}')
        t.run(60000); check(t.writes(SUSPEND) == [1, 0] and t.starts == 1 and not t.fast and lib.auth_stops() == 1 and not lib.auth_active(), 'and given back, the pumps stay at rest')
        held = [when for when, p, _ in t.log if p == SUSPEND]; check(45000 <= held[1] - held[0] <= 45100, f'for {held[1] - held[0]} ms')
        t.battery = 4300; t.run(11000); check(t.permit == 0 and t.writes(SUSPEND) == [1, 0] and t.starts == 1, 'battery at 43 degrees after 45')
        t.battery = 4200; t.run(11000); check(t.permit == 1 and t.fast and t.props[LIMIT] == 5, 'battery cooled to 42 degrees')
        t.battery = 4000; t.run(11000); check(t.props[LIMIT] == 0 and t.limit == 12200, 'and to 40')
        t.connector = 650; t.run(2300); check(t.permit == 0 and lib.auth_blocked() == 64 and not t.fast, 'connector at 65 degrees')
        check(t.props[CONNECTOR] == 650, 'the firmware has the temperature that stopped it')
        t.connector = 500; t.run(5000); check(t.permit == 1 and t.props[SUSPEND] == 0 and t.props[LIMIT] == 0, 'connector cooled to 50 degrees')
        t.run(5000); check(t.fast, 'and it charges fast again')
        t.connector = -55; t.run(2100); check(t.props[CONNECTOR] == -55 and t.permit == 1, 'a temperature below zero')
        t.connector = None; t.run(9000); check(t.permit == 1, 'the connector unread for 9 s')
        t.run(3000); check(t.permit == 0 and lib.auth_blocked() == 8 and not t.fast, 'the connector unread for longer')
        t.connector = 300; t.run(5000); check(t.permit == 1, 'the connector read again')
        t.refuse = {CONNECTOR: 1000}; t.run(12500); check(t.permit == 0 and not t.fast, 'the firmware refuses the temperature')
        t.refuse = {}; t.run(10000); check(t.permit == 1 and t.fast, 'and takes it again')
        t.battery = None; t.run(80000); check(t.permit == 0 and lib.auth_blocked() == 16 and not t.fast, 'the battery unread')
        t.battery = 3000; t.run(10000); check(t.permit == 1 and t.fast, 'the battery read again')
        # Before a sleep the firmware is told, and then ends it without this side: 12200 mA to 2000 mA by 200 mA a second.
        check(not lib.auth_may_sleep(), 'a permission to be taken back before a sleep')
        cuts, starts = len(t.writes(SUSPEND)), t.starts
        lib.auth_sleep(1, t.now); t.run(30); check(t.permit == 0 and lib.auth_blocked() == 128 and t.props[LIMIT] == 11 and lib.auth_may_sleep(), 'told in 30 ms')
        t.now += 3600000; t.firmware(); check(not t.fast and t.limit == 2000, 'ended while asleep')
        lib.auth_sleep(0, t.now); t.last_battery = 0; t.run(10000)
        check(t.permit == 1 and t.fast and t.props[LIMIT] == 0 and len(t.writes(SUSPEND)) == cuts and t.starts == starts + 1, 'after the wake')
        t.battery = 4500; t.last_battery = 0; t.refuse = {PERMIT: 2, LIMIT: 2}; t.run(5000)
        check(t.permit == 0 and not t.fast, 'a refused withdrawal is repeated')
        t.battery = 3000; t.last_battery = 0; t.silent = {PERMIT: 1}; t.run(9000); check(t.permit == 1, 'an unanswered permission is repeated')
        check(t.host_asked == 1, 'one change of the data role for all of this')
        t.attach(False); t.run(1000); check(t.permit == 0, 'unplugged')
        t.supply['svid'] = 0; t.supply['real'] = 2; before = len(t.log); t.attach(); t.run(30000)
        check(t.permit == 0 and 1 not in [v for _, p, v in t.log[before:] if p == PERMIT], 'an ordinary charger after it')

        # The data role: slow, refused once, never settled.
        t = tablet(host=lambda n, ms: 1 if ms >= 3000 else None); t.attach(); t.run(20000)
        check(t.permit == 1 and 1 in t.writes(VDM + 6) and lib.auth_attempts() == 1, 'the data role after 3 s')
        t = tablet(host=lambda n, ms: 1 if n > 1 else -95); t.attach(); t.run(20000)
        check(t.permit == 1 and 1 in t.writes(VDM + 6) and lib.auth_attempts() == 2, 'the data role refused once: asked for again')
        t = tablet(host=lambda n, ms: None, standard=0); t.attach(); t.run(60000)
        check(t.permit == 0 and lib.auth_attempts() == 3 and t.host_asked == 3 and lib.auth_retries() == 2, 'a data role that never comes')
        # Without a try at Xiaomi's challenge: any charger by its PPS contract alone, and none by a fixed one.
        t = tablet(standard=2); t.attach(); t.run(12000)
        check(t.permit == 1 and not t.host_asked and not any(VDM < p <= VDM + 7 for _, p, _ in t.log) and lib.auth_standard(),
              f'by PPS alone: {[(w, p, v) for w, p, v in t.log if p != CONNECTOR]}')
        t = tablet(standard=2, real=6); t.attach(); t.run(30000); check(t.permit == 0 and not t.host_asked, 'by PPS alone, a fixed contract')
        t = tablet(); t.attach(); t.run(20000); t.switch(crypto, 3); t.run(100); check(t.permit == 0, 'switched to PPS alone')
        t.run(10000); check(t.permit == 1 and lib.auth_standard() and t.host_asked == 1, 'and permitted again by it')

        # Contracts that come late, also after this side has stopped asking.
        for late in (3000, 30000):
            t = tablet(contract_ms=late); t.attach(); t.run(late + 25000); check(t.permit == 1, f'contract after {late} ms')
        t = tablet(real=6, pdo2=0); t.attach(); t.run(20000); check(t.permit == 1, 'a fixed PD contract of a Xiaomi charger')
        # Supplies that get no permission, whatever may be charged with; and with charge-auth=2 also none that is not Xiaomi's.
        fixed = (('a dedicated charger', dict(real=2, svid=0), 0), ('a computer', dict(real=7, svid=0), 0),
                 ('a PD charger with fixed voltages', dict(real=6, svid=0), 1), ('one that keeps its data role', dict(real=6, svid=0, host=0), 2), ('PPS without its offer', dict(svid=0, pdo2=0), 0),
                 ('a counterfeit with fixed voltages', dict(real=6, genuine=False), 3))
        others = (('a PPS charger', dict(svid=0), 1), ('a PPS charger that keeps its data role', dict(svid=0, host=0), 1),
                  ('a counterfeit', dict(genuine=False), 3), ('no data role', dict(host=0), 3))
        for allowed, cases in ((1, fixed), (0, fixed + others)):
            for name, supply, asked in cases:
                t = tablet(standard=allowed, **supply); t.attach(); t.run(60000)
                check(1 not in t.writes(PERMIT) and t.permit == 0 and lib.auth_attempts() == asked, f'{name}: {lib.auth_attempts()} tries')
                check(1 not in t.writes(VDM + 6), f'{name}: not told it is verified')
                check(bool(t.host_asked) == bool(asked), f'{name}: data role')
        # Chargers of other makers with PPS: the permission after the tries at Xiaomi's challenge, and for as long as the contract stands.
        for name, supply, asked in others:
            t = tablet(**supply); t.attach(); t.run(45000)
            check(t.writes(PERMIT) == [0, 1] and lib.auth_attempts() == asked and lib.auth_standard(), f'{name}: {t.writes(PERMIT)}')
            check(1 not in t.writes(VDM + 6) and not lib.auth_failed(), f'{name}: not told it is verified')
        t = tablet(svid=0); t.attach(); t.run(20000); check(t.permit == 1, 'a PPS charger within 20 s')
        t.supply['port'] = 29; t.run(30000); check(t.writes(PERMIT) == [0, 1], 'the port between two requests of the contract')
        t.supply['port'] = 31; t.supply['real'] = 6; t.run(11000); check(t.permit == 0, 'its contract turned into a fixed one')
        t.run(30000); check(t.permit == 0, 'and stays one')
        t.supply['real'] = 8; t.run(21000); check(t.permit == 1, 'and back')
        t.supply['real'] = 6; t.run(10000); t.supply['real'] = 8; t.run(6000); check(t.permit == 1, 'and back at once')
        t.battery = 4500; t.run(11000); check(t.permit == 0, 'a PPS charger and a hot battery')
        t.battery = 3000; t.run(11000); check(t.permit == 1, 'which cooled')
        t.connector = 700; t.run(2100); check(t.permit == 0, 'a PPS charger and a hot connector')
        check(t.host_asked == 1, 'one change of the data role')
        t.attach(False); t.run(1000); check(not t.permit, 'a PPS charger unplugged')
        # A Xiaomi charger that shows its vendor only once the tablet is the data host.
        t = tablet(svid=0); t.attach(); t.run(20000); t.supply['svid'] = 0x2717; t.run(15000)
        check(t.permit == 1 and 1 in t.writes(VDM + 6), 'a vendor that shows late')
        # The 67 W charger as on the tablet (0.2.5): fixed voltages and no vendor until the tablet is the data host, whatever was there before.
        for standard in (1, 0):
            t = tablet(real=6, shy=True, standard=standard); t.attach(); t.run(15000)
            check(t.permit == 1 and 1 in t.writes(VDM + 6) and lib.auth_attempts() == 1 and t.host_asked == 1, f'a charger without a vendor: {t.writes(PERMIT)}')
            took = next(when for when, p, v in t.log if (p, v) == (PERMIT, 1)) - t.attached_ms; check(took < 11000, f'permitted after {took} ms')
            for _ in range(3):
                t.attach(False); t.run(3000); t.attach(); t.run(15000); check(t.permit == 1, 'and at each connection')
        t = tablet(real=6, shy=True, host=lambda n, ms: 1 if n > 1 else -95); t.attach(); t.run(30000)
        check(t.permit == 1 and lib.auth_attempts() == 2, 'the data role refused once')
        t = tablet(real=6, shy=True, host=lambda n, ms: 1 if n > 2 else -95); t.attach(); t.run(60000)
        check(not t.permit and lib.auth_attempts() == 2, 'refused twice: left alone')
        t.attach(False); t.run(3000); t.attach(); t.run(15000); check(t.permit == 1, 'until the next connection')
        # One that is named a little later needs no try of its own; and one that is named by the try, which failed, gets the others.
        t = tablet(real=6, svid=0); t.attach(); t.run(6000); check(not t.host_asked, 'the vendor may still come'); t.supply['svid'] = 0x2717
        t.run(10000); check(t.permit == 1 and lib.auth_attempts() == 1, 'and came')
        for standard in (1, 0):
            t = tablet(real=6, shy=True, standard=standard); t.silent = {VDM_STATE: 1}; t.attach(); t.run(30000)
            check(t.permit == 1 and lib.auth_attempts() == 2, f'named by the try that failed: {lib.auth_attempts()}')
        # After it, what is not Xiaomi's still reads as Xiaomi's vendor: a computer, whose data role the port's owner does not ask for, and others.
        t = tablet(); t.attach(); t.run(20000); t.attach(False); t.run(3000); t.supply.update(real=6, svid=0, host=-95); wrote = len(t.log); t.attach(); t.run(600000)
        check(not t.permit and t.host_asked <= 4 and not {p for _, p, _ in t.log[wrote:]} & {VDM + i for i in range(1, 8)}, 'a computer after a charger of Xiaomi\'s')
        t = tablet(); t.attach(); t.run(20000); t.attach(False); t.run(3000); t.supply['svid'] = 0; t.attach(); t.run(45000)
        check(t.permit == 1 and lib.auth_standard(), 'another maker\'s PPS charger after one of Xiaomi\'s')
        t = tablet(real=6, svid=0, standard=2); t.attach(); t.run(30000); check(not t.host_asked, 'nor where only PPS counts')
        # A gauge that is not Xiaomi's.
        for which in (0, 1):
            t = tablet(svid=0x2717 * which); t.gauges[which] = bytes(32); t.attach(); t.run(60000)
            check(1 not in t.writes(PERMIT) and lib.auth_failed() and lib.auth_attempts() == 0 and lib.auth_blocked() & 2, f'gauge {which + 1}')
        # Firmware that numbers the second gauge otherwise (issue 28: three higher). Its mark goes where that firmware keeps it, or nowhere.
        def scans(t):
            return t.asked.count(168)
        for moved in range(15):
            t = tablet(moved=moved); t.attach(); t.run(20000)
            check(t.permit == 1 and t.fast and t.limit == 12200 and lib.auth_moved() == moved, f'moved by {moved}: {lib.auth_moved()}, {t.limit} mA')
            check([(p, v) for _, p, v in t.log if p in (AUTHENTIC, SLAVE, SLAVE + moved)] == [(AUTHENTIC, 1), (SLAVE + moved, 1)], f'moved by {moved}: the marks')
            took = next(when for when, p, v in t.log if (p, v) == (PERMIT, 1)) - t.attached_ms; check(took < 12000, f'permitted after {took} ms')
        t = tablet(moved=3); t.attach(); t.run(20000); t.props[t.slave] = 0; t.run(100); check(not t.fast and t.limit == 2000, 'one mark alone: 2000 mA, as the issue shows')
        t = tablet(moved=3); t.attach(); t.run(20000)
        for _ in range(3):
            t.attach(False); t.run(3000); t.attach(); t.run(15000)
        check(t.permit == 1 and scans(t) == 1, 'the numbers are looked for once')
        t.switch(crypto, 0); t.run(3000); t.switch(crypto, 1); t.run(20000); check(t.permit == 1 and scans(t) == 1, 'also when it is switched off and on')
        t.battery = 4500; t.run(70000); check(not t.fast and t.limit == 2000 and t.props[LIMIT] == 11, 'heat ends it there as well'); t.battery = 3000; t.run(12000)
        lib.auth_sleep(1, t.now); t.run(30); check(t.permit == 0 and t.props[LIMIT] == 11 and lib.auth_may_sleep(), 'and a sleep'); lib.auth_sleep(0, t.now)
        full = {119: 3985000, 120: 3985000, 151: 3927000, 152: 3927000}
        for moved in (0, 3):
            t = tablet(moved=moved, gauges=full); t.attach(); t.run(20000); check(t.permit == 1 and lib.auth_moved() == moved, f'a full battery: {lib.auth_moved()}')
            t = tablet(moved=moved, gauges={144: None, 146: None, 160: None}); t.silent = {130: 1, 131: 1}; t.attach(); t.run(30000)
            check(t.permit == 1 and lib.auth_moved() == moved, 'some that this firmware does not answer')
            t = tablet(moved=moved, gauges={120: 0, 152: 0}); t.attach(); t.run(9000); check(not t.permit and lib.auth_moved() == -1 and lib.auth_result() == -78, 'an empty battery')
            t.answers |= {120 + moved: 52000, 152 + moved: 49000}; t.run(50000); check(t.permit == 1 and t.fast, 'which has taken some charge')
        unlike = (('further away than is looked', dict(moved=16)), ('the second gauge moved alone', dict(gauges={152: 32, 153: -1026000, 155: 1448000, 156: 3927000, 157: 97})),
                  ('gauges that say nothing', dict(gauges={121: 0, 153: 0})), ('something else where the mark should be', dict(moved=3)))
        for name, more in unlike:
            t = tablet(**more); t.props[t.slave] = 3985 * (more.get('moved') == 3); t.attach(); t.run(600000)
            check({p for _, p, _ in t.log} <= {PERMIT, LIMIT, CONNECTOR, AUTHENTIC, DIGEST} and 1 not in t.writes(PERMIT), f'{name}: {sorted({p for _, p, _ in t.log})}')
            check(lib.auth_blocked() & 2 and lib.auth_failed() and scans(t) == 10 and not t.fast, f'{name}: {scans(t)} times')
        t = tablet(); t.silent = {i: 1 for i in range(120, 168)}; t.attach(); t.run(9000 + 12000); check(scans(t) == 0, 'no answers: given up for now')
        t.silent = {}; t.run(40000); check(t.permit == 1, 'and looked for again')
        # Left permitted by whatever ran before.
        t = tablet(); t.permit = 1; t.props[PERMIT] = 1; t.run(12000); check(t.permit == 0, 'a permission found at the start')
        t.permit = t.props[PERMIT] = 1; t.run(12000); check(t.permit == 0, 'a permission nobody here gave')
        # Unplugged in the middle, at every step of the exchange.
        for ms in range(50, 9000, 370):
            t = tablet(); t.attach(); t.run(ms); t.attach(False); t.run(700); check(not t.permit, f'unplugged after {ms} ms')
            t.attach(); t.run(20000); check(t.permit == 1, f'plugged in again after {ms} ms')
        # The switch: off at the start, on and off while a charger is connected, and in the middle of the exchange.
        t = tablet(enabled=False); t.attach(); t.run(20000); check(not t.log, 'switched off, nothing is written')
        t.switch(crypto, 0); t.run(5000); check(not t.log, 'off once more')
        t.switch(crypto, 1); t.run(20000); check(t.writes(PERMIT) == [0, 1], 'switched on with a charger connected')
        t.switch(crypto, 0); t.run(100); check(t.permit == 0 and t.props[LIMIT] == 11 and lib.auth_enabled(), 'switched off, the limit lowered')
        t.run(45000); check(not t.fast and t.limit == 2000 and not t.writes(SUSPEND), 'ended within 45 s, without suspending the input')
        t.run(600000); check(t.starts == 1 and lib.auth_stops() == 1 and lib.auth_enabled(), 'and stays so for as long as the charger is there')
        fed = [when for when, p, _ in t.log if p == CONNECTOR]; check(t.now - fed[-1] < 2000, 'the firmware still gets the connector\'s temperature')
        t.attach(False); t.run(2000); check(t.props[LIMIT] == 0, 'the limit is lifted when it is gone')
        for real, level in ((8, 11), (6, 0), (3, 0)):       # the gauges stay marked, so the pumps would start by themselves
            t.supply['real'], t.eager, t.starts = real, True, 0; wrote = len(t.log); t.attach(); t.run(120000)
            check(not t.fast and t.starts <= 1 and t.props[LIMIT] == level, f'switched off, the next charger: {real} {t.starts} {t.props[LIMIT]}')
            check({p for _, p, _ in t.log[wrote:]} <= {CONNECTOR, LIMIT, PERMIT} and 1 not in [v for _, p, v in t.log[wrote:] if p == PERMIT], 'only the limit is written')
            t.attach(False); t.run(3000); check(t.props[LIMIT] == 0, 'and lifted again')
        t.supply['real'], t.eager = 8, False; t.attach(); t.run(3000)
        t = tablet(real=6); t.refuse = {AUTHENTIC: 10 ** 9}; t.attach(); t.run(5000); t.switch(crypto, 0); t.run(3000); check(not lib.auth_enabled(), 'no gauge marked: nothing is left')
        t = tablet(); t.attach(); t.run(20000); t.switch(crypto, 0); t.run(50000)
        t.switch(crypto, 2); t.run(20000); check(t.permit == 1, 'on for Xiaomi\'s chargers')
        t.refuse = {PERMIT: 3, LIMIT: 2}; t.switch(crypto, 0); t.run(1500); t.attach(False); t.run(300); t.attach(); t.run(30000)
        check(t.permit == 0 and not t.fast and t.props[LIMIT] == 11, 'switched off against refusals, the cable moved meanwhile')
        # A fast charge that stays at its lowest current is begun once more, twice at most, and only where nothing explains it.
        for dark in (None, 0, 5000):
            t = tablet(); t.dark, t.lazy = dark, 1; t.attach(); t.run(45000); check(t.fast and t.low, 'the lowest current for 30 s')
            t.run(40000); check(t.fast and not t.low and t.permit and t.writes(SUSPEND) == [1, 0], f'begun once more: {t.writes(SUSPEND)}')
            t.run(300000); check(t.writes(SUSPEND) == [1, 0], 'and left alone afterwards')
            t = tablet(); t.dark, t.weak = dark, True; t.attach(); t.run(900000)
            check(t.fast and t.permit and t.writes(SUSPEND) == [1, 0] * 2, f'a weak charger: {t.writes(SUSPEND)}')
            t.attach(False); t.run(30000); t.attach(); t.run(300000); check(t.writes(SUSPEND) == [1, 0] * 4, 'and at the next one anew')
        for name, change in (('nearly full', dict(level=4300)), ('cold', dict(battery=1200)), ('warm', dict(battery=4300))):
            t = tablet(); t.weak = True; vars(t).update(change); t.attach(); t.run(300000)
            check(t.fast and not t.writes(SUSPEND), f'a small current explained: {name}')
        t = tablet(svid=0); t.lazy = 1; t.attach(); t.run(90000); check(t.fast and not t.low, 'another maker\'s charger')
        t = tablet(); t.weak = True; t.attach(); t.run(20000); t.switch(crypto, 0); t.run(100000)
        check(not t.writes(SUSPEND) and not t.fast, 'switched off before that')
        t = tablet(); t.lazy = 1; t.attach(); t.run(55000); t.battery = 4500; t.last_battery = 0; t.run(100000)
        check(not t.fast and not t.props[SUSPEND] and t.permit == 0, 'hot just as it is begun once more')

        # In the warmth less current, with some room between more and less.
        t = tablet(); t.attach(); t.run(20000)
        for battery, connector, level in ((4190, 540, 0), (4200, 540, 5), (4100, 540, 5), (4050, 520, 0), (4340, 300, 5), (4350, 300, 8), (4210, 300, 8),
                                          (4200, 300, 5), (4000, 300, 0), (3000, 550, 5), (3000, 600, 8), (3000, 571, 8), (3000, 570, 5), (3000, 520, 0)):
            t.battery, t.connector = battery, connector; t.run(11000)
            check(t.props[LIMIT] == level and t.permit == 1 and t.fast, f'battery {battery}, connector {connector}: level {t.props[LIMIT]}')
        check(not t.writes(SUSPEND) and t.starts == 1, 'without a break')

        # A level without effect: the input is suspended for heat, given back, and after a minute in vain suspended for as long as it is hot.
        t = tablet(); t.deaf = True; t.attach(); t.run(20000); t.battery = 4500; t.run(100000)
        check(t.fast and not lib.auth_stops() and t.writes(SUSPEND) == [1, 0], f'the pumps start again: {t.writes(SUSPEND)}')
        t.run(25000); check(not t.fast and t.writes(SUSPEND) == [1, 0, 1], 'then the input stays suspended')
        t.run(900000); check(t.writes(SUSPEND) == [1, 0, 1], 'all the time')
        t.battery = 4100; t.run(30000); check(t.props[SUSPEND] == 0 and t.permit == 1 and t.fast, 'until it has cooled')
        t = tablet(); t.deaf = True; t.attach(); t.run(20000); t.switch(crypto, 0); t.run(300000)
        check(t.fast and lib.auth_enabled() and not t.writes(SUSPEND) and lib.auth_active(), 'switched off in vain: watched on')
        fed = [when for when, p, _ in t.log if p == CONNECTOR]; check(t.now - fed[-1] < 2000, 'the firmware still gets the connector\'s temperature')
        t.connector = 660; t.run(5000); check(not t.fast, 'and a hot connector stops it')
        t.attach(False); t.run(3000); t.connector = 300; t.run(5000); check(not t.permit and not t.props[SUSPEND] and not t.props[LIMIT], 'or the end of the supply')
        # A level that is not taken: no fast charge at all; and in the middle of one the input is suspended until it is.
        t = tablet(); t.refuse = {LIMIT: 10 ** 9}; t.attach(); t.run(120000)
        check(1 not in t.writes(PERMIT) and lib.auth_blocked() == 512 and not t.fast, 'without a limit no permission')
        t.refuse = {}; t.run(40000); check(t.permit == 1 and t.fast, 'with it at once')
        t.refuse = {LIMIT: 10 ** 9}; t.switch(crypto, 0); t.run(20000); check(not t.fast and t.props[SUSPEND] == 1, 'switched off and the limit refused')
        t.refuse = {}; t.run(120000); check(not t.fast and t.props[SUSPEND] == 0 and t.props[LIMIT] == 11, 'and taken at last')
        t = tablet(); t.attach(); t.run(20000); t.silent = {LIMIT: 2}; t.battery = 4350; t.run(20000)
        check(t.permit == 1 and t.props[LIMIT] == 8 and not t.writes(SUSPEND), 'two lost answers change nothing')
        # Suspended, the firmware may read "no supply"; the cable may be pulled at every step of it; a refusal and a lost answer.
        t = tablet(); t.dark = 0; t.attach(); t.run(20000); t.battery = 4500; t.run(70000)
        check(not t.fast and t.props[SUSPEND] == 0 and t.permit == 0, 'no supply while suspended')
        t.battery = 4000; t.run(40000); check(t.permit == 1 and t.fast, 'and it goes on afterwards')
        # As on the tablet (0.2.4): no supply is read as soon as the input is suspended, and the port says that the cable is there.
        for dark in (0, 3000, 8000):
            for port in (True, False):
                t = tablet(); t.dark, t.port = dark, port; t.attach(); t.run(30000); t.battery = 4950; t.last_battery = 0
                t.run(5000); check(t.props[SUSPEND] == 1 and t.props[LIMIT] == 11 and not t.permit, f'hot: {t.props[SUSPEND]} {t.props[LIMIT]}')
                t.run(38000); check(t.props[SUSPEND] == 1 and t.limit == 2000, 'suspended until the limit has come down')
                t.run(600000); check(t.starts == 1 and t.props[SUSPEND] == 0 and t.props[LIMIT] == 11 and lib.auth_stops() == 1 and
                                     t.writes(SUSPEND) == [1, 0], f'given back, and the pumps stay out: {t.starts} {t.writes(LIMIT)}')
                t.battery = 3950; t.run(30000); check(t.fast and t.permit and t.props[LIMIT] == 0, 'until it has cooled')
        # The cable pulled without a word from the port: found out by the readings, once these count again.
        for ms in range(0, 70000, 3700):
            t = tablet(); t.port = False; t.attach(); t.run(20000); t.connector = 700; t.run(ms); t.online = False; t.run(75000)
            check(not t.permit and not t.props.get(SUSPEND) and not t.props[LIMIT] and lib.auth_blocked() & 1, f'pulled unseen after {ms} ms')
        # Pumps that start by themselves with a charger that was never permitted: kept out as well while it is hot, and asleep.
        for more in (dict(genuine=False), dict(svid=0)):
            t = tablet(standard=0, **more); t.eager = True; t.attach(); t.run(20000)
            check(t.fast and not t.permit and t.props[LIMIT] == 0 and not t.writes(SUSPEND), 'without the permission, as the firmware does')
            t.connector = 660; t.run(60000); check(not t.fast and t.props[LIMIT] == 11 and t.props[SUSPEND] == 0, 'hot')
            t.attach(False); t.run(3000); check(t.props[LIMIT] == 0, 'unplugged'); t.attach(); t.run(80000)
            check(not t.fast and t.props[LIMIT] == 11 and t.props[SUSPEND] == 0, 'plugged in again while it is hot')
            t.connector = 300; t.run(30000); check(t.fast and t.props[LIMIT] == 0, 'cooled')
            lib.auth_sleep(1, t.now); t.run(50000); check(not t.fast and lib.auth_may_sleep(), 'asleep'); lib.auth_sleep(0, t.now)
        # On from the start: no fast charge, the firmware's own neither, before both temperatures are there, also when one never comes.
        for more in (dict(svid=0), dict(), dict(standard=0, svid=0), dict(real=6, shy=True)):
            for missing in ('connector', 'battery'):
                t = tablet(**more); t.eager = True; setattr(t, missing, None); t.attach(); t.run(30000); t.starts = 0; worst = 0
                for _ in range(120):
                    t.run(1000); worst = max(worst, t.limit if t.supply['real'] == 8 else 0)
                check(1 not in t.writes(PERMIT) and not t.fast and not t.starts and worst <= 2000, f'{more}, no {missing}: {t.starts} {worst}')
                check(not t.writes(SUSPEND) and lib.auth_attempts() <= 3, f'{more}, no {missing}: charges on: {t.writes(SUSPEND)}')
                setattr(t, missing, 300 if missing == 'connector' else 3000); t.run(20000)
                check(t.props[LIMIT] == 0 and (t.permit == 1 or more.get('standard') == 0), f'{more}, {missing} there: {t.props[LIMIT]} {t.permit}')
        for ms in range(0, 60000, 1130):
            t = tablet(); t.attach(); t.run(20000); t.connector = 700; t.run(ms); t.attach(False); t.run(3000); t.connector = 300; t.run(2500)
            check(not t.permit and not t.props.get(SUSPEND) and not t.fast and t.props[LIMIT] == 0, f'unplugged {ms} ms after it got hot')
            t.attach(); t.run(25000); check(t.permit == 1 and t.fast and not t.props.get(SUSPEND), f'and plugged in again, {ms}')
        for ms in range(0, 60000, 2110):
            t = tablet(); t.attach(); t.run(20000); t.switch(crypto, 0); t.run(ms); t.attach(False); t.run(1500)
            check(not t.permit and not t.props[LIMIT], f'unplugged {ms} ms after it was switched off')
            t = tablet(); t.attach(); t.run(20000); t.switch(crypto, 0); t.run(ms); t.switch(crypto, 1); t.run(25000)
            check(t.permit == 1 and t.fast and not t.props[LIMIT], f'on again {ms} ms after it was switched off')
        for fault in ('refuse', 'silent'):
            for count in (1, 3):
                t = tablet(); t.attach(); t.run(20000); setattr(t, fault, {SUSPEND: count, PUMP: 1}); t.connector = 700; t.run(80000)
                check(not t.fast and t.props[SUSPEND] == 0, f'{fault} {count}: {t.writes(SUSPEND)}')
        # Asleep and awake in turn, also hot when it falls asleep: then the input is given back first.
        t = tablet(); t.attach(); t.run(20000)
        for _ in range(5):
            lib.auth_sleep(1, t.now); t.run(30); check(lib.auth_may_sleep(), 'asleep'); t.run(4000); lib.auth_sleep(0, t.now); t.run(12000)
            check(t.fast and t.permit, 'awake')
        t.refuse = {LIMIT: 2}; lib.auth_sleep(1, t.now); t.run(300); check(not lib.auth_may_sleep(), 'not before the limit is taken')
        t.run(4000); check(lib.auth_may_sleep(), 'which it is at the third try'); lib.auth_sleep(0, t.now); t.run(12000)
        t.battery = 4500; t.last_battery = 0; t.run(3000); check(t.props[SUSPEND] == 1, 'hot')
        lib.auth_sleep(1, t.now); t.run(30); check(t.props[SUSPEND] == 0 and t.props[LIMIT] == 11 and lib.auth_may_sleep(), 'and asleep')

        t = tablet(svid=0); t.attach(); t.run(20000); check(t.permit == 1, 'a PPS charger')
        t.switch(crypto, 2); t.run(20000); check(t.permit == 0, 'which Xiaomi\'s alone leaves out')
        t.switch(crypto, 1); t.run(20000); check(t.permit == 1, 'and 1 takes in again')
        for ms in range(50, 9000, 450):
            t = tablet(); t.attach(); t.run(ms); t.switch(crypto, 0); t.run(8000)
            check(t.permit == 0 and (t.props[LIMIT] == 11 or not lib.auth_enabled()), f'switched off after {ms} ms')
            t.switch(crypto, 1); t.run(20000); check(t.permit == 1, f'and on again after {ms} ms')
        for t in tablets:
            on = [when for when, p, v in t.log if p == SUSPEND and v]
            check(all(b - a >= 1000 for a, b in zip(on, on[1:])), 'the input is not suspended again at once')
            check(not t.problems, f'{t.supply}: {sorted(set(t.problems))}')

        properties = (ctypes.c_uint8 * 32)()
        for moved in (0, 3):
            n = lib.refresh_properties(properties, moved)
            check(list(properties[:n]) == [120 + moved, 121 + moved, 152 + moved, 153 + moved, 6, 46, 19, 3, 139 + moved, 37,
                                               53, 54, 58, 59, 57, 55, 65],   # the last seven: the pen's
                  f'board properties read: {list(properties[:n])}')

        temperature, busy, others = ctypes.c_int(), ctypes.c_uint(), ctypes.c_uint32()
        def adc(value, wait=0, fault=0):
            rc = lib.adc_run(value, wait, fault, ctypes.byref(temperature), ctypes.byref(busy), ctypes.byref(others))
            check(others.value == 0, 'the converter\'s other bits and registers stay')
            return rc, temperature.value
        def code(ohms):
            return round(0x4000 * ohms / (ohms + 100000))
        for ohms, celsius in ((355598, 0), (209390, 10.24), (100000, 25.6), (52940, 39.936), (34590, 50.176), (24033, 59.392), (19776, 64.512), (9858, 83.968)):
            rc, value = adc(code(ohms), 2)
            check(rc == 0 and busy.value == 2 and -60 <= value - celsius * 1000 <= 160, f'{ohms} ohm: {value} for {celsius}')
        check([adc(v)[0] for v in (0, 100, 0x3fff, 0x4000, 0x8000)] == [6, 6, 5, 5, 5], 'no sensor, a short, no data')
        check(adc(0x2000, 0, 1)[0] == 4, 'a failed conversion')
    if not FAILED:
        print(f'fast charging: PASS ({CHECKS} checks)')
    return FAILED != 0


if __name__ == '__main__':
    sys.exit(main())
