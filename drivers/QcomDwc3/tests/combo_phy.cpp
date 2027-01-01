// SPDX-License-Identifier: BSD-2-Clause-Patent
// The combo PHY's two users on a computer: check-usb-host.py puts the driver's own functions into combo-phy.inc, over registers in memory.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <map>
#include "../LiuqinQmpUsb3.h"
static unsigned checks;
#define CHECK(x) do {++checks; if (!(x)) {fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #x); exit(1);}} while (0)

static uint32_t gcc[0x1f0000 / 4], phyRegs[0x3000 / 4];
struct Region {void *map; volatile uint32_t *va;};
static Region gGcc = {nullptr, gcc};
struct IOLock {int held;};
static IOLock lock, *gQmpLock = &lock;
static void IOLockLock(IOLock *l) {CHECK(!l->held); l->held = 1;}
static void IOLockUnlock(IOLock *l) {CHECK(l->held); l->held = 0;}
static void IODelay(unsigned) {}
static void barrier() {}
static bool dpAllowed() {return true;}
static bool mapRegion(Region &r, uint64_t pa, uint64_t) {CHECK(pa == 0x088e8000); r.va = phyRegs; return true;}
static bool stuck;      // the PHY never says it is ready
static bool waitBits(volatile uint32_t *reg, uint32_t mask, uint32_t value, unsigned) {
    if (reg == phyRegs + kQmpStatus / 4) return !stuck;
    *reg = (*reg & ~mask) | value;      // the hardware's own bits
    return true;
}
static bool sm8550_gcc_update32(volatile uint32_t *reg, uint32_t clear, uint32_t set) {*reg = (*reg & ~clear) | set; return true;}
static bool branch(uint32_t off) {gcc[off / 4] |= 1u; return true;}
struct Rpmh {bool ready() {return true;} bool rail(const char *, uint32_t) {return true;}};
static struct {uint32_t starts, failed, restarts, status, masterBefore; int error;} gPairStats;
static void superSpeedStop();
static bool hostLeaves = true;
static unsigned claims;
static void claimPairs(bool claimed) {CHECK(!lock.held); if (claimed) {++claims; if (hostLeaves) superSpeedStop();}}
static void IOSleep(unsigned) {}
#include "combo-phy.inc"

static bool inReset() {return (gcc[0x60008 / 4] & 1u) && (gcc[0x60000 / 4] & 1u);}
int main() {
    // USB alone, either way round.
    CHECK(superSpeedStart(true) == 0 && !inReset() && phyRegs[0x10 / 4] == 3u && phyRegs[0] == 3u);
    CHECK(gcc[0x4902c / 4] == 0x105u && (gcc[0x49068 / 4] & 3u) == 0 && (phyRegs[kQmpStart / 4] & 3u) == 3u && !(phyRegs[kQmpReset / 4] & 1u));
    std::map<unsigned, unsigned> last;
    for (const auto &w : kLiuqinQmpUsb3Init) {CHECK(w.offset >= 0x1000 && w.offset < 0x2000 && !(w.offset & 3)); last[w.offset] = w.value;}
    for (const auto &w : last) CHECK(phyRegs[w.first / 4] == w.second);
    // A display on two pairs joins without a reset, and USB stays when it goes.
    phyRegs[0x2a00 / 4] = 77;
    CHECK(qcom_qmp_set_dp_mode(true, false, true) == 0 && gQmp.dp && gQmp.usb && !claims && phyRegs[0x10 / 4] == 3u);
    CHECK(qcom_qmp_set_dp_mode(false, false, true) == 0 && !inReset() && gQmp.usb);
    // A display on all four: USB leaves first, and cannot come back while the display is there.
    CHECK(qcom_qmp_set_dp_mode(true, true, true) == 0 && claims == 1 && !gQmp.usb && gQmp.four && phyRegs[0] == 2u);
    CHECK((gcc[0x49068 / 4] & 3u) == 2u);
    CHECK(superSpeedStart(true) == -16 && !gQmp.usb && gQmp.dp);
    superSpeedStop();
    CHECK(!inReset() && gQmp.on);
    CHECK(qcom_qmp_set_dp_mode(false, true, true) == 0 && inReset() && !gQmp.on);
    // The display first, on two pairs.
    CHECK(qcom_qmp_set_dp_mode(true, false, false) == 0 && superSpeedStart(false) == 0 && gQmp.usb && gQmp.dp);
    superSpeedStop();
    CHECK(!inReset() && gQmp.dp);
    CHECK(superSpeedStart(true) == -16);                       // another way round than the display's
    CHECK(qcom_qmp_set_dp_mode(false, false, false) == 0 && inReset());
    // A host role that does not let go: the display is refused, USB keeps running.
    CHECK(superSpeedStart(false) == 0);
    hostLeaves = false;
    CHECK(qcom_qmp_set_dp_mode(true, true, false) == -16 && gQmp.usb && !gQmp.dp && !inReset());
    superSpeedStop();
    CHECK(inReset());
    // A PHY that does not start goes back in reset.
    stuck = true;
    CHECK(superSpeedStart(false) == -110);
    superSpeedStop();
    CHECK(inReset() && !gQmp.usb && !gQmp.on);
    printf("PASS combo PHY: %u checks\n", checks);
}
