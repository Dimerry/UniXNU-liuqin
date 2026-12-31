/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef SHENG_CHARGE_AUTH_H
#define SHENG_CHARGE_AUTH_H
#include <stdint.h>

/* Xiaomi's fast charging of liuqin (Pad 6 Pro, "MiPPS") over the battery manager of the audio DSP (PMIC GLINK).
 *
 * The firmware holds the PD and PPS contracts, the charge pumps and every limit of voltage, current and temperature. This side only lowers
 * its limit of the current, by the steps Xiaomi's system uses for that. The firmware keeps to ordinary power (about 15 to 18 W) until this
 * side has done what Xiaomi's system does: shown both fuel gauges and the adapter to be Xiaomi's by a challenge, and set "PD verified".
 * That permission is given here only while the connector's temperature reaches the firmware as well (which protects the connector by it but
 * cannot measure it), the battery is not hot and the system is awake; it is taken back when one of these ends.
 *
 * Taking it back does not end a fast charge. In the firmware (the audio DSP's image, icm_scp_inov.c and icm_mcp_bq_cv.c) the permission
 * counts only for the way straight from a new connection to the charge pumps. With a PPS contract the pumps start again from ordinary charging
 * whenever the limit of the battery's current is above 2000 mA, and it is 5400 mA without the permission. Seen on the tablet: 3.4 to 4.7 A
 * went on, also after the input had been suspended for a second, three times. So the limit is lowered as well, by Xiaomi's thermal level
 * (the battery's "charge control limit", 0 to 15): level 11 is 2000 mA for a PPS charger, at which the pumps stop and stay out. It holds
 * until the permission is given again or the charger is gone, then it is 0 again. The limit comes down by 200 mA a second. Heat does
 * not wait for that: the input is suspended for 45 s meanwhile. The pumps' current tells whether it worked; if they still run a minute later,
 * the input stays suspended for as long as it is hot. While the firmware does not take a level, nothing is permitted.
 *
 * The gauges stay marked until the firmware starts anew, and with that its own limit is 5400 mA instead of 2000 mA. So a PPS charger's pumps
 * are kept out as well where nothing was permitted: while it is hot, asleep, or switched off after it had been on,
 * and until the temperatures of the battery and the connector are known.
 *
 * On the way there, in the warmth, lower levels: Xiaomi's system does so by a table of its own for the case's temperature, which is not here.
 *
 * A fast charge can also begin and stay at its lowest current (seen on the tablet: 1.25 A into the pumps for four minutes, until the port
 * had connected anew, then 2.85 A). One that does so for 45 s, with a battery neither nearly full nor cold or hot, is begun once
 * more, by suspending the input for a second; after two tries in vain it is left alone until the next charger.
 *
 * Chargers of other makers: one with a programmable contract (USB PD's PPS) gets the permission too when it does not answer Xiaomi's
 * challenge, for as long as that contract stands. Xiaomi's system does not go that far; the Linux port of this tablet does. The firmware
 * asks only for what the charger offers. A charger with fixed voltages alone is left to the firmware, which takes 9 V and 2 A.
 *
 * The numbers of the second gauge are not the same in every firmware. The tablet's own system brings the audio DSP's image with it, and on a
 * tablet with another version of it than the owner's (issue 28) the second gauge's temperature and current answer three numbers later. Its
 * mark, written to the old number, went nowhere: the firmware asks for both marks before it lets go of its limit of 2000 mA, so there was
 * a permission and no fast charge. So the numbers from 120 on are read once after each start of the firmware, and the place of the two
 * gauges' charge (remaining, full, health, twice, 32 apart) tells by how many all of them have moved. While that is not known, the second
 * gauge gets no mark, and the charger no permission.
 *
 * The property numbers are liuqin's: those of sheng (Pad 6S Pro), which this file had before, differ from the fifth on. Sources:
 * Xiaomi's kernel source for this tablet (MiCode, liuqin-t-oss, qti_battery_charger) and yzddmr6/xiaomipad-6pro-mainline, whose
 * docs/FASTCHARGE.md describes the sequence as it works on this hardware. */
#define SHENG_CHARGE_REQUEST_BYTES 52u
enum {
    ChargeIdle, ChargeGaugeCheck, ChargeGaugeChallenge, ChargeGaugeDigest, ChargeGaugeMark,
    ChargeContract, ChargeHostRole, ChargeVdmWrite, ChargeVdmState, ChargeVdmDigest,
    ChargeAdapterId, ChargeCompensation, ChargeVerified, ChargeDiagnostics, ChargeDone, ChargeFailed,
    ChargeNumbers                 /* between the first gauge and the second; last, so that the others keep the values the logs have */
};
/* The board's properties that are read to find out by how much they have moved. */
enum {ChargeNumbersFirst = 120, ChargeNumbersCount = 49, ChargeNumberUnread = -0x7fffffff,
      ChargeNoNumbers = -78 /* the result where the second gauge's mark was not found */};
enum {
    ChargeAdapterSvid, ChargePdo2, ChargeAdapterIdValue, ChargeApdoMax, ChargePowerMax,
    ChargeFastMode, ChargeQuickType, ChargeRealType, ChargePump1Ok, ChargePump2Ok,
    ChargePump1Current, ChargePump2Current, ChargePumpVoltage, ChargePumpBatteryVoltage,
    ChargePortState, ChargeVdmVersion, ChargeVdmVoltage, ChargeVdmTemperature, ChargeDiagnosticCount
};
/* The end of a fast charge: the input is to be suspended, is suspended, is to be given back; the pumps are looked at. */
enum {ChargeStopNone, ChargeStopSuspend, ChargeStopHeld, ChargeStopResume, ChargeStopCheck};
/* Which chargers may charge fast: Xiaomi's; any with PPS, after a try at Xiaomi's challenge; the same without that try, to test PPS. */
enum {ChargeXiaomiOnly, ChargeAnyPps, ChargePpsUntried};
/* Why fast charging is not permitted now. */
enum {
    ChargeNoSupply = 1, ChargeGaugesOpen = 2, ChargeAdapterOpen = 4, ChargeConnectorUnknown = 8, ChargeBatteryUnknown = 16,
    ChargeBatteryHot = 32, ChargeConnectorHot = 64, ChargeAsleep = 128, ChargeSwitchedOff = 256, ChargeLimitUnknown = 512
};
typedef struct {
    void (*random)(void *, uint32_t);
    void (*hmac)(const uint8_t *, uint32_t, const uint8_t *, uint32_t, uint8_t[32]);
} ShengChargeCrypto;
typedef struct {
    ShengChargeCrypto crypto;
    uint32_t state, pending, opcode, property, pending_bytes;
    uint64_t due_ms, deadline_ms;
    uint32_t generation, reads, writes, errors, timeouts, ignored, retries;
    uint32_t outcomes;            /* counts what is worth a look at the battery: an adapter decided, a permission changed */
    uint32_t gauge_verified, adapter_verified, diagnostic_valid;
    int32_t diagnostic[ChargeDiagnosticCount];
    int32_t result, last_result, host_ready;
    uint8_t online, enabled, slave, tries, seed_index, vdm_command, diagnostic_cursor, diagnostic_due, cancelled;
    uint8_t purpose, contract_step, attempts, parked, matched;
    uint8_t allow_standard, standard;   /* other makers' PPS chargers: ChargeXiaomiOnly and so on, and whether this is one with its contract */
    uint8_t host_asked;           /* the owner has asked for the data role in this try */
    int32_t adapter_result;       /* how the last try at Xiaomi's challenge ended */
    uint64_t unnamed_ms;          /* since when a PD charger is there without a vendor */
    uint8_t challenge[32], expected[32];
    /* the permission */
    int8_t written, writing;      /* what the firmware holds: 0, 1, or -1 not known */
    uint8_t write_tries, connector_due;
    uint32_t blocked, permissions, connector_fed;
    int32_t connector_tenths, battery_hundredths;
    uint64_t write_due_ms, connector_ms, battery_ms;   /* when the firmware last took a temperature; when the battery's was last read */
    uint8_t battery_hot, connector_hot, asleep;
    /* the firmware's limit of the current, as Xiaomi's thermal level */
    int8_t level, level_writing;  /* what the firmware holds, -1 not known */
    uint8_t level_tries, warm_step;
    uint64_t level_due_ms;
    /* the end of a fast charge that has lost its permission */
    uint8_t running, stop;        /* one was permitted to this charger; ChargeStopNone and so on */
    uint8_t cut, vain, quiet;     /* the input was suspended for it; and the pumps run still; how often in a row they were seen at rest */
    uint32_t stops;               /* how many have ended */
    uint64_t stop_due_ms, stop_since_ms;
    uint64_t dark_until_ms;       /* until when the firmware may see no supply after the input was suspended */
    uint32_t restarts;            /* how often a fast charge was begun once more */
    uint8_t restarts_here;        /* of these in vain with this charger */
    uint64_t low_ms, restart_ms;  /* since when it stays at the lowest current, 0 it does not; the last time it was begun once more */
    uint8_t leaving;              /* switched off: no permission, and no pumps */
    uint8_t marked;               /* the gauges were shown to be Xiaomi's since the firmware started */
    int8_t moved;                 /* how much higher this firmware numbers its properties from 119 on, -1 not known */
    uint8_t number_cursor, number_silent, number_tries;
    uint64_t numbers_ms;          /* not looked for again before */
    int32_t numbers[ChargeNumbersCount];
} ShengChargeAuth;

const char *sheng_charge_auth_revision(void);
void sheng_charge_auth_init(ShengChargeAuth *, const ShengChargeCrypto *, int allow_standard);
/* Switched on (standard: also for other makers' PPS chargers) or off while the system runs. On, everything starts anew with the next
 * observe; off, the permission is taken back, and nothing is written after that but the limit, which keeps the charge pumps out. */
void sheng_charge_auth_switch(ShengChargeAuth *, const ShengChargeCrypto *, int on, int allow_standard, uint64_t now_ms);
/* Retire an attachment. An outstanding exchange keeps its queue slot until its
 * reply or timeout, so the reply cannot advance a replacement attachment. */
void sheng_charge_auth_reconnect(ShengChargeAuth *, uint64_t now_ms);
/* Called after a battery refresh: whether a supply is connected. The gauges are checked once per attachment, the adapter as soon as it
 * and the firmware have agreed on a PD contract. */
void sheng_charge_auth_observe(ShengChargeAuth *, int online, uint64_t now_ms);
/* This side suspends the input, or did so just now: that the charger firmware sees no supply says nothing then. The caller does not pass it
 * on; whether the cable is still there only the port tells (UCSI). */
int sheng_charge_auth_dark(const ShengChargeAuth *, uint64_t now_ms);
/* What the permission depends on. The connector's temperature (tenths of a degree) is also sent to the firmware. */
void sheng_charge_auth_connector(ShengChargeAuth *, int32_t tenths);
void sheng_charge_auth_battery(ShengChargeAuth *, int32_t hundredths, uint64_t now_ms);
void sheng_charge_auth_sleep(ShengChargeAuth *, int asleep, uint64_t now_ms);
/* Whether the firmware charges fast or may do so still. */
int sheng_charge_auth_active(const ShengChargeAuth *);
/* Whether the firmware ends it without this side: the permission is taken back and the limit lowered. Before the system sleeps. */
int sheng_charge_auth_may_sleep(const ShengChargeAuth *);
/* What the firmware reads back as "PD verified", as part of a refresh. */
void sheng_charge_auth_readback(ShengChargeAuth *, int32_t value);
/* All requests share the battery manager's serialized GLINK queue. A due change of the permission and a new connector temperature go
 * ahead of everything (guard); during an exchange of several messages nothing else may use the channel (exclusive). */
uint32_t sheng_charge_auth_guard(ShengChargeAuth *, uint64_t now_ms, uint8_t out[SHENG_CHARGE_REQUEST_BYTES]);
int sheng_charge_auth_exclusive(const ShengChargeAuth *);
uint32_t sheng_charge_auth_next(ShengChargeAuth *, uint64_t now_ms, uint8_t out[SHENG_CHARGE_REQUEST_BYTES]);
int sheng_charge_auth_receive(ShengChargeAuth *, const uint8_t *, uint32_t, uint64_t now_ms);
void sheng_charge_auth_timeout(ShengChargeAuth *, uint64_t now_ms);
uint32_t sheng_charge_auth_wait_ms(const ShengChargeAuth *, uint64_t now_ms);

#endif
