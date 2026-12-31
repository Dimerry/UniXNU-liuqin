// SPDX-License-Identifier: BSD-2-Clause-Patent
// The battery as iOS reads it (boot argument battery=1, started by BatteryProbe.cpp; needs adsp=2): an IOPMPowerSource whose
// values come from the battery manager in the audio DSP over the PMIC GLINK channel (ShengBattmgr.c). powerd finds every IOPMPowerSource,
// reads CurrentCapacity/MaxCapacity, IsCharging, ExternalConnected, voltage, amperage and AdapterDetails and listens for the status change
// message updateStatus sends; the status bar, the lock screen's charging state and Settings > Battery follow from that.
//
// Design: everything runs on the service's work loop. The DSP thread's callbacks only copy a message into a small ring and signal an
// IOInterruptEventSource (no provider: a software event), so the DSP thread never waits for this driver. One request is in flight at a
// time; a 2 s timer gives up on an unanswered one. Battery notifications start a refresh at once, and a 60 s timer refreshes in any case
// (the fields that hardly change, every tenth time). Charging itself is the DSP firmware's; writes synchronize keyboard attachment and the input current
// limit on a computer's USB port (ShengBattmgr.c; boot argument usb-sdp-ma, 0 leaves the firmware's limit). With kern.fastcharge=1, as it is at the start, also what
// Xiaomi's fast charging needs from this side (ShengChargeAuth.c): the challenge of the gauges and the adapter, and once a second the
// temperature of the USB-C connector (ConnectorTemp.h).
#include <IOKit/IOLib.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOInterruptEventSource.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/pwr_mgt/IOPM.h>
#include <IOKit/pwr_mgt/IOPMPowerSource.h>
#include <IOKit/pwr_mgt/RootDomain.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSSymbol.h>
#include <pexpert/pexpert.h>
#include <libkern/crypto/sha2.h>
#include <sys/random.h>
extern "C" {
#include "ShengAdsp.h"
#include "ShengBattmgr.h"
#include "ShengChargeAuth.h"
#include "LiuqinStatus.h"
#include "PenChargeDecode.h"
}
#include "BatteryReserve.h"
#include "ConnectorTemp.h"

extern "C" void qcom_dwc3_vbus(int) __attribute__((weak_import));
// The USB-C owner (32779) shares this channel: QcomDwc3 asks what is on the cable over UCSI.
extern "C" uint32_t qcom_ucsi_start(uint8_t *) __attribute__((weak_import));
extern "C" uint32_t qcom_ucsi_receive(const uint8_t *, uint32_t, uint8_t *) __attribute__((weak_import));
extern "C" uint32_t qcom_ucsi_tick(uint8_t *) __attribute__((weak_import));
extern "C" bool qcom_ucsi_polling(void) __attribute__((weak_import));
extern "C" uint32_t qcom_ucsi_request_data_host(uint8_t *) __attribute__((weak_import));
extern "C" int qcom_ucsi_data_host(void) __attribute__((weak_import));
extern "C" void qcom_ucsi_data_host_again(void) __attribute__((weak_import));
// The port manager's owner for the connector's DisplayPort mode (32780) is on the same channel. Only with the boot argument dp (ShengDp.cpp):
// without it start answers 0 and nothing is sent.
extern "C" uint32_t sheng_dp_altmode_start(uint8_t *) __attribute__((weak_import));
extern "C" uint32_t sheng_dp_altmode_receive(const uint8_t *, uint32_t, uint8_t *) __attribute__((weak_import));
extern "C" bool sheng_dp_altmode_is_acked(void) __attribute__((weak_import));
extern "C" void sheng_dp_altmode_note_sent(uint32_t) __attribute__((weak_import));
extern "C" void sheng_dp_altmode_reset_link(void) __attribute__((weak_import));
extern "C" bool sheng_dp_is_active(void) __attribute__((weak_import));
extern "C" bool qcom_ucsi_connection(uint32_t *, uint32_t *) __attribute__((weak_import));
extern "C" ShengAdspChannel *sheng_adsp_channel(const char *, uint32_t, uint32_t, int, const ShengAdspClient *, void *) __attribute__((weak_import));
extern "C" int sheng_adsp_send(ShengAdspChannel *, const void *, uint32_t) __attribute__((weak_import));
// [0] stage (1 class up, 2 channel registered, 3 channel up, 4 published; negative: the step that failed), [1] percent, [2] mV,
// [3] mA, [4] temperature (raw), [5] flags (bit 0 present, 1 external, 2 charging, 3 full, 4 notifications enabled), [6] refresh
// cycles, [7] answers, [8] timeouts | errors << 16, [9] notifications, [10] USB type (raw), [11] full mAh, [12] design mAh,
// [13] cycles, [14] messages dropped (ring full) | ignored << 16, [15] send refusals
extern "C" {extern volatile int32_t native_battery_stats[16];}
// The raw readings behind the values: [0] capacity property (hundredths of a percent), [1] gauge 1 remaining, [2] gauge 1 full, [3] gauge 2
// remaining, [4] gauge 2 full, [5] temperature property, [6] current property (uA, discharge positive), [7] valid field bits, [8] the field
// the last timeout skipped (-1 none)
extern "C" {volatile int32_t native_battery_raw[10];}
// The charger as the firmware reports it (-1 no reading): [0] USB online, [1] USB type, [2] adapter type, [3] the board's adapter type,
// [4] input current limit mA, [5] the most the port offers mA, [6] USB mV, [7] USB mA, [8] battery status, [9] charge type, [10] thermal
// level, [11] charge current mA, [12] adapter watts, [13] bits: 0 cell 1 authenticated, 1 cell 2, 2 PD adapter authenticated, 3 input
// suspended (each with bit +8 set when read), [14] limit sets | tries << 8 | port type << 16, [15] last limit result
extern "C" {volatile int32_t native_charger_stats[16];}
// Fast charging (ShengChargeAuth.h): [0] state, [1] attachment, [2] result, [3] last result, [4] gauges, [5] adapter (1 Xiaomi's, 2 another
// maker's with PPS), [6] request in flight, [7] reads, [8] writes, [9] errors, [10] timeouts, [11] retries, [12] host role, [13] which of
// [14..31] are read; [32] the permission the firmware holds (1 given, 0 not, -1 not known), [33] what stands against it (ChargeNoSupply...), [34] connector temperature, tenths,
// [35] result of its last reading (ConnectorTemp.h, -1 none), [36] how many the firmware took, [37] tries at the adapter, [38] battery
// temperature, hundredths, [39] permissions given, [40] the end of a running fast charge (ChargeStopNone...), [41] how many were seen to
// end, [42] how often one that stayed at its lowest current was begun once more, [43] the level of the current limit the firmware holds,
// [44] by how much this firmware's numbers from 119 on have moved (-1 not known)
extern "C" {volatile int32_t native_charger_auth_stats[45];}
// What the board's properties from 120 on read when that was found out (ShengChargeAuth.h).
extern "C" {volatile int32_t native_gauge_numbers[ChargeNumbersCount];}
// Wireless magnetic pen charger telemetry (XM_PROP_* over PMIC GLINK BOARD_GET 0x50):
// [0] attached (0/1), [1] charging (0/1), [2] soc (-1 or 1..100), [3] raw_soc, [4] hall3 (0=magnet), [5] hall4 (0=magnet),
// [6] reverse_chg_mode, [7] reverse_chg_state, [8] change seq, [9] completed poll cycles
extern "C" {volatile int32_t native_pen_charge_stats[10] = {0, 0, -1, -1, -1, -1, -1, -1, 0, 0};}

namespace {
// The keyboard thread only writes atomics. This service and its event source live for the platform lifetime.
volatile int gKeyboardAttached = -1;
IOInterruptEventSource *volatile gKeyboardInbox;
volatile int gAsleep;    // the system sleeps or is about to (sheng_battery_sleep)
volatile int gPermitted; // the firmware may charge fast, may still believe so, or has not been told to end it
volatile int gFastCharge;   // kern.fastcharge: 0 off, 1 on (the default), 2 only from Xiaomi's chargers, 3 any by PPS alone; 11 to 13 the same, but the
                            // battery counts as 10 degrees warmer: to see on the tablet that heat ends a fast charge
enum {WarmerMode = 10, WarmerHundredths = 1000};
bool chargeModeValid(int mode) {return (mode >= 0 && mode <= 3) || (mode > WarmerMode && mode <= WarmerMode + 3);}
int chargers(int mode) {return mode % WarmerMode;}
int allowedChargers(int mode) {mode = chargers(mode); return mode == 1 ? ChargeAnyPps : mode == 3 ? ChargePpsUntried : ChargeXiaomiOnly;}
volatile uint32_t gPanAgain;    // the DisplayPort side asks for its registration once more (sheng_battery_pan_reenable)
volatile int gWatched;   // someone looks at the power figures (sheng_battery_watch)
constexpr uint32_t kRequestMs = 2000, kRefreshMs = 60000, kSlowEvery = 10, kRing = 16, kMessage = 560;
constexpr uint32_t kPenAttachedMs = 1000, kPenIdleMs = 2000;
constexpr uint8_t kPenNoCycle = 0xffu;
constexpr uint32_t kPenProps[5] = {
    LIUQIN_XM_PROP_PEN_HALL3,
    LIUQIN_XM_PROP_PEN_HALL4,
    LIUQIN_XM_PROP_REVERSE_CHG_MODE,
    LIUQIN_XM_PROP_REVERSE_CHG_STATE,
    LIUQIN_XM_PROP_PEN_SOC,
};
inline void penPut32(uint8_t *p, uint32_t v) {p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);}
inline uint32_t penLe32(const uint8_t *p) {return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);}
constexpr uint64_t kWatchMs = 3000, kFastRefreshMs = 10000;
constexpr uint32_t kPanFirstMs = 20, kPanRetryMs = 1000, kPanTries = 5, kUcsiAfterPanMs = 100;
constexpr uint32_t kConnectorMs = 1000, kConversionMs = 20, kConversionPolls = 25;
constexpr uint64_t kSpmiCore = 0xc400000, kSpmiObs = 0xc440000, kSpmiChannels = 0xc500000, kSpmiCnfg = 0xc42d000;
uint64_t chargeNowMs() {uint64_t ns; absolutetime_to_nanoseconds(mach_absolute_time(), &ns); return ns / 1000000;}
void chargeRandom(void *bytes, uint32_t count) {read_random(bytes, count);}
void chargeHmac(const uint8_t *key, uint32_t keyBytes, const uint8_t *message, uint32_t bytes, uint8_t digest[32]) {
    uint8_t pad[64], inner[32];
    SHA256_CTX sha;
    for (unsigned i = 0; i < sizeof pad; ++i) pad[i] = (i < keyBytes ? key[i] : 0) ^ 0x36;
    SHA256_Init(&sha); SHA256_Update(&sha, pad, sizeof pad); SHA256_Update(&sha, message, bytes); SHA256_Final(inner, &sha);
    for (unsigned i = 0; i < sizeof pad; ++i) pad[i] ^= 0x36 ^ 0x5c;
    SHA256_Init(&sha); SHA256_Update(&sha, pad, sizeof pad); SHA256_Update(&sha, inner, sizeof inner); SHA256_Final(digest, &sha);
    bzero(pad, sizeof pad); bzero(inner, sizeof inner); bzero(&sha, sizeof sha);
}
const ShengChargeCrypto kChargeCrypto = {chargeRandom, chargeHmac};
}

// powerd (27.3) reads the battery by pack and by bank: the pack's BatteryData, then that of its AppleSmartBatteryBank. Without them it
// writes eight errors at each change of the battery and at every fourth second. From yzddmr6/onepluspad-2pro-macos
// drivers/soc/power/PowerSource.cpp (c5dee36), after UniXNU-xiaomipad8pro's Sm8750Battery.cpp by Leo Zhang. Apple's own classes of these
// names are in a driver that this system does not have.
class AppleSmartBatteryPack : public IOService {
    OSDeclareDefaultStructors(AppleSmartBatteryPack)
};
class AppleSmartBatteryBank : public IOService {
    OSDeclareDefaultStructors(AppleSmartBatteryBank)
};

class ShengBattery : public IOPMPowerSource {
    OSDeclareDefaultStructors(ShengBattery)
    AppleSmartBatteryPack *pack = nullptr;
    AppleSmartBatteryBank *bank = nullptr;
    battery_reserve reserve = {};
    bool toldExternal = true, toldCritical = false;
    IOWorkLoop *loop = nullptr;
    IOTimerEventSource *request = nullptr, *refresh = nullptr;
    IOInterruptEventSource *inbox = nullptr;
    IOSimpleLock *ringLock = nullptr;
    struct {uint32_t length; uint8_t data[kMessage];} ring[kRing];
    uint32_t ringHead = 0, ringCount = 0;
    volatile uint32_t channelUp = 0, channelChanged = 0, channelLost = 0;
    bool wasUp = false, published = false;
    uint32_t refreshes = 0;
    uint64_t lastRefreshMs = 0;
    ShengBattmgr bm;
    ShengChargeAuth auth;
    int chargeMode = 0;                            // gFastCharge as it was taken over
    int32_t toldPermission = 0, toldAdapter = 0;
    uint32_t toldStops = 0, toldRestarts = 0;
    bool toldVain = false, toldNumbers = false;
    IOTimerEventSource *connectorTimer = nullptr;
    ct_adc connector = {};
    int connectorResult = -1, connectorOpen = 0;   // connectorOpen: 1 usable, -1 not
    uint32_t connectorPolls = 0;                   // 0: no conversion under way
    bool connectorArmed = false;
    bool cableKnown = false, usbDisconnected = false;
    uint32_t cableGeneration = 0;
    IOTimerEventSource *authTimer = nullptr;
    uint32_t sdpLimit = 0;
    ShengAdspChannel *channel = nullptr;
    IOTimerEventSource *ucsiTimer = nullptr;
    uint8_t ucsiOut[kMessage];
    // Diagnosis (boot argument ucsi-delay, seconds): the first UCSI command (PPM_RESET) waits this long after the channel came up, so the
    // charger rows before it show what the port was doing without the reset.
    uint32_t ucsiDelayMs = 0;
    IOTimerEventSource *panTimer = nullptr;
    uint32_t panTries = 0;
    bool dpWanted = false;
    bool ucsiPending = false;
    IOTimerEventSource *penTimer = nullptr;
    uint8_t penCursor = kPenNoCycle;
    bool penInFlight = false, penRefreshWanted = false;
    uint32_t penWantProp = 0, penValid = 0, penSeq = 0;
    int32_t penPolls = 0, penLastAttached = 0, penLastCharging = 0, penLastSoc = -1;
    int32_t penVals[5] = {-1, -1, -1, -1, -1};
    uint32_t penLogCount = 0;

    void penRequestRefresh() {
        if (penCursor != kPenNoCycle) {penRefreshWanted = true; return;}
        penCursor = 0;
        penInFlight = false;
    }
    void penReset() {
        if (penTimer) penTimer->cancelTimeout();
        penCursor = kPenNoCycle;
        penInFlight = false;
        penRefreshWanted = false;
        penWantProp = 0;
        penValid = 0;
        for (unsigned i = 0; i < 5; ++i) penVals[i] = -1;
        const bool changed = (penLastAttached != 0 || penLastCharging != 0 || penLastSoc != -1);
        penLastAttached = 0; penLastCharging = 0; penLastSoc = -1;
        if (changed) penSeq++;
        native_pen_charge_stats[0] = 0;
        native_pen_charge_stats[1] = 0;
        native_pen_charge_stats[2] = -1;
        native_pen_charge_stats[3] = -1;
        native_pen_charge_stats[4] = -1;
        native_pen_charge_stats[5] = -1;
        native_pen_charge_stats[6] = -1;
        native_pen_charge_stats[7] = -1;
        native_pen_charge_stats[8] = (int32_t)penSeq;
    }
    void penFinish() {
        penCursor = kPenNoCycle;
        penPolls++;
        const int32_t hall3 = (penValid & (1u << 0)) ? penVals[0] : -1;
        const int32_t hall4 = (penValid & (1u << 1)) ? penVals[1] : -1;
        const int32_t mode = (penValid & (1u << 2)) ? penVals[2] : -1;
        const int32_t state = (penValid & (1u << 3)) ? penVals[3] : -1;
        const int32_t rawSoc = (penValid & (1u << 4)) ? penVals[4] : -1;
        int32_t attached = 0, charging = 0, soc = -1;
        liuqin_pen_charge_decode(hall3, hall4, mode, rawSoc, &attached, &charging, &soc);
        const bool coreChanged = (attached != penLastAttached || charging != penLastCharging || soc != penLastSoc);
        const bool anyChanged = coreChanged ||
            native_pen_charge_stats[3] != rawSoc || native_pen_charge_stats[4] != hall3 ||
            native_pen_charge_stats[5] != hall4 || native_pen_charge_stats[6] != mode ||
            native_pen_charge_stats[7] != state;
        if (anyChanged) penSeq++;
        native_pen_charge_stats[0] = attached;
        native_pen_charge_stats[1] = charging;
        native_pen_charge_stats[2] = soc;
        native_pen_charge_stats[3] = rawSoc;
        native_pen_charge_stats[4] = hall3;
        native_pen_charge_stats[5] = hall4;
        native_pen_charge_stats[6] = mode;
        native_pen_charge_stats[7] = state;
        native_pen_charge_stats[8] = (int32_t)penSeq;
        native_pen_charge_stats[9] = penPolls;
        if (coreChanged && penLogCount < 64u) {
            penLogCount++;
            IOLog("liuqin pen-charge: attached=%d charging=%d soc=%d raw=%d hall=%d/%d mode=%d state=%d\n",
                  attached, charging, soc, rawSoc, hall3, hall4, mode, state);
        }
        penLastAttached = attached;
        penLastCharging = charging;
        penLastSoc = soc;
        if (penRefreshWanted) {
            penRefreshWanted = false;
            penCursor = 0;
        }
        if (penTimer && wasUp) penTimer->setTimeoutMS((attached || charging) ? kPenAttachedMs : kPenIdleMs);
    }
    uint32_t penNext(uint8_t out[SHENG_BATTMGR_REQUEST_BYTES]) {
        if (penInFlight || penCursor == kPenNoCycle || penCursor >= 5u) return 0;
        penPut32(out, SHENG_BATTMGR_OWNER);
        penPut32(out + 4, SHENG_BATTMGR_TYPE_REQUEST);
        penPut32(out + 8, SHENG_BATTMGR_OP_BOARD_GET);
        penPut32(out + 12, 0u);
        penPut32(out + 16, kPenProps[penCursor]);
        penPut32(out + 20, 0u);
        penWantProp = kPenProps[penCursor];
        penInFlight = true;
        return SHENG_BATTMGR_REQUEST_BYTES;
    }
    bool penReceive(const uint8_t *data, uint32_t length) {
        if (!penInFlight || penCursor >= 5u || length < 24u) return false;
        if (penLe32(data) != SHENG_BATTMGR_OWNER || penLe32(data + 4) != SHENG_BATTMGR_TYPE_REQUEST ||
            penLe32(data + 8) != SHENG_BATTMGR_OP_BOARD_GET || penLe32(data + 12) != penWantProp)
            return false;
        const int32_t value = (int32_t)penLe32(data + 16);
        const uint32_t result = penLe32(data + 20);
        if (!result) {
            penVals[penCursor] = value;
            penValid |= (1u << penCursor);
        } else {
            penVals[penCursor] = -1;
            penValid &= ~(1u << penCursor);
        }
        penInFlight = false;
        penCursor++;
        if (penCursor >= 5u) penFinish();
        return true;
    }
    void penTimeout() {
        if (!penInFlight || penCursor >= 5u) return;
        penVals[penCursor] = -1;
        penValid &= ~(1u << penCursor);
        penInFlight = false;
        penCursor++;
        if (penCursor >= 5u) penFinish();
    }

    bool observeCable() {
        uint32_t generation = 0, status = 0;
        if (!qcom_ucsi_connection || !qcom_ucsi_connection(&generation, &status)) return false;
        const uint64_t now = chargeNowMs();
        if (!cableKnown || generation != cableGeneration) {
            cableKnown = true; cableGeneration = generation; usbDisconnected = false;
            sheng_charge_auth_reconnect(&auth, now);
            authTimer->cancelTimeout();
            sheng_battmgr_refresh(&bm, 1);
        }
        // A supply: the charger firmware sees one, or something is connected and this side takes power (bit 20 is set while it gives power).
        const int supply = !usbDisconnected && ((((status >> 19) & 1) && !((status >> 20) & 1)) ||
                                                ((bm.valid >> BmUsbOnline) & 1 && bm.value[BmUsbOnline]));
        sheng_charge_auth_observe(&auth, supply, now);
        return true;
    }

    // The converter that reads the connector's thermistor, over the PMIC arbiter: only when its write channel is this side's.
    static volatile uint32_t *window(uint64_t base, uint64_t size) {
        IODeviceMemory *memory = IODeviceMemory::withRange(base, size);
        IOMemoryMap *map = memory ? memory->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
        if (memory) memory->release();
        return map ? reinterpret_cast<volatile uint32_t *>(map->getVirtualAddress()) : nullptr;   // kept as long as the service
    }
    int openConnector() {
        volatile uint32_t *core = window(kSpmiCore, 0x3000), *cnfg = window(kSpmiCnfg, 0x4000);
        if (!core || !cnfg) return CT_NO_ARBITER;
        const uint32_t version = core[0], apids = core[BR_FEATURES / 4] & BR_FEATURES_APIDS_MASK;
        if (version < BR_VERSION_V7_MIN || version >= BR_VERSION_V8_MIN || !apids || apids > 1024) return CT_NO_ARBITER;
        int owner = -1;
        connector.arbiter.core = core; connector.arbiter.cnfg = cnfg; connector.arbiter.ee = 0;
        connector.apid = bc_find(&connector.arbiter, apids, CT_PPID, &owner);
        if (connector.apid < 0) return CT_NO_ARBITER;
        if (owner != connector.arbiter.ee) return CT_NOT_OWNER;
        connector.obs = window(kSpmiObs, (static_cast<uint64_t>(BR_OBS_APID_STRIDE) * apids + 0xfff) & ~0xfffull);
        connector.channel = window(kSpmiChannels + static_cast<uint64_t>(BR_CHNL_APID_STRIDE) * static_cast<uint32_t>(connector.apid), BR_CHNL_APID_STRIDE);
        return connector.obs && connector.channel ? CT_OK : CT_NO_ARBITER;
    }
    // Once a second while a supply is connected: a conversion, then its result to the firmware. The work loop does not wait for it.
    static void connectorAction(OSObject *owner, IOTimerEventSource *) {
        ShengBattery *self = OSDynamicCast(ShengBattery, owner);
        if (!self) return;
        if (!self->wasUp || !self->auth.enabled || !self->auth.online) {self->connectorArmed = false; self->connectorPolls = 0; return;}
        uint32_t next = kConnectorMs;
        if (self->connectorPolls) {
            int millidegrees = 0;
            const int rc = ct_read(&self->connector, &millidegrees);
            if (rc == CT_BUSY && self->connectorPolls++ < kConversionPolls) next = kConversionMs;
            else {
                self->connectorPolls = 0;
                self->connectorResult = rc;
                if (rc == CT_OK) sheng_charge_auth_connector(&self->auth, millidegrees / 100);
            }
        } else {
            if (!self->connectorOpen) {
                self->connectorResult = self->openConnector();
                self->connectorOpen = self->connectorResult == CT_OK ? 1 : -1;
                IOLog("liuqin battery: connector thermistor: result %d, channel %d\n", self->connectorResult, self->connector.apid);
            }
            if (self->connectorOpen > 0) {
                const int rc = ct_start(&self->connector);
                if (rc == CT_OK) {self->connectorPolls = 1; next = kConversionMs;} else self->connectorResult = rc;
            }
        }
        // The permission depends on the battery's temperature: read more often while the firmware charges fast.
        if (sheng_charge_auth_active(&self->auth) && chargeNowMs() - self->lastRefreshMs >= kFastRefreshMs) {
            self->lastRefreshMs = chargeNowMs();
            sheng_battmgr_refresh(&self->bm, 0);
        }
        self->connectorTimer->setTimeoutMS(next);
        self->handle(BmAnswer);
    }

    void ucsiSend(uint32_t n) {
        if (n) sheng_adsp_send(channel, ucsiOut, n);
        if (qcom_ucsi_polling && qcom_ucsi_polling()) ucsiTimer->setTimeoutMS(20);
    }
    // Asks the port manager for the DisplayPort notifications until it says yes; it does not answer before its services are up.
    static void panAction(OSObject *owner, IOTimerEventSource *sender) {
        ShengBattery *self = OSDynamicCast(ShengBattery, owner);
        if (!self || !self->wasUp || !self->dpWanted || self->panTries >= kPanTries || (self->panTries && sheng_dp_altmode_is_acked())) return;
        const uint32_t n = sheng_dp_altmode_start(self->ucsiOut);
        if (!n || sheng_adsp_send(self->channel, self->ucsiOut, n)) {sender->setTimeoutMS(kPanRetryMs / 2); return;}
        sheng_dp_altmode_note_sent(self->panTries);
        if (++self->panTries < kPanTries) sender->setTimeoutMS(kPanRetryMs);
    }
    void askForDisplays() {
        if (!dpWanted) return;
        sheng_dp_altmode_reset_link();
        panTries = 0;
        panTimer->setTimeoutMS(kPanFirstMs);
    }
    static void ucsiTick(OSObject *owner, IOTimerEventSource *) {
        ShengBattery *self = OSDynamicCast(ShengBattery, owner);
        if (self && self->wasUp && self->ucsiPending) {
            self->ucsiPending = false;
            if (qcom_ucsi_start) self->ucsiSend(qcom_ucsi_start(self->ucsiOut));
            return;
        }
        if (self && self->wasUp && qcom_ucsi_tick) self->ucsiSend(qcom_ucsi_tick(self->ucsiOut));
    }

    static void dspState(void *context, int up) {
        ShengBattery *self = static_cast<ShengBattery *>(context);
        if (!up) __atomic_store_n(&self->channelLost, 1u, __ATOMIC_RELEASE);
        __atomic_store_n(&self->channelUp, up ? 1u : 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&self->channelChanged, 1u, __ATOMIC_RELEASE);
        self->inbox->interruptOccurred(nullptr, nullptr, 0);
    }
    static void dspReceive(void *context, const uint8_t *data, uint32_t length) {
        ShengBattery *self = static_cast<ShengBattery *>(context);
        IOSimpleLockLock(self->ringLock);
        if (self->ringCount < kRing && length <= kMessage) {
            auto &slot = self->ring[(self->ringHead + self->ringCount) % kRing];
            memcpy(slot.data, data, length);
            slot.length = length;
            self->ringCount++;
        } else {
            native_battery_stats[14] = native_battery_stats[14] + 1;
        }
        IOSimpleLockUnlock(self->ringLock);
        self->inbox->interruptOccurred(nullptr, nullptr, 0);
    }

    void pump() {
        if (!wasUp) return;
        if (auth.pending || bm.in_flight || bm.limit_in_flight || bm.keyboard_in_flight >= 0 || penInFlight) return;
        uint8_t out[SHENG_CHARGE_REQUEST_BYTES];
        uint32_t n = sheng_charge_auth_guard(&auth, chargeNowMs(), out);
        // The firmware keeps one challenge at a time: no other request comes between it and its answer.
        if (!n && !sheng_charge_auth_exclusive(&auth)) n = sheng_battmgr_next(&bm, out);
        if (!n) {
            if (auth.state == ChargeHostRole) {
                if (!auth.host_asked && qcom_ucsi_data_host_again) qcom_ucsi_data_host_again();
                auth.host_asked = 1;
                // With a picture on a dock's display the port's data role stays as it is: the swap this handshake asks for would end the
                // display's connection. The charger is then used without the handshake, as any other.
                const bool display = dpWanted && sheng_dp_is_active && sheng_dp_is_active();
                auth.host_ready = display ? -16 : qcom_ucsi_data_host ? qcom_ucsi_data_host() : -95;
                if (!auth.host_ready && qcom_ucsi_request_data_host) ucsiSend(qcom_ucsi_request_data_host(ucsiOut));
            }
            n = sheng_charge_auth_next(&auth, chargeNowMs(), out);
        }
        if (!n) {
            const uint32_t delay = sheng_charge_auth_wait_ms(&auth, chargeNowMs());
            if (delay) authTimer->setTimeoutMS(delay);
            if (!sheng_charge_auth_exclusive(&auth)) n = penNext(out);
        }
        if (!n) return;
        if (sheng_adsp_send(channel, out, n)) native_battery_stats[15] = native_battery_stats[15] + 1;  // the timer skips the field
        request->setTimeoutMS(kRequestMs);
    }
    void number(const char *key, int64_t value) {
        const OSSymbol *symbol = OSSymbol::withCString(key);
        OSNumber *n = OSNumber::withNumber((unsigned long long)value, 32);
        if (symbol && n) setPSProperty(symbol, n);
        OSSafeReleaseNULL(n); OSSafeReleaseNULL(symbol);
    }
    void flag(const char *key, bool value) {
        const OSSymbol *symbol = OSSymbol::withCString(key);
        if (symbol) setPSProperty(symbol, value ? kOSBooleanTrue : kOSBooleanFalse);
        OSSafeReleaseNULL(symbol);
    }
    // The charge pumps take their current past the input the firmware reports at the port: added while it charges fast through them.
    int pumpMa() const {
        const auto read = [this](unsigned i) {return (auth.diagnostic_valid >> i) & 1 && auth.diagnostic[i] > 0 && auth.diagnostic[i] < 10000 ? auth.diagnostic[i] : 0;};
        return auth.written == 1 && read(ChargeFastMode) ? read(ChargePump1Current) + read(ChargePump2Current) : 0;
    }
    // macOS's own name for what flows in and out, which status displays read. The firmware reports the USB port's voltage and current.
    void telemetry(const ShengBatterySnapshot &s) {
        const bool usb = (bm.valid >> BmUsbVoltage) & 1 && (bm.valid >> BmUsbCurrent) & 1;
        const int mv = usb ? bm.value[BmUsbVoltage] / 1000 : 0, ma = usb ? bm.value[BmUsbCurrent] / 1000 + pumpMa() : 0;
        const lq_power p = lq_power_flow(s.external, mv, ma, s.voltage_mv, s.current_ma);
        const struct {const char *key; int64_t value;} rows[5] = {{"SystemVoltageIn", s.external ? mv : 0},
            {"SystemCurrentIn", s.external ? ma : 0}, {"SystemPowerIn", p.in_mw}, {"BatteryPower", p.battery_mw}, {"SystemLoad", p.load_mw}};
        OSDictionary *values = OSDictionary::withCapacity(5);
        const OSSymbol *key = OSSymbol::withCString("PowerTelemetryData");
        for (unsigned i = 0; values && i < 5; ++i) {
            OSNumber *n = OSNumber::withNumber((unsigned long long)rows[i].value, 64);
            if (n) {values->setObject(rows[i].key, n); n->release();}
        }
        if (values && key) setPSProperty(key, values);
        OSSafeReleaseNULL(values); OSSafeReleaseNULL(key);
    }
    // What powerd keeps of a pack's health, under one name for the one pack there is: the firmware tells no serial number.
    void packData(const ShengBatterySnapshot &s) {
        const struct {const char *key; bool known; int64_t value;} rows[] = {
            {"Temperature", s.temperature_valid != 0, s.temperature}, {"VirtualTemperature", s.temperature_valid != 0, s.temperature},
            {"Voltage", true, s.voltage_mv}, {"StateOfCharge", true, s.percent}, {"DesignCapacity", s.design_mah > 0, s.design_mah},
            {"FullChargeCapacity", s.full_mah > 0, s.full_mah}, {"MaxCapacity", s.full_mah > 0, s.full_mah},
            {"NominalChargeCapacity", s.full_mah > 0, s.full_mah}, {"AppleRawMaxCapacity", s.full_mah > 0, s.full_mah},
            {"RemainingCapacity", s.raw_mah > 0, s.raw_mah}, {"AppleRawCurrentCapacity", s.raw_mah > 0, s.raw_mah},
            {"AverageCurrent", true, s.current_ma}, {"InstantAmperage", true, s.current_ma}, {"FullyCharged", true, s.fully_charged},
            {"CycleCount", s.cycles > 0, s.cycles}};
        OSDictionary *data = OSDictionary::withCapacity(16);
        OSString *serial = OSString::withCString("LIUQIN-BATTERY-BUILTIN");   // 22 letters: no manufacture date is read out of it
        if (data && serial) {
            data->setObject("Serial", serial);
            for (const auto &row : rows) {
                OSNumber *n = row.known ? OSNumber::withNumber((unsigned long long)row.value, 64) : nullptr;
                if (n) {data->setObject(row.key, n); n->release();}
            }
            const OSSymbol *key = OSSymbol::withCString("Serial");
            if (key) setPSProperty(key, serial);
            OSSafeReleaseNULL(key);
            if (pack) {
                pack->setProperty("BatteryData", data);
                bank->setProperty("BatteryData", data);
            } else if (s.design_mah > 0 && s.full_mah > 0 && s.cycles > 0) {
                AppleSmartBatteryPack *newPack = OSTypeAlloc(AppleSmartBatteryPack);
                AppleSmartBatteryBank *newBank = OSTypeAlloc(AppleSmartBatteryBank);
                if (newPack && newPack->init() && newBank && newBank->init() && newPack->setProperty("ID", 0ull, 32) &&
                    newPack->setProperty("BankCount", 1ull, 32) && newPack->setProperty("BatteryData", data) &&
                    newBank->setProperty("ID", 0ull, 32) && newBank->setProperty("BatteryData", data) && newBank->attach(newPack) &&
                    newPack->attach(this)) {
                    pack = newPack;
                    bank = newBank;
                    pack->registerService(kIOServiceSynchronous);
                    bank->registerService(kIOServiceSynchronous);
                } else {
                    OSSafeReleaseNULL(newBank);
                    OSSafeReleaseNULL(newPack);
                }
            }
        }
        OSSafeReleaseNULL(serial);
        OSSafeReleaseNULL(data);
        // powerd wants a reason why the battery does not charge: none.
        OSDictionary *charger = OSDictionary::withCapacity(1);
        OSNumber *none = OSNumber::withNumber(0ull, 64);
        const OSSymbol *key = OSSymbol::withCString("ChargerData");
        if (charger && none && key) {charger->setObject("NotChargingReason", none); setPSProperty(key, charger);}
        OSSafeReleaseNULL(key); OSSafeReleaseNULL(none); OSSafeReleaseNULL(charger);
    }
    void recordRaw() {
        static const int fields[8] = {BmCapacity, BmGauge1Remaining, BmGauge1Full, BmGauge2Remaining, BmGauge2Full, BmTemperature, BmCurrent, -1};
        for (unsigned i = 0; i < 7; ++i) native_battery_raw[i] = (bm.valid >> fields[i]) & 1 ? bm.value[fields[i]] : -999999;
        native_battery_raw[7] = (int32_t)bm.valid;
        native_battery_raw[8] = bm.last_timeout;
        static const int charger[13] = {BmUsbOnline, BmUsbType, BmUsbAdapter, BmRealType, BmUsbLimit, BmUsbMax, BmUsbVoltage, BmUsbCurrent,
                                        BmStatus, BmChargeType, BmThermalLevel, BmChargeCurrent, BmPowerMax};
        static const int milli[13] = {0, 0, 0, 0, 1, 1, 1, 1, 0, 0, 0, 1, 0};
        if (qcom_dwc3_vbus && (bm.valid >> BmUsbOnline) & 1) qcom_dwc3_vbus(bm.value[BmUsbOnline]);
        for (unsigned i = 0; i < 13; ++i)
            native_charger_stats[i] = (bm.valid >> charger[i]) & 1 ? (milli[i] ? bm.value[charger[i]] / 1000 : bm.value[charger[i]]) : -1;
        static const int bits[4] = {BmAuthentic, BmSlaveAuthentic, BmPdVerified, BmInputSuspend};
        int32_t flags = 0;
        for (unsigned i = 0; i < 4; ++i)
            if ((bm.valid >> bits[i]) & 1) flags |= (bm.value[bits[i]] != 0) << i | 1 << (i + 8);
        native_charger_stats[13] = flags;
        native_charger_stats[14] = (int32_t)(bm.limit_sets | bm.limit_tries << 8 | (uint32_t)(bm.limit_port & 0xff) << 16);
        native_charger_stats[15] = bm.limit_result;
    }
    void publish() {
        ShengBatterySnapshot s;
        sheng_battmgr_snapshot(&bm, &s);
        setBatteryInstalled(s.present);
        flag("LiuqinBatterySOCValid", s.charge_known);
        flag("LiuqinBatteryElectricalValid", ((bm.valid >> BmVoltage) & 1) && ((bm.valid >> BmCurrent) & 1));
        flag("LiuqinBatteryTemperatureValid", s.temperature_valid);
        flag("LiuqinBatteryExternalValid", (bm.valid >> BmUsbOnline) & 1);
        flag("LiuqinBatteryChargingValid", (bm.valid >> BmStatus) & 1);
#ifdef LIUQIN_POWER_REVISION
        setProperty("LiuqinPowerRevision", LIUQIN_POWER_REVISION);
        setProperty("LiuqinBattmgrRevision", sheng_battmgr_revision());
        setProperty("LiuqinChargeAuthRevision", sheng_charge_auth_revision());
#endif
        const battery_state state = {s.external != 0, s.charging != 0, s.fully_charged != 0, s.percent, s.voltage_mv, s.current_ma,
                                     s.time_to_empty_min, s.time_to_full_min};
        const bool known = s.present && s.charge_known && s.external_known && s.status_known;
        battery_view view = {s.external != 0, s.charging != 0, false, false, BATTERY_UNKNOWN_MIN};
        if (known) view = battery_reserve_next(&reserve, &state, chargeNowMs());
        if (s.external_known) {
            setExternalConnected(view.external);
            setExternalChargeCapable(s.external);
            // What is plugged in, whatever it carries. On arm64 powerd takes this one, not ExternalConnected, for whether the percentage
            // may rise (BatteryTimeRemaining.m, kernelPowerSourcesDidChange): without it the system's stands still while the battery
            // charges, but for a minute after a wake or powerd's start (#29).
            flag("AppleRawExternalConnected", s.external);
        }
        if (s.external_known && s.status_known) setIsCharging(view.charging);
        setAtWarnLevel(view.warn);
        setAtCriticalLevel(view.critical);
        setCurrentCapacity((unsigned)s.percent);
        setMaxCapacity(100);
        setVoltage((unsigned)(s.voltage_mv > 0 ? s.voltage_mv : 0));
        setAmperage(s.current_ma);
        if (s.cycles > 0) setCycleCount((unsigned)s.cycles);
        setTimeRemaining(view.remaining_min);
        if (s.external_known && s.status_known) flag("FullyCharged", s.fully_charged);
        number("InstantAmperage", s.current_ma);
        if (s.temperature_valid) number("Temperature", s.temperature);
        if (s.raw_mah > 0) number("AppleRawCurrentCapacity", s.raw_mah);
        if (s.full_mah > 0) {number("AppleRawMaxCapacity", s.full_mah); number("NominalChargeCapacity", s.full_mah);}
        if (s.design_mah > 0) number("DesignCapacity", s.design_mah);
        OSDictionary *adapter = OSDictionary::withCapacity(5);
        if (adapter) {
            OSNumber *family = OSNumber::withNumber(s.adapter_family, 32);
            if (family) {adapter->setObject(kIOPMPSAdapterDetailsFamilyKey, family); family->release();}
            if (s.external) {
                OSNumber *w = OSNumber::withNumber((unsigned long long)s.adapter_watts, 32), *mv = OSNumber::withNumber((unsigned long long)s.adapter_mv, 32),
                         *ma = OSNumber::withNumber((unsigned long long)s.adapter_ma, 32);
                if (w) {adapter->setObject(kIOPMPSAdapterDetailsWattsKey, w); w->release();}
                if (mv) {adapter->setObject(kIOPMPSAdapterDetailsVoltage, mv); mv->release();}
                if (ma) {adapter->setObject(kIOPMPSAdapterDetailsAmperageKey, ma); ma->release();}
            }
            const OSSymbol *key = OSSymbol::withCString(kIOPMPSAdapterDetailsKey);
            if (key) setPSProperty(key, adapter);
            OSSafeReleaseNULL(key);
            adapter->release();
        }
        telemetry(s);
        native_battery_stats[1] = s.percent; native_battery_stats[2] = s.voltage_mv; native_battery_stats[3] = s.current_ma;
        native_battery_stats[4] = s.temperature;
        native_battery_stats[5] = s.present | s.external << 1 | s.charging << 2 | s.fully_charged << 3 | bm.enabled << 4;
        native_battery_stats[10] = (bm.valid >> BmUsbType) & 1 ? bm.value[BmUsbType] : -1;
        native_battery_stats[11] = s.full_mah; native_battery_stats[12] = s.design_mah; native_battery_stats[13] = s.cycles;
        recordRaw();
        if (!published && !s.charge_known) return;  // no charge reading yet: 0 % would read as an empty battery
        if (!published) {
            // The properties are in place before anyone finds the service.
            published = true;
            registerService();
            native_battery_stats[0] = 4;
        }
        packData(s);
        updateStatus();
        if (view.external != toldExternal || view.critical != toldCritical)
            IOLog("liuqin battery: %d %%, %d mA, %d mV: %s%s\n", s.percent, s.current_ma, s.voltage_mv,
                  view.external ? "external power" : s.external ? "on the battery, the source does not carry the load" : "on the battery",
                  view.critical ? ", critical: emergency sleep" : "");
        toldExternal = view.external;
        toldCritical = view.critical;
        // As Apple's driver does each time it reads the battery at the critical level: the root domain drops the repeats.
        if (view.critical)
            if (IOPMrootDomain *root = getPMRootDomain()) root->receivePowerNotification(kIOPMPowerEmergency);
    }
    void counters() {
        native_battery_stats[6] = (int32_t)bm.cycles_done;
        native_battery_stats[7] = (int32_t)bm.responses;
        native_battery_stats[8] = (int32_t)(bm.timeouts | bm.errors << 16);
        native_battery_stats[9] = (int32_t)bm.notifications;
        native_battery_stats[14] = (native_battery_stats[14] & 0xffff) | (int32_t)(bm.ignored << 16);
        native_charger_auth_stats[0] = (int32_t)auth.state;
        native_charger_auth_stats[1] = (int32_t)auth.generation;
        native_charger_auth_stats[2] = auth.result; native_charger_auth_stats[3] = auth.last_result;
        native_charger_auth_stats[4] = (int32_t)auth.gauge_verified; native_charger_auth_stats[5] = auth.adapter_verified ? 1 : auth.standard ? 2 : 0;
        native_charger_auth_stats[6] = auth.pending ? (int32_t)(auth.opcode | auth.property << 8) : 0;
        native_charger_auth_stats[7] = (int32_t)auth.reads; native_charger_auth_stats[8] = (int32_t)auth.writes;
        native_charger_auth_stats[9] = (int32_t)auth.errors; native_charger_auth_stats[10] = (int32_t)auth.timeouts;
        native_charger_auth_stats[11] = (int32_t)auth.retries; native_charger_auth_stats[12] = auth.host_ready;
        native_charger_auth_stats[13] = (int32_t)auth.diagnostic_valid;
        for (unsigned i = 0; i < ChargeDiagnosticCount; ++i)
            native_charger_auth_stats[14+i] = (auth.diagnostic_valid >> i) & 1 ? auth.diagnostic[i] : -1;
        const int32_t guard[8] = {auth.written, (int32_t)auth.blocked, auth.connector_tenths, connectorResult, (int32_t)auth.connector_fed,
                                  auth.attempts, auth.battery_hundredths, (int32_t)auth.permissions};
        for (unsigned i = 0; i < 8; ++i) native_charger_auth_stats[32+i] = guard[i];
        __atomic_store_n(&gPermitted, wasUp && !sheng_charge_auth_may_sleep(&auth) ? 1 : 0, __ATOMIC_RELEASE);
        native_charger_auth_stats[40] = auth.stop; native_charger_auth_stats[41] = (int32_t)auth.stops;
        native_charger_auth_stats[42] = (int32_t)auth.restarts; native_charger_auth_stats[43] = auth.level;
        if (native_charger_auth_stats[44] != auth.moved) {
            for (unsigned i = 0; i < ChargeNumbersCount; ++i) native_gauge_numbers[i] = auth.numbers[i];
            native_charger_auth_stats[44] = auth.moved;
            if (auth.moved > 0) IOLog("liuqin battery: this firmware has the second gauge %d numbers higher\n", auth.moved);
        }
        if (auth.result == ChargeNoNumbers && !toldNumbers) {
            toldNumbers = true;
            for (unsigned i = 0; i < ChargeNumbersCount; ++i) native_gauge_numbers[i] = auth.numbers[i];
            IOLog("liuqin battery: the second gauge's mark was not found, no fast charging (kern.unixnu_gauge_numbers)\n");
        }
        if (auth.stops > toldStops) IOLog("liuqin battery: fast charging ended, against it %x, battery %d, connector %d%s\n",
                                           auth.blocked, auth.battery_hundredths, auth.connector_tenths, auth.cut ? ", input suspended for it" : "");
        if (auth.vain && !toldVain) IOLog("liuqin battery: fast charging goes on at level %d, the input stays suspended\n", auth.level);
        toldVain = auth.vain != 0;
        if (auth.restarts > toldRestarts) IOLog("liuqin battery: fast charging stays at %d + %d mA, begun once more\n",
                                                auth.diagnostic[ChargePump1Current], auth.diagnostic[ChargePump2Current]);
        toldStops = auth.stops; toldRestarts = auth.restarts;
        const int32_t permission = auth.written == 1, adapter = native_charger_auth_stats[5];
        if (permission != toldPermission || adapter != toldAdapter)
            IOLog("liuqin battery: fast charging %s, charger %s, gauges %x, against it %x, battery %d, connector %d\n",
                  permission ? "permitted" : "not permitted", adapter == 1 ? "Xiaomi's" : adapter == 2 ? "with PPS" : "not known",
                  auth.gauge_verified, auth.blocked, auth.battery_hundredths, auth.connector_tenths);
        toldPermission = permission; toldAdapter = adapter;
    }
    void handle(int result) {
        if (!bm.in_flight && auth.moved > 0) bm.moved = (uint8_t)auth.moved;
        if (result == BmCycleDone) {
            publish();
            if ((bm.valid >> BmTemperature) & 1 && bm.value[BmTemperature] >= -4000 && bm.value[BmTemperature] <= 9000)
                sheng_charge_auth_battery(&auth, bm.value[BmTemperature] + (chargeMode > WarmerMode ? WarmerHundredths : 0), chargeNowMs());
            if ((bm.valid >> BmPdVerified) & 1) sheng_charge_auth_readback(&auth, bm.value[BmPdVerified]);
            if (!observeCable() && (bm.valid >> BmUsbOnline) & 1 && (bm.value[BmUsbOnline] || !sheng_charge_auth_dark(&auth, chargeNowMs())))
                sheng_charge_auth_observe(&auth, bm.value[BmUsbOnline], chargeNowMs());
        }
        sheng_charge_auth_sleep(&auth, __atomic_load_n(&gAsleep, __ATOMIC_ACQUIRE), chargeNowMs());
        if (auth.enabled && auth.online && !connectorArmed) {connectorArmed = true; connectorTimer->setTimeoutMS(1);}
        pump();
        counters();
    }

    static void inboxAction(OSObject *owner, IOInterruptEventSource *, int) {
        ShengBattery *self = OSDynamicCast(ShengBattery, owner);
        if (!self || !self->channel) return;
        if (__atomic_exchange_n(&self->channelChanged, 0u, __ATOMIC_ACQ_REL)) {
            const bool up = __atomic_load_n(&self->channelUp, __ATOMIC_ACQUIRE) != 0;
            // A down/up pair may coalesce into one event. Remember the loss so the latest cover state is always replayed.
            if (__atomic_exchange_n(&self->channelLost, 0u, __ATOMIC_ACQ_REL)) {
                self->request->cancelTimeout();
                self->authTimer->cancelTimeout();
                self->penReset();
                sheng_battmgr_init(&self->bm);
                sheng_charge_auth_init(&self->auth, self->chargeMode ? &kChargeCrypto : nullptr, allowedChargers(self->chargeMode));
                self->cableKnown = self->usbDisconnected = false;
                self->bm.sdp_limit_ua = self->sdpLimit;
                self->wasUp = false;
            }
            const bool before = self->wasUp;
            self->wasUp = up;
            if (up && !before) {
                const int attached = __atomic_load_n(&gKeyboardAttached, __ATOMIC_ACQUIRE);
                if (attached >= 0) sheng_battmgr_keyboard(&self->bm, attached);
                native_battery_stats[0] = self->published ? 4 : 3;
                uint8_t enable[SHENG_BATTMGR_ENABLE_BYTES];
                sheng_adsp_send(self->channel, enable, sheng_battmgr_enable_request(enable));
                self->askForDisplays();     // ahead of the port manager's reset, as altmode-glink.c does
                if (qcom_ucsi_start && self->ucsiDelayMs) {self->ucsiPending = true; self->ucsiTimer->setTimeoutMS(self->ucsiDelayMs);}
                else if (qcom_ucsi_start) self->ucsiSend(qcom_ucsi_start(self->ucsiOut));
                sheng_battmgr_refresh(&self->bm, 1);
                self->penRequestRefresh();
                self->pump();
                self->refresh->setTimeoutMS(kRefreshMs);
                self->penTimer->setTimeoutMS(kPenIdleMs);
            }
            if (!up && before) {
                self->request->cancelTimeout(); self->authTimer->cancelTimeout(); self->panTimer->cancelTimeout();
                self->penReset();
                sheng_battmgr_init(&self->bm); self->bm.sdp_limit_ua = self->sdpLimit;
                sheng_charge_auth_init(&self->auth, self->chargeMode ? &kChargeCrypto : nullptr, allowedChargers(self->chargeMode));
                self->cableKnown = self->usbDisconnected = false;
            }
        }
        const int attached = __atomic_load_n(&gKeyboardAttached, __ATOMIC_ACQUIRE);
        if (self->wasUp && attached >= 0) {
            sheng_battmgr_keyboard(&self->bm, attached);
            self->pump();
        }
        const int mode = __atomic_load_n(&gFastCharge, __ATOMIC_ACQUIRE);
        if (mode != self->chargeMode) {
            const int which = chargers(mode);
            const bool same = which == chargers(self->chargeMode);
            self->chargeMode = mode;
            if (self->wasUp) {
                IOLog("liuqin battery: fast charging switched %s%s\n", which == 0 ? "off" : which == 1 ? "on" : which == 2 ? "on for Xiaomi's chargers" : "on by PPS alone",
                      mode > WarmerMode ? ", the battery counted 10 degrees warmer" : "");
                if (!same) sheng_charge_auth_switch(&self->auth, &kChargeCrypto, mode != 0, allowedChargers(mode), chargeNowMs());
                sheng_battmgr_refresh(&self->bm, 1);   // its end looks for a supply and at the temperature
                self->handle(BmAnswer);
            } else sheng_charge_auth_init(&self->auth, mode ? &kChargeCrypto : nullptr, allowedChargers(mode));
        }
        if (__atomic_exchange_n(&gPanAgain, 0u, __ATOMIC_ACQ_REL) && self->wasUp) self->askForDisplays();
        const int asleep = __atomic_load_n(&gAsleep, __ATOMIC_ACQUIRE);
        if (self->wasUp && asleep != self->auth.asleep) self->handle(BmAnswer);   // takes it over, and the permission with it
        if (__atomic_exchange_n(&gWatched, 0, __ATOMIC_ACQ_REL) && self->wasUp && chargeNowMs() - self->lastRefreshMs >= kWatchMs) {
            self->lastRefreshMs = chargeNowMs();
            sheng_battmgr_refresh(&self->bm, 0);
            self->pump();
        }
        for (;;) {
            uint8_t data[kMessage];
            uint32_t length = 0;
            IOSimpleLockLock(self->ringLock);
            if (self->ringCount) {
                auto &slot = self->ring[self->ringHead];
                length = slot.length;
                memcpy(data, slot.data, length);
                self->ringHead = (self->ringHead + 1) % kRing;
                self->ringCount--;
            }
            IOSimpleLockUnlock(self->ringLock);
            if (!length) break;
            if (qcom_ucsi_receive && length >= 4 && (data[0] | data[1] << 8 | data[2] << 16 | (uint32_t)data[3] << 24) == 32779u) {
                self->ucsiSend(qcom_ucsi_receive(data, length, self->ucsiOut));
                self->observeCable();
                self->pump();
                continue;
            }
            if (self->dpWanted && length >= 4 && (data[0] | data[1] << 8 | data[2] << 16 | (uint32_t)data[3] << 24) == 32780u) {
                const uint32_t n = sheng_dp_altmode_receive(data, length, self->ucsiOut);
                if (n) sheng_adsp_send(self->channel, self->ucsiOut, n);
                continue;
            }
            const uint32_t outcomes = self->auth.outcomes;
            if (sheng_charge_auth_receive(&self->auth, data, length, chargeNowMs())) {
                self->request->cancelTimeout();
                if (self->auth.outcomes != outcomes) sheng_battmgr_refresh(&self->bm, 1);
                self->handle(BmAnswer);
                continue;
            }
            if (self->penReceive(data, length)) {
                self->request->cancelTimeout();
                self->handle(BmAnswer);
                continue;
            }
            const bool onlineReply = self->bm.in_flight && self->bm.cursor == BmUsbOnline;
            const int result = sheng_battmgr_receive(&self->bm, data, length);
            if (result == BmNotified) self->penRequestRefresh();
            if (onlineReply && (result == BmAnswer || result == BmCycleDone) && (self->bm.valid >> BmUsbOnline) & 1) {
                // Not while this side suspends the input: the firmware sees no supply then, though the cable is there (seen on the tablet).
                self->usbDisconnected = self->bm.value[BmUsbOnline] == 0 && !sheng_charge_auth_dark(&self->auth, chargeNowMs());
                if (self->usbDisconnected) {
                    sheng_charge_auth_observe(&self->auth, 0, chargeNowMs());
                    self->authTimer->cancelTimeout();
                }
            }
            if (result == BmAnswer || result == BmCycleDone) self->request->cancelTimeout();
            self->handle(result);
        }
    }
    static void requestAction(OSObject *owner, IOTimerEventSource *) {
        ShengBattery *self = OSDynamicCast(ShengBattery, owner);
        if (!self || !self->wasUp) return;
        if (self->auth.pending) {
            sheng_charge_auth_timeout(&self->auth, chargeNowMs()); self->handle(BmAnswer); return;
        }
        if (self->penInFlight) {
            self->penTimeout(); self->handle(BmAnswer); return;
        }
        const uint32_t before = self->bm.cycles_done;
        sheng_battmgr_timeout(&self->bm);
        self->handle(self->bm.cycles_done != before ? BmCycleDone : BmAnswer);
    }
    static void refreshAction(OSObject *owner, IOTimerEventSource *sender) {
        ShengBattery *self = OSDynamicCast(ShengBattery, owner);
        if (!self || !self->wasUp) return;
        sheng_battmgr_refresh(&self->bm, ++self->refreshes % kSlowEvery == 0);
        self->handle(BmAnswer);
        sender->setTimeoutMS(kRefreshMs);
    }
    static void authAction(OSObject *owner, IOTimerEventSource *) {
        ShengBattery *self = OSDynamicCast(ShengBattery, owner);
        if (self && self->wasUp) self->handle(BmAnswer);
    }
    static void penAction(OSObject *owner, IOTimerEventSource *sender) {
        ShengBattery *self = OSDynamicCast(ShengBattery, owner);
        if (!self || !self->wasUp) return;
        if (__atomic_load_n(&gAsleep, __ATOMIC_ACQUIRE)) {
            sender->setTimeoutMS(kPenIdleMs);
            return;
        }
        self->penRequestRefresh();
        self->pump();
        sender->setTimeoutMS((self->penLastAttached || self->penLastCharging) ? kPenAttachedMs : kPenIdleMs);
    }

public:
    bool startBattery() {
        sheng_battmgr_init(&bm);
        // On from the start (the owner's choice, once the switch, heat and a closed lid had ended a fast charge on the tablet). The boot
        // argument charge-auth is kern.fastcharge's first value, 0 for a tablet that is not to charge fast; the switch itself holds until
        // the next restart.
        uint32_t authentication = 1;
        PE_parse_boot_argn("charge-auth", &authentication, sizeof authentication);
        chargeMode = chargeModeValid((int)authentication) ? (int)authentication : 0;
        __atomic_store_n(&gFastCharge, chargeMode, __ATOMIC_RELEASE);
        sheng_charge_auth_init(&auth, chargeMode ? &kChargeCrypto : nullptr, allowedChargers(chargeMode));
        uint32_t ma = 0;
        if (PE_parse_boot_argn("usb-sdp-ma", &ma, sizeof ma)) bm.sdp_limit_ua = ma > 3000 ? 3000000u : ma * 1000u;
        sdpLimit = bm.sdp_limit_ua;
        uint32_t delay = 0;
        if (PE_parse_boot_argn("ucsi-delay", &delay, sizeof delay)) ucsiDelayMs = delay > 600 ? 600000u : delay * 1000u;
        dpWanted = sheng_dp_altmode_start && sheng_dp_altmode_receive && sheng_dp_altmode_start(ucsiOut) != 0;
        if (dpWanted && !ucsiDelayMs) ucsiDelayMs = kUcsiAfterPanMs;
        loop = IOWorkLoop::workLoop();
        ringLock = IOSimpleLockAlloc();
        inbox = IOInterruptEventSource::interruptEventSource(this, &ShengBattery::inboxAction);
        request = IOTimerEventSource::timerEventSource(this, &ShengBattery::requestAction);
        refresh = IOTimerEventSource::timerEventSource(this, &ShengBattery::refreshAction);
        ucsiTimer = IOTimerEventSource::timerEventSource(this, &ShengBattery::ucsiTick);
        authTimer = IOTimerEventSource::timerEventSource(this, &ShengBattery::authAction);
        connectorTimer = IOTimerEventSource::timerEventSource(this, &ShengBattery::connectorAction);
        penTimer = IOTimerEventSource::timerEventSource(this, &ShengBattery::penAction);
        panTimer = IOTimerEventSource::timerEventSource(this, &ShengBattery::panAction);
        if (!loop || !ringLock || !inbox || !request || !refresh || !ucsiTimer || !authTimer || !connectorTimer || !penTimer || !panTimer ||
            loop->addEventSource(inbox) != kIOReturnSuccess ||
            loop->addEventSource(request) != kIOReturnSuccess || loop->addEventSource(refresh) != kIOReturnSuccess ||
            loop->addEventSource(ucsiTimer) != kIOReturnSuccess || loop->addEventSource(authTimer) != kIOReturnSuccess ||
            loop->addEventSource(connectorTimer) != kIOReturnSuccess ||
            loop->addEventSource(penTimer) != kIOReturnSuccess ||
            loop->addEventSource(panTimer) != kIOReturnSuccess)
            return false;
        native_battery_stats[0] = 1;
        const ShengAdspClient client = {&ShengBattery::dspState, &ShengBattery::dspReceive};
        channel = sheng_adsp_channel ? sheng_adsp_channel("PMIC_RTR_ADSP_APPS", 1024, 4, 0, &client, this) : nullptr;
        if (!channel) return false;
        native_battery_stats[0] = 2;
        __atomic_store_n(&gKeyboardInbox, inbox, __ATOMIC_RELEASE);
        inbox->interruptOccurred(nullptr, nullptr, 0);  // replay a cover state received before this service started
        return true;
    }
};
OSDefineMetaClassAndStructors(ShengBattery, IOPMPowerSource)
OSDefineMetaClassAndStructors(AppleSmartBatteryPack, IOService)
OSDefineMetaClassAndStructors(AppleSmartBatteryBank, IOService)

// The readings are a minute old at most. While someone looks (LiuqinStatus.cpp calls this with each look), they are at most three seconds
// old: a refresh is asked for here and done on the work loop.
extern "C" void sheng_battery_watch(void) {
    IOInterruptEventSource *inbox = __atomic_load_n(&gKeyboardInbox, __ATOMIC_ACQUIRE);
    if (!inbox || __atomic_exchange_n(&gWatched, 1, __ATOMIC_ACQ_REL)) return;
    inbox->interruptOccurred(nullptr, nullptr, 0);
}

// kern.unixnu_dp_ctrl=1 without a notification so far: the registration again.
extern "C" void sheng_battery_pan_reenable(void) {
    __atomic_store_n(&gPanAgain, 1u, __ATOMIC_RELEASE);
    IOInterruptEventSource *inbox = __atomic_load_n(&gKeyboardInbox, __ATOMIC_ACQUIRE);
    if (inbox) inbox->interruptOccurred(nullptr, nullptr, 0);
}

// kern.fastcharge (BootDiagExport.c): the switch as it stands, or with set a new one, which the work loop takes over. -1 no such value.
extern "C" int sheng_battery_fast_charge(int set, int value) {
    if (!set) return __atomic_load_n(&gFastCharge, __ATOMIC_ACQUIRE);
    if (!chargeModeValid(value)) return -1;
    __atomic_store_n(&gFastCharge, value, __ATOMIC_RELEASE);
    if (IOInterruptEventSource *inbox = __atomic_load_n(&gKeyboardInbox, __ATOMIC_ACQUIRE)) inbox->interruptOccurred(nullptr, nullptr, 0);
    return value;
}

// The system goes to sleep (LiuqinSleep.cpp): nobody watches the temperatures then, so the firmware is told first to end a fast charge. It
// does so by itself, within a minute, and charges on with 2 A. Waits until it has been told, three seconds at most. After the wake the
// permission is given again.
extern "C" void sheng_battery_sleep(int sleeping) {
    __atomic_store_n(&gAsleep, sleeping ? 1 : 0, __ATOMIC_RELEASE);
    IOInterruptEventSource *inbox = __atomic_load_n(&gKeyboardInbox, __ATOMIC_ACQUIRE);
    if (!inbox) return;
    inbox->interruptOccurred(nullptr, nullptr, 0);
    unsigned waited = 0;
    for (; sleeping && waited < 3000 && __atomic_load_n(&gPermitted, __ATOMIC_ACQUIRE); waited += 10) IOSleep(10);
    if (waited) IOLog("liuqin battery: fast charging %s before sleep, %u ms\n",
                      __atomic_load_n(&gPermitted, __ATOMIC_ACQUIRE) ? "not given up" : "given up", waited);
}

// Called by BatteryProbe.cpp once this file's classes are registered.
extern "C" void sheng_battery_start(void) {
    ShengBattery *battery = OSTypeAlloc(ShengBattery);
    if (!battery || !battery->init() || !battery->attach(IOService::getPlatform())) {
        if (battery) battery->release();
        native_battery_stats[0] = -1;
        return;
    }
    if (!battery->startBattery()) {
        native_battery_stats[0] = native_battery_stats[0] > 0 ? -native_battery_stats[0] - 1 : -1;
        battery->detach(IOService::getPlatform());
        battery->release();
        return;
    }
    battery->release();  // the platform's attachment keeps it
}

// Nonblocking handoff; PMIC requests stay on the battery work loop and share its one-request queue.
extern "C" void sheng_battery_keyboard_attached(int attached) {
    __atomic_store_n(&gKeyboardAttached, attached ? 1 : 0, __ATOMIC_RELEASE);
    IOInterruptEventSource *event = __atomic_load_n(&gKeyboardInbox, __ATOMIC_ACQUIRE);
    if (event) event->interruptOccurred(nullptr, nullptr, 0);
}
