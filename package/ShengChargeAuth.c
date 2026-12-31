/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "ShengChargeAuth.h"

#ifndef LIUQIN_CHARGE_AUTH_REVISION
#define LIUQIN_CHARGE_AUTH_REVISION "unmarked"
#endif
const char *sheng_charge_auth_revision(void) {return LIUQIN_CHARGE_AUTH_REVISION;}
#include <string.h>

enum {Owner = 32778, Get = 0x50, Set = 0x51, SetBattery = 0x31};
/* The firmware's own properties, as liuqin numbers them. */
enum {VerifyDigest = 1, ConnectorTemperature = 2, Authentic = 3, RealType = 6, VdmBase = 7 /* + a command of the adapter: version 1,
      voltage 2, temperature 3, session seed 4, challenge 5, verified 6, compensation 7 */, PortState = 16, AdapterId = 17,
      AdapterSvid = 18, PdVerified = 19, Pdo2 = 20, VdmState = 21, Pump1Current = 24, InputSuspend = 37,
      Gauge1Remaining = 120, SlaveAuthentic = 139, Gauge2Remaining = 152 /* these three and all from 119 on: plus moved */};
enum {ChargeLimit = 10};             /* of the battery's properties: Xiaomi's thermal level, 0 to 15 */
enum {VdmSeed = 4, VdmChallenge = 5, VdmVerified = 6, VdmCompensation = 7};
enum {TypePd = 6, TypePps = 8, SinkReady = 31, XiaomiSvid = 0x2717, BothGauges = 3, NoHost = -95 /* the data role was refused */};
enum {ForState, ForPermission, ForLevel, ForConnector, ForSuspend, ForResume, ForCheck};   /* what the request in flight is for */
enum {
    ContractPollMs = 250, OffPollMs = 3000, ContractWaitMs = 8000, HostWaitMs = 8000, Attempts = 3,
    UnnamedMs = 2500,                                    /* a PD charger without a vendor: how long that may still come by itself */
    ConnectorFreshMs = 10000, BatteryFreshMs = 75000,    /* the owner reads them every second and every minute at least */
    BatteryHot = 4500, BatteryCool = 4200,               /* hundredths of a degree */
    ConnectorHot = 650, ConnectorCool = 500,             /* tenths */
    DarkMs = 15000,                                      /* after a suspended input the firmware still sees no supply for some seconds */
    StopHoldMs = 1000, StopCutMs = 45000,                /* the input suspended to begin anew; for heat, until the limit has come down */
    StopCheckMs = 3000, StopQuiet = 3, StopWatchMs = 30000,   /* the pumps are looked at; at rest three times; then now and then */
    StopVainMs = 60000,                                  /* the limit comes down by 200 mA a second, from 10800 mA to 2000 mA */
    LevelStopped = 11, LevelTries = 5,
    PumpRuns = 200,                                      /* mA; 39 is read while it stands still, 450 and more while it runs */
    PumpsLow = 1500, LowMs = 45000, Restarts = 2,        /* both pumps: 1000 to 1350 mA at the lowest current, 2800 as it should be */
    LowBatteryMv = 4200, LowBatteryCold = 1500, LowBatteryHot = 4200, RestartOverMs = 20000,
    GaugeFullLow = 1000000, GaugeFullHigh = 6000000, GaugeRemainingLow = 10000,     /* uAh; 3985000 and 3927000 on the owner's tablet */
    NumbersSilent = 6, NumbersTries = 10, NumbersAgainMs = 30000
};
/* What ends a fast charge that runs. Without a contract the firmware ends it by itself. Heat, or what might hide it, does so at once. */
enum {
    StopHot = ChargeBatteryHot | ChargeConnectorHot | ChargeLimitUnknown, StopHeat = StopHot | ChargeConnectorUnknown | ChargeBatteryUnknown,
    StopReasons = StopHeat | ChargeAsleep | ChargeSwitchedOff
};
/* Less current before it gets too hot: from which temperatures (hundredths of the battery, tenths of the connector), and by how much it
 * has to cool for more. The levels are the firmware's own, for a PPS charger 5750 and 3900 mA into the battery. */
static const struct {uint8_t level; int16_t battery, connector;} warm[] = {{5, 4200, 550}, {8, 4350, 600}};
enum {WarmSteps = sizeof warm / sizeof *warm, WarmBattery = 150, WarmConnector = 30};
static const uint8_t diagnostic_properties[ChargeDiagnosticCount] = {
    AdapterSvid, Pdo2, AdapterId, 45 /* the most an APDO offers */, 46 /* adapter watts */, 38 /* fast charge mode */,
    44 /* quick charge type */, RealType, 22, 23 /* charge pumps present */, 24, 25 /* their input currents */, 27 /* and voltage */,
    30 /* battery voltage */, PortState, VdmBase + 1, VdmBase + 2, VdmBase + 3
};
/* Public protocol constants from xiaomi-mipps-auth. */
static const char *const gauge_keys[] = {
    "45f0f5a023b09a7437d9b85a6ea2033539321d5437b9543f3f2292e0c966d675",
    "02b3a85ea4c1a6db6fbd1fd5767c1a42314f37ba7c9460c9ed79a12bb2b5d99c"
};
static const char *const session_seeds[] = {
    "d6e9770506c7f5f4df7a40008c7467b8", "09604eb9ad37e17bd6b2a4f2a3515984",
    "f6295ce3bde8678c9ffeab616098aba0", "ae0c8ee9b05ba233799badcb9fa22b41",
    "56b7470c9d6f22ca003e40326fa77eb5", "6019b457cd77fd5fedffdc3d0ed06106",
    "09e47c32760fb2facfc5843df0716465", "a601934c1403bfd955ebd77f509ba17f",
    "3e02b44e19dc24f438e62f026ade4aa7", "343d6b41b900beb4c8bf0e8fa7df8c13"
};
static const char *const adapter_keys[] = {
    "5c4d4179da1501ed11747492e26083d96b8fbc73c82e7bdf5d3255c2a036a1dc",
    "4554ea907fc3250d2078bd6277d6cf0cb823e62258d087378af29c466b101026",
    "83d30625cb0f7ce6d49649ff4cfcf9cebe62469b57e31ba62d01de2810ff621a",
    "a1447305166b4a786df5ddd707a8360a7328ced7038487607fa21128a15d1864",
    "e4fb00afd15186af1a44502005d3d1b0b1e9d1a636a51c26349422e7dbadc273",
    "46b8cae9a46a3254ee551282cf07b7bb6b2ef12bf615463c239bb63b984e42a9",
    "eaf45b6ff3ccce769e82bd0b007b69c406a66b98f427a2bbe455d1ffcb1ecdcc",
    "e787db568b7d704d29cc50a2bb1e971f6f1fd7fe9604deb4d4a1a7a72c63ff42",
    "b5f704a75d0db54a0b5e731779949b321105adc9d5c0858c50efc9bf92892cf4",
    "df47cc3249833bdefeb4a04a257489fc7500d827b2b66b2689bded7ffe49465e"
};
static uint32_t get32(const uint8_t *p) {return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;}
static void put32(uint8_t *p, uint32_t v) {p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);}
static unsigned nibble(char c) {return c <= '9' ? (unsigned)(c - '0') : (unsigned)(c - 'a' + 10);}
static void unhex(uint8_t *out, const char *hex, unsigned count) {
    for (unsigned i = 0; i < count; ++i) out[i] = (uint8_t)(nibble(hex[2*i]) << 4 | nibble(hex[2*i+1]));
}
static int equal(const uint8_t *a, const uint8_t *b, unsigned count) {
    uint8_t difference = 0;
    for (unsigned i = 0; i < count; ++i) difference |= a[i] ^ b[i];
    return difference == 0;
}
static uint32_t request(ShengChargeAuth *a, uint8_t *out, uint32_t opcode, uint32_t property, unsigned bytes) {
    memset(out, 0, SHENG_CHARGE_REQUEST_BYTES);
    put32(out, Owner); put32(out + 4, 1); put32(out + 8, opcode);
    put32(out + (bytes == 24 ? 16 : 12), property);
    a->pending = 1; a->opcode = opcode; a->property = property; a->pending_bytes = bytes;
    if (opcode == Get) a->reads++; else a->writes++;
    return bytes;
}
static uint32_t scalar(ShengChargeAuth *a, uint8_t *out, uint32_t opcode, uint32_t property, uint32_t value) {
    request(a, out, opcode, property, 24); put32(out + 20, value); return 24;
}
/* VDM words are little endian integers whose hex spelling is the wire octets. */
static void vdm_words(uint8_t *out, const uint8_t *bytes) {
    for (unsigned i = 0; i < 16; i += 4)
        for (unsigned j = 0; j < 4; ++j) out[i+j] = bytes[i+3-j];
}
static void diagnostics(ShengChargeAuth *a, int result) {
    a->state = ChargeDiagnostics; a->result = result; a->diagnostic_cursor = 0; a->diagnostic_due = 0;
    memset(a->challenge, 0, sizeof a->challenge);
    memset(a->expected, 0, sizeof a->expected);
}
static void decided(ShengChargeAuth *a, int result) {a->outcomes++; a->parked = 0; diagnostics(a, result);}
static unsigned tries_allowed(const ShengChargeAuth *a) {
    if (a->diagnostic[ChargeAdapterSvid] == XiaomiSvid) return Attempts;
    return !a->diagnostic[ChargeAdapterSvid] && a->diagnostic[ChargeRealType] == TypePd && a->adapter_result == NoHost ? 2 : 1;
}
/* Asked again for a while, then with each refresh. */
static void no_contract(ShengChargeAuth *a, uint64_t now) {
    if (a->leaving) {a->contract_step = 0; a->due_ms = now + OffPollMs; return;}
    if (a->standard) {a->standard = 0; a->deadline_ms = now + ContractWaitMs;}
    a->contract_step = 0;
    if (now < a->deadline_ms) {a->due_ms = now + ContractPollMs; return;}
    a->parked = 1; diagnostics(a, a->adapter_result);
}
static void failure(ShengChargeAuth *a, int result, uint64_t now) {
    if (a->state == ChargeNumbers) {a->number_cursor++; return;}        /* not every firmware has them all */
    a->errors++; a->last_result = result;
    if (a->state >= ChargeGaugeCheck && a->state <= ChargeGaugeMark) {
        if (a->tries < 10) {a->retries++; a->state = ChargeGaugeChallenge; a->due_ms = now + 200; return;}
    } else if (a->state == ChargeContract) {    /* not an answer about the adapter: asked again like a contract that is not there yet */
        no_contract(a, now); return;
    } else {
        a->adapter_result = result;
        const int again = a->attempts < tries_allowed(a);
        /* once more, or as another maker's charger, or it may have shown its vendor meanwhile: either way its contract first */
        if (again || a->allow_standard || !a->diagnostic[ChargeAdapterSvid]) {
            a->retries += (uint32_t)again; a->state = ChargeContract; a->contract_step = 0;
            a->due_ms = now + (again ? 1000u * a->attempts : 0u); a->deadline_ms = a->due_ms + ContractWaitMs; return;
        }
    }
    decided(a, result);
}
/* A gauge's charge: what remains of it, what it holds when full, and its health in percent. */
static int gauge_at(const int32_t *number) {
    const int32_t remaining = number[0], full = number[1], health = number[2];
    return full >= GaugeFullLow && full <= GaugeFullHigh && remaining >= GaugeRemainingLow && remaining <= full + full / 8 && health >= 0 && health <= 1000;
}
/* Both gauges at the same distance from where the owner's firmware has them, so that what lies between them has moved as much. */
static int8_t numbers_moved(const int32_t *numbers) {
    enum {First = Gauge1Remaining - ChargeNumbersFirst, Second = Gauge2Remaining - ChargeNumbersFirst, Most = ChargeNumbersCount - Second - 3};
    for (int by = 0; by <= Most; ++by)
        if (gauge_at(numbers + First + by) && gauge_at(numbers + Second + by)) return (int8_t)by;
    return -1;
}
static void numbers_begin(ShengChargeAuth *a, uint64_t now) {
    a->state = ChargeNumbers; a->numbers_ms = now + NumbersAgainMs; a->number_cursor = a->number_silent = 0; a->number_tries++;
    for (unsigned i = 0; i < ChargeNumbersCount; ++i) a->numbers[i] = ChargeNumberUnread;
}
static uint32_t authentic(const ShengChargeAuth *a) {return a->slave ? SlaveAuthentic + (uint32_t)a->moved : Authentic;}
static void gauge_done(ShengChargeAuth *a, uint64_t now) {
    a->gauge_verified |= 1u << a->slave; a->marked = 1;
    a->tries = 0;
    a->due_ms = now + 500;
    if (!a->slave) {
        a->slave = 1; a->state = ChargeGaugeCheck;
        if (a->moved < 0) numbers_begin(a, now);
        return;
    }
    a->state = ChargeContract; a->contract_step = 0; a->deadline_ms = a->due_ms + ContractWaitMs;
}
/* The contract is there and the adapter may be one of Xiaomi's: its challenge. */
static void adapter_begin(ShengChargeAuth *a, uint64_t now) {
    uint8_t seed; a->crypto.random(&seed, 1); a->seed_index = seed % 10;
    a->attempts++; a->matched = 0; a->state = ChargeHostRole; a->host_ready = a->host_asked = 0; a->deadline_ms = now + HostWaitMs;
}
/* The supply's kind and the port's state, then the adapter's vendor. Whatever is missing may still come: the first contract is a fixed
 * one, the vendor is asked for after it. The firmware asks for it only as the data host, which the tablet is not at first: Xiaomi's 33 W
 * charger gets named without this side, the 67 W one stays without a vendor. So a PD charger without one is tried as well, and the data
 * role that this takes gets it named. The firmware also keeps the last vendor when the cable is pulled (the 67 W charger was
 * recognised as soon as the 33 W one had been there), so 0x2717 may be read from anything after a charger of Xiaomi's. A computer keeps
 * its data role all the same: the port's owner refuses the request (QcomUcsi.h). */
static void contract(ShengChargeAuth *a, uint32_t value, uint64_t now) {
    static const uint8_t slot[4] = {ChargeRealType, ChargePortState, ChargePdo2, ChargeAdapterSvid};
    a->diagnostic[slot[a->contract_step]] = (int32_t)value; a->diagnostic_valid |= 1u << slot[a->contract_step];
    if (a->leaving) {no_contract(a, now); return;}          /* switched off, only the supply's kind matters (fast) */
    const int pps = a->diagnostic[ChargeRealType] == TypePps;
    int go = 0;
    switch (a->contract_step) {
    case 0: go = value == TypePd || value == TypePps; break;
    case 1: go = value == SinkReady || a->standard; break;  /* a PPS contract is asked for anew all the time while it charges */
    case 2: go = value || !pps; break;
    default:
        if (!value && !pps && !a->unnamed_ms) a->unnamed_ms = now;
        if ((value == XiaomiSvid || pps || (!value && now - a->unnamed_ms >= UnnamedMs)) &&
            a->allow_standard != ChargePpsUntried && a->attempts < tries_allowed(a)) {
            adapter_begin(a, now); return;
        }
        if (pps && (a->attempts || a->allow_standard == ChargePpsUntried) && a->allow_standard) {   /* looked at again with each refresh */
            if (!a->standard) {a->standard = 1; a->outcomes++;}
            a->parked = 1; diagnostics(a, 0); return;
        }
    }
    if (go) a->contract_step++; else no_contract(a, now);
}
void sheng_charge_auth_init(ShengChargeAuth *a, const ShengChargeCrypto *crypto, int allow_standard) {
    memset(a, 0, sizeof *a);
    a->written = a->level = a->moved = -1; a->allow_standard = (uint8_t)allow_standard;
    if (crypto) {a->crypto = *crypto; a->enabled = crypto->random && crypto->hmac;}
}
void sheng_charge_auth_reconnect(ShengChargeAuth *a, uint64_t now) {
    const ShengChargeAuth old = *a;
    sheng_charge_auth_init(a, &old.crypto, old.allow_standard);
    a->generation = old.generation; a->due_ms = now;
    a->outcomes = old.outcomes; a->permissions = old.permissions; a->connector_fed = old.connector_fed;
    a->battery_hundredths = old.battery_hundredths; a->battery_ms = old.battery_ms; a->battery_hot = old.battery_hot;
    a->connector_tenths = old.connector_tenths; a->connector_hot = old.connector_hot; a->asleep = old.asleep;
    a->leaving = old.leaving; a->marked = old.marked; a->connector_ms = old.connector_ms;
    a->level = old.level; a->level_tries = old.level_tries; a->level_due_ms = old.level_due_ms; a->warm_step = old.warm_step;
    a->running = old.running; a->stop = old.stop; a->cut = old.cut; a->vain = old.vain; a->quiet = old.quiet; a->stops = old.stops;
    a->stop_due_ms = old.stop_due_ms; a->stop_since_ms = old.stop_since_ms; a->dark_until_ms = old.dark_until_ms;
    a->restarts = old.restarts; a->restarts_here = old.restarts_here; a->restart_ms = old.restart_ms;
    a->moved = old.moved; memcpy(a->numbers, old.numbers, sizeof a->numbers);
    if (old.pending) {
        a->pending = a->cancelled = 1;
        a->opcode = old.opcode; a->property = old.property; a->pending_bytes = old.pending_bytes;
    }
}
void sheng_charge_auth_switch(ShengChargeAuth *a, const ShengChargeCrypto *crypto, int on, int allow_standard, uint64_t now) {
    if (!on && !a->enabled) return;
    a->crypto = *crypto; a->allow_standard = (uint8_t)allow_standard; a->leaving = !on;
    const uint8_t online = a->online;
    sheng_charge_auth_reconnect(a, now);
    if (!on && online) {a->online = 1; a->state = ChargeContract;}      /* a fast charge that runs is still to be stopped */
}
void sheng_charge_auth_observe(ShengChargeAuth *a, int online, uint64_t now) {
    if (!online) {
        /* The cable is gone (sheng_charge_auth_dark): a suspended input is given back first, for the next one. */
        if (a->stop == ChargeStopSuspend) {a->stop = ChargeStopResume; a->stop_due_ms = now;}
        if (a->stop == ChargeStopHeld && !a->vain) a->stop = ChargeStopResume;      /* after its second */
        if (a->stop && a->stop != ChargeStopCheck) return;
        a->running = a->stop = a->vain = a->quiet = 0;
        if (now - a->restart_ms > RestartOverMs) a->restarts_here = 0;      /* a pulled cable, not the suspended input */
        if (a->online) sheng_charge_auth_reconnect(a, now);
        return;
    }
    if (!a->enabled) return;
    if (!a->online) {
        a->online = 1; a->generation++; a->state = a->leaving ? ChargeContract : ChargeGaugeCheck; a->due_ms = now;
    } else if (a->state == ChargeFailed && a->slave && a->moved < 0 && a->number_tries < NumbersTries && now >= a->numbers_ms) {
        numbers_begin(a, now); a->due_ms = now;         /* an empty battery has nothing to know its gauges by */
    } else if ((a->state == ChargeDone || a->state == ChargeFailed) && a->parked) {
        a->parked = 0; a->state = ChargeContract; a->contract_step = 0; a->due_ms = a->deadline_ms = now;
    } else if (a->state == ChargeDone || a->state == ChargeFailed) {
        a->diagnostic_due = 1;
    }
}
static void warmth(ShengChargeAuth *a) {
    while (a->warm_step < WarmSteps &&
           (a->battery_hundredths >= warm[a->warm_step].battery || a->connector_tenths >= warm[a->warm_step].connector)) a->warm_step++;
    while (a->warm_step && a->battery_hundredths <= warm[a->warm_step-1].battery - WarmBattery &&
           a->connector_tenths <= warm[a->warm_step-1].connector - WarmConnector) a->warm_step--;
}
void sheng_charge_auth_connector(ShengChargeAuth *a, int32_t tenths) {
    a->connector_tenths = tenths; a->connector_due = 1;
    if (tenths >= ConnectorHot) a->connector_hot = 1; else if (tenths <= ConnectorCool) a->connector_hot = 0;
    warmth(a);
}
void sheng_charge_auth_battery(ShengChargeAuth *a, int32_t hundredths, uint64_t now) {
    a->battery_hundredths = hundredths; a->battery_ms = now;
    if (hundredths >= BatteryHot) a->battery_hot = 1; else if (hundredths <= BatteryCool) a->battery_hot = 0;
    warmth(a);
}
void sheng_charge_auth_sleep(ShengChargeAuth *a, int asleep, uint64_t now) {
    if (a->asleep && !asleep && a->stop == ChargeStopCheck) a->stop_since_ms = a->stop_due_ms = now;     /* nobody has looked meanwhile */
    a->asleep = asleep != 0;
}
void sheng_charge_auth_readback(ShengChargeAuth *a, int32_t value) {
    if (a->enabled && value && !a->written) {a->written = -1; a->write_due_ms = 0;}    /* permitted, and not by this side */
}
int sheng_charge_auth_exclusive(const ShengChargeAuth *a) {
    return a->state == ChargeGaugeDigest || (a->state >= ChargeVdmWrite && a->state <= ChargeVerified);
}
static uint32_t blocked(const ShengChargeAuth *a, uint64_t now) {
    return (a->online ? 0u : ChargeNoSupply) | (a->gauge_verified == BothGauges ? 0u : ChargeGaugesOpen) |
           (a->adapter_verified || a->standard ? 0u : ChargeAdapterOpen) | (a->battery_hot ? ChargeBatteryHot : 0u) |
           (a->connector_ms && now - a->connector_ms <= ConnectorFreshMs ? 0u : ChargeConnectorUnknown) |
           (a->battery_ms && now - a->battery_ms <= BatteryFreshMs ? 0u : ChargeBatteryUnknown) |
           (a->connector_hot ? ChargeConnectorHot : 0u) | (a->asleep ? ChargeAsleep : 0u) |
           (a->leaving ? ChargeSwitchedOff : 0u) | (a->level < 0 ? ChargeLimitUnknown : 0u);
}
/* The input is suspended, or about to be. */
static int cutting(const ShengChargeAuth *a) {return a->stop >= ChargeStopSuspend && a->stop <= ChargeStopResume;}
int sheng_charge_auth_dark(const ShengChargeAuth *a, uint64_t now) {return a->enabled && (cutting(a) || now < a->dark_until_ms);}
/* A fast charge that runs or may: one permitted here, or a PPS contract, with which the firmware starts the pumps also by itself, at up to
 * 5400 mA into the battery. */
static int fast(const ShengChargeAuth *a) {
    return a->running || (a->online && a->diagnostic_valid >> ChargeRealType & 1 && a->diagnostic[ChargeRealType] == TypePps);
}
/* Why it may not go on. What the firmware does by itself is kept at 2000 mA as well until both temperatures are known; only a limit that
 * the firmware does not take is no reason to suspend the input of a charger that was never permitted. */
static uint32_t reasons(const ShengChargeAuth *a, uint32_t why) {
    return why & StopReasons & ~(a->running ? 0u : (uint32_t)ChargeLimitUnknown);
}
int sheng_charge_auth_active(const ShengChargeAuth *a) {
    return a->enabled && (a->written || cutting(a) || (fast(a) && a->online && a->quiet < StopQuiet));
}
int sheng_charge_auth_may_sleep(const ShengChargeAuth *a) {
    return !a->enabled || (!a->written && (a->vain || !cutting(a)) && (!fast(a) || !a->online || a->level >= LevelStopped));
}
/* The firmware's limit as it should be: none without a fast charge, less in the warmth, and the pumps kept out for as long as it may not
 * go on. */
static int8_t level_wanted(const ShengChargeAuth *a, uint32_t why) {
    if (!fast(a)) return 0;
    if (reasons(a, why)) return LevelStopped;
    return a->warm_step ? (int8_t)warm[a->warm_step-1].level : 0;
}
/* After each round of readings: whether the fast charge stays at its lowest current though nothing explains it. */
static void look(ShengChargeAuth *a, uint64_t now) {
    const uint32_t needed = 1u << ChargeRealType | 1u << ChargeFastMode | 1u << ChargePump1Current | 1u << ChargePump2Current | 1u << ChargePumpBatteryVoltage;
    if (a->written != 1 || a->stop || (a->diagnostic_valid & needed) != needed || a->diagnostic[ChargeRealType] != TypePps ||
        !a->diagnostic[ChargeFastMode] || a->diagnostic[ChargePumpBatteryVoltage] >= LowBatteryMv ||
        a->battery_hundredths < LowBatteryCold || a->battery_hundredths > LowBatteryHot) {a->low_ms = 0; return;}
    if (a->diagnostic[ChargePump1Current] + a->diagnostic[ChargePump2Current] >= PumpsLow) {a->low_ms = 0; a->restarts_here = 0; return;}
    if (!a->low_ms) {a->low_ms = now; return;}
    if (now - a->low_ms < LowMs || a->restarts_here >= Restarts) return;
    a->low_ms = 0; a->restarts_here++; a->restarts++; a->restart_ms = now;
    a->stop = ChargeStopSuspend; a->stop_due_ms = a->stop_since_ms = now; a->vain = a->quiet = 0;
}
/* A fast charge that goes on though the limit is down, or has not come down yet: whether the input is to be suspended. */
static int cut_wanted(const ShengChargeAuth *a, uint32_t why, uint64_t now) {
    if (a->quiet >= StopQuiet) return 0;
    return (!a->cut && (why & StopHot)) || ((why & StopHeat) && (a->vain || now - a->stop_since_ms >= StopVainMs));
}
/* When the end of a fast charge that runs without its permission has its next step; 0 it has none. */
static uint64_t stop_time(const ShengChargeAuth *a, uint32_t why, uint64_t now) {
    why = reasons(a, why);
    if (a->stop == ChargeStopNone) return fast(a) && !a->written && a->online && why ? now : 0;
    if (a->stop == ChargeStopCheck) return !why || cut_wanted(a, why, now) ? now : a->stop_due_ms;
    if (a->stop == ChargeStopHeld && (why & StopHeat)) {
        if (a->vain) return 0;                          /* suspended for as long as the reason stands */
        if (!a->asleep) return a->stop_due_ms + StopCutMs - StopHoldMs;
    }
    return a->stop_due_ms;
}
static uint32_t stopping(ShengChargeAuth *a, uint64_t now, uint8_t *out) {
    const uint32_t why = reasons(a, a->blocked);
    const uint64_t due = stop_time(a, why, now);
    if (!due || now < due) return 0;
    if (a->stop == ChargeStopNone) {
        a->cut = a->vain = a->quiet = 0; a->stop_since_ms = now; a->stop_due_ms = now + StopCheckMs;
        a->stop = why & (a->running ? StopHeat : StopHot) ? ChargeStopSuspend : ChargeStopCheck;    /* not known yet: the limit first */
        if (a->stop == ChargeStopCheck) return 0;
    }
    if (a->stop == ChargeStopCheck) {
        if (!why) {a->stop = ChargeStopNone; return 0;}
        if (!cut_wanted(a, why, now)) {scalar(a, out, Get, Pump1Current, 0); a->purpose = ForCheck; return 24;}
        a->vain = a->cut; a->stop = ChargeStopSuspend;
    }
    if (a->stop == ChargeStopHeld) a->stop = ChargeStopResume;
    scalar(a, out, Set, InputSuspend, a->stop == ChargeStopSuspend);
    a->purpose = a->stop == ChargeStopSuspend ? ForSuspend : ForResume;
    return 24;
}
uint32_t sheng_charge_auth_guard(ShengChargeAuth *a, uint64_t now, uint8_t out[SHENG_CHARGE_REQUEST_BYTES]) {
    if (!a->enabled) return 0;
    a->blocked = blocked(a, now);
    if (a->pending || sheng_charge_auth_exclusive(a)) return 0;
    const int8_t want = !a->blocked && !a->stop;
    if (a->written != want && now >= a->write_due_ms) {
        a->written = -1; a->writing = want; if (a->write_tries < 30) a->write_tries++;
        if (want) a->running = 1;
        scalar(a, out, Set, PdVerified, (uint32_t)want); a->purpose = ForPermission; return 24;
    }
    const int8_t level = level_wanted(a, a->blocked);
    if (a->level != level && now >= a->level_due_ms) {
        a->level_writing = level; if (a->level_tries < 30) a->level_tries++;
        scalar(a, out, SetBattery, ChargeLimit, (uint32_t)level); a->purpose = ForLevel; return 24;
    }
    if (stopping(a, now, out)) return 24;
    if (a->connector_due && a->online) {
        a->connector_due = 0;
        scalar(a, out, Set, ConnectorTemperature, (uint32_t)a->connector_tenths); a->purpose = ForConnector; return 24;
    }
    return 0;
}
/* Switched off, and nothing of it left: the firmware is as it is without this file. Not once the gauges are marked, which holds until it
 * starts anew: its limit is 5400 mA then, not 2000 mA, and a PPS charger's pumps would start without the switch. */
static void left(ShengChargeAuth *a) {
    if (!a->leaving || a->written || a->level || a->stop || a->marked || (a->running && a->online)) return;
    memset(&a->crypto, 0, sizeof a->crypto); a->enabled = a->leaving = 0;
}
/* The end of a request of the guard's: 0 taken by the firmware. */
static void guarded(ShengChargeAuth *a, int result, uint32_t value, uint64_t now) {
    const uint8_t purpose = a->purpose;
    a->purpose = ForState;
    if (result) {a->errors++; a->last_result = result;}
    switch (purpose) {
    case ForConnector:
        if (!result) {a->connector_ms = now; a->connector_fed++;}
        return;
    case ForPermission:
        if (result) {a->write_due_ms = now + 1000u * a->write_tries; return;}
        a->written = a->writing; a->write_tries = 0;
        if (a->written) {a->permissions++; a->outcomes++; a->quiet = 0;}
        break;
    case ForLevel:
        if (result) {
            a->level_due_ms = now + 1000u * a->level_tries;
            if (a->level_tries >= LevelTries) a->level = -1;
            return;
        }
        a->level = a->level_writing; a->level_tries = 0;
        break;
    case ForSuspend:
        if (result) {a->stop_due_ms = now + 500; return;}
        a->stop = ChargeStopHeld; a->stop_due_ms = now + StopHoldMs; a->cut = 1;
        return;
    case ForResume:
        if (result) {a->stop_due_ms = now + 500; return;}
        /* Begun anew only, or stopped: then the pumps are looked at. */
        a->stop = reasons(a, a->blocked) ? ChargeStopCheck : ChargeStopNone; a->stop_due_ms = now + StopCheckMs;
        a->stop_since_ms = now; a->dark_until_ms = now + DarkMs;
        a->outcomes++;                                  /* whether the supply is still there */
        break;
    case ForCheck: {
        a->stop_due_ms = now + StopCheckMs;
        if (result) return;
        a->diagnostic[ChargePump1Current] = (int32_t)value; a->diagnostic_valid |= 1u << ChargePump1Current;
        if (value > PumpRuns && value < 10000) {
            if (a->quiet >= StopQuiet) a->stop_since_ms = now;
            a->quiet = 0;
        } else {
            if (a->quiet < StopQuiet && ++a->quiet == StopQuiet) {a->vain = 0; a->stops++; a->outcomes++;}   /* and a look at the battery */
            if (a->quiet >= StopQuiet) a->stop_due_ms = now + StopWatchMs;
        }
        return;
    }
    default:
        return;
    }
    left(a);
}
uint32_t sheng_charge_auth_next(ShengChargeAuth *a, uint64_t now, uint8_t out[SHENG_CHARGE_REQUEST_BYTES]) {
    if (!a->online || !a->enabled || a->pending || now < a->due_ms) return 0;
    if ((a->state == ChargeDone || a->state == ChargeFailed) && a->diagnostic_due) diagnostics(a, a->result);
    switch (a->state) {
    case ChargeGaugeCheck:
        return scalar(a, out, Get, authentic(a), 0);
    case ChargeGaugeChallenge:
        a->crypto.random(a->challenge, 32); a->tries++;
        request(a, out, Set, VerifyDigest, 52); memcpy(out + 16, a->challenge, 32); out[48] = a->slave; return 52;
    case ChargeGaugeDigest:
        request(a, out, Get, VerifyDigest, 52); out[48] = a->slave; return 52;
    case ChargeGaugeMark:
        return scalar(a, out, Set, authentic(a), 1);
    case ChargeNumbers:
        if (a->number_cursor < ChargeNumbersCount) return scalar(a, out, Get, ChargeNumbersFirst + a->number_cursor, 0);
        a->moved = numbers_moved(a->numbers);
        if (a->moved >= 0) a->state = ChargeGaugeCheck; else {a->errors++; decided(a, ChargeNoNumbers);}
        return sheng_charge_auth_next(a, now, out);
    case ChargeContract: {
        static const uint8_t asked[4] = {RealType, PortState, Pdo2, AdapterSvid};
        return scalar(a, out, Get, asked[a->contract_step], 0);
    }
    case ChargeHostRole:
        if (a->host_ready > 0) {a->vdm_command = 1; a->state = ChargeVdmWrite; return sheng_charge_auth_next(a, now, out);}
        if (a->host_ready < 0 || now >= a->deadline_ms) {
            failure(a, a->host_ready < 0 ? a->host_ready : -60, now); return sheng_charge_auth_next(a, now, out);
        }
        a->due_ms = now + 100; return 0;
    case ChargeVdmWrite:
        if (a->vdm_command < VdmSeed) return scalar(a, out, Set, VdmBase + a->vdm_command, 0);
        request(a, out, Set, VdmBase + a->vdm_command, 32);
        if (a->vdm_command == VdmSeed) {
            uint8_t seed[16]; unhex(seed, session_seeds[a->seed_index], 16); vdm_words(out + 16, seed);
        } else {
            a->crypto.random(a->challenge, 16); vdm_words(out + 16, a->challenge);
        }
        return 32;
    case ChargeVdmState:
        return scalar(a, out, Get, VdmState, 0);
    case ChargeVdmDigest:
        return request(a, out, Get, VdmBase + VdmChallenge, 32);
    case ChargeAdapterId:
        return scalar(a, out, Get, AdapterId, 0);
    case ChargeCompensation:
        return scalar(a, out, Set, VdmBase + VdmCompensation, a->matched);
    case ChargeVerified:
        return scalar(a, out, Set, VdmBase + VdmVerified, a->matched);
    case ChargeDiagnostics:
        if (a->diagnostic_cursor < ChargeDiagnosticCount)
            return scalar(a, out, Get, diagnostic_properties[a->diagnostic_cursor], 0);
        a->state = a->result ? ChargeFailed : ChargeDone;
        look(a, now);
        return 0;
    default:
        return 0;
    }
}
int sheng_charge_auth_receive(ShengChargeAuth *a, const uint8_t *data, uint32_t bytes, uint64_t now) {
    if (!a->pending || bytes < 16 || get32(data) != Owner || get32(data+4) != 1 ||
        get32(data+8) != a->opcode || get32(data+12) != a->property) return 0;
    if (a->cancelled) {a->pending = a->cancelled = 0; return 1;}
    const int scalar_reply = bytes == 24;
    const int32_t result = scalar_reply ? (int32_t)get32(data+20) : 0;
    if ((!scalar_reply && bytes < 16 + (a->pending_bytes == 52 ? 32u : 16u)) ||
        (a->opcode == Get && a->pending_bytes > 24 && scalar_reply && !result)) {
        a->pending = 0;
        if (a->purpose != ForState) guarded(a, -61, 0, now); else failure(a, -61, now);
        return 1;
    }
    a->pending = 0;
    if (a->purpose != ForState) {guarded(a, result, get32(data + 16), now); return 1;}
    a->last_result = result; a->due_ms = now;
    if (result) {
        if (a->state == ChargeDiagnostics) {
            a->diagnostic_valid &= ~(1u << a->diagnostic_cursor); a->diagnostic_cursor++; a->errors++;
        } else failure(a, result, now);
        return 1;
    }
    const uint32_t value = get32(data + 16);
    switch (a->state) {
    case ChargeGaugeCheck:
        if (value == 1) gauge_done(a, now);
        else if (value && a->slave) {a->errors++; a->moved = -1; decided(a, ChargeNoNumbers);}      /* no mark is kept there */
        else a->state = ChargeGaugeChallenge;
        break;
    case ChargeNumbers:
        a->numbers[a->number_cursor++] = (int32_t)value;
        break;
    case ChargeGaugeChallenge:
        a->state = ChargeGaugeDigest; a->due_ms = now + 1400;
        break;
    case ChargeGaugeDigest: {
        uint8_t key[32], digest[32]; int matched = 0;
        for (unsigned i = 0; i < sizeof gauge_keys / sizeof *gauge_keys; ++i) {
            unhex(key, gauge_keys[i], 32); a->crypto.hmac(key, 32, a->challenge, 32, digest);
            matched |= equal(digest, data + 16, 32);
        }
        memset(key, 0, sizeof key); memset(digest, 0, sizeof digest);
        if (matched) a->state = ChargeGaugeMark; else failure(a, -74, now);
        break;
    }
    case ChargeGaugeMark:
        gauge_done(a, now);
        break;
    case ChargeContract:
        contract(a, value, now);
        break;
    case ChargeVdmWrite:
        a->state = ChargeVdmState; a->deadline_ms = now + 2000;
        a->due_ms = now + (a->vdm_command >= VdmSeed ? 500 : 5);
        break;
    case ChargeVdmState:
        if (value == a->vdm_command) {
            if (a->vdm_command < VdmChallenge) {a->vdm_command++; a->state = ChargeVdmWrite;} else a->state = ChargeVdmDigest;
        } else if (now >= a->deadline_ms) failure(a, -60, now);
        else a->due_ms = now + 20;
        break;
    case ChargeVdmDigest:
        vdm_words(a->expected, data + 16); a->state = ChargeAdapterId;
        break;
    case ChargeAdapterId: {
        if (!value) {failure(a, -61, now); break;}
        uint8_t key[32], message[20], digest[32];
        a->diagnostic[ChargeAdapterIdValue] = (int32_t)value; a->diagnostic_valid |= 1u << ChargeAdapterIdValue;
        memcpy(message, a->challenge, 16);
        for (unsigned i = 0; i < 4; ++i) message[16+i] = (uint8_t)(value >> (24-8*i));
        unhex(key, adapter_keys[a->seed_index], 32); a->crypto.hmac(key, 32, message, 20, digest);
        a->matched = (uint8_t)equal(a->expected, digest, 16);
        memset(key, 0, sizeof key); memset(message, 0, sizeof message); memset(digest, 0, sizeof digest);
        a->state = ChargeCompensation;
        break;
    }
    /* The adapter hears the verdict: the compensation first, then "verified". */
    case ChargeCompensation:
        a->state = ChargeVerified; a->due_ms = now + 100;
        break;
    case ChargeVerified:
        if (!a->matched) {failure(a, -74, now); break;}
        a->adapter_verified = 1; decided(a, 0); a->due_ms = now + 20;
        break;
    case ChargeDiagnostics:
        a->diagnostic[a->diagnostic_cursor] = (int32_t)value;
        a->diagnostic_valid |= 1u << a->diagnostic_cursor; a->diagnostic_cursor++;
        break;
    default:
        break;
    }
    return 1;
}
void sheng_charge_auth_timeout(ShengChargeAuth *a, uint64_t now) {
    if (!a->pending) return;
    a->pending = 0; a->timeouts++;
    if (a->cancelled) {a->cancelled = 0; return;}
    if (a->purpose != ForState) {guarded(a, -60, 0, now); return;}
    if (a->state == ChargeDiagnostics) {a->diagnostic_valid &= ~(1u << a->diagnostic_cursor); a->diagnostic_cursor++; return;}
    if (a->state == ChargeNumbers && ++a->number_silent >= NumbersSilent) {a->number_cursor = ChargeNumbersCount; return;}
    failure(a, -60, now);
}
uint32_t sheng_charge_auth_wait_ms(const ShengChargeAuth *a, uint64_t now) {
    if (!a->enabled || a->pending) return 0;
    uint64_t due = 0;
    if (a->online && a->state != ChargeIdle && a->state != ChargeDone && a->state != ChargeFailed) due = a->due_ms > now ? a->due_ms : now + 1;
    if (!sheng_charge_auth_exclusive(a)) {
        const uint32_t why = blocked(a, now);
        const uint64_t steps[3] = {
            a->written != (!why && !a->stop) ? a->write_due_ms + 1 : 0, a->level != level_wanted(a, why) ? a->level_due_ms + 1 : 0,
            stop_time(a, why, now)
        };
        for (unsigned i = 0; i < 3; ++i) {
            if (!steps[i]) continue;
            const uint64_t at = steps[i] > now ? steps[i] : now + 1;
            if (!due || at < due) due = at;
        }
    }
    return due ? (uint32_t)(due - now) : 0;
}
