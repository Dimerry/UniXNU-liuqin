// SPDX-License-Identifier: BSD-2-Clause-Patent
// Copyright (c) 2026 Leo Zhang; Copyright (c) 2026, UniXNU contributors.
// The pen as a graphics tablet. IOHIDEventDriver's digitizer events lose pressure and tilt in WindowServer, which takes an NXEventExt inside a
// vendor event of page 0xff00, usage 0x17 (kHIDUsage_AppleVendor_NXEvent, the form of IOHIDSystem::postEvent) as the event itself: found by
// yzddmr6/onepluspad-2pro-macos, whose ErhaiPenService::post packs the event as post() does here.
//
// That driver is an IOHIDEventService of its own. This is an IOHIDDevice like the keyboard cover, so it needs no other class's binary
// interface: IOHIDEventDriver sends every element inside a collection of page 0xff00, usage 0x23 (kHIDUsage_AppleVendor_Message) as
// such a vendor event, with the element's page, usage and bytes (handleVendorMessageReport). The element is the NXEventExt.
//
// TouchProbe.cpp's thread is the only caller of liuqin_pen_frame, liuqin_pen_expire and liuqin_pen_leave.
#include <IOKit/hid/IOHIDDevice.h>
#include <IOKit/hidsystem/IOLLEvent.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOCommandGate.h>
#include <IOKit/IOWorkLoop.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include <kern/clock.h>
#include "LiuqinPen.h"
#include "LiuqinPenActions.h"

extern "C" {
// 1 while the display driver shows a landscape picture on the portrait panel (GopFramebuffer NativeLegacyDisplay.cpp).
extern volatile uint32_t native_legacy_turned __attribute__((weak_import));
extern volatile uint32_t native_touch_rot __attribute__((weak_import));
void native_hid_pen_activity(void);   // HidInputProbe.cpp
bool sheng_battery_pen_docked(void) __attribute__((weak_import));   // ShengBattery.cpp
void native_hid_key(uint8_t modifiers, uint8_t usage) __attribute__((weak_import));   // NativeHidInput.cpp
extern volatile uint32_t native_legacy_panel_off __attribute__((weak_import));
// kern.unixnu_disp_diag: [0] what the side buttons do (LiuqinPenActions.h), [1] clicks near the glass, [2] away from it, [3] scrolls
volatile uint32_t native_pen_actions[4] = {liuqinpen::kPenChoices};
// kern.unixnu_disp_diag: [0] the scan: 0 off, 1 on, 2 not taken, 3 given up; [1] tries; [2] frames near, [3] of them touching; [4] the pen left,
// [5] its frames stopped; [6] identity frames; [7] frames refused; [8] the hardest press; [9] events sent; [10] the last error; [11] frames
// whose 14 bytes do not sum to zero; [12] to [15] the newest frame with a pen.
volatile uint32_t native_pen_stats[16];
}

namespace {
constexpr uint32_t kEventBytes = sizeof(NXEventExt);
static_assert(kEventBytes < 0x8000, "the report count is a 16-bit item");
const uint8_t kPenDescriptor[] = {
    0x06, 0x00, 0xff,               // Usage Page (Apple vendor)
    0x09, 0x17, 0xa1, 0x01,         // Usage (NXEvent), Application: what the event system knows a source of such events by
    0x09, 0x23, 0xa1, 0x00,         //   Usage (Message), Physical
    0x09, 0x17,                     //     Usage (NXEvent)
    0x15, 0x00, 0x26, 0xff, 0x00, 0x75, 0x08, 0x96, kEventBytes & 0xff, kEventBytes >> 8,
    0x82, 0x02, 0x01,               //     Input (Data, Variable, Absolute, Buffered Bytes)
    0xc0, 0xc0
};
constexpr uint16_t kVendorId = 0x1af4, kTabletId = 0x5055;   // as yzddmr6's pen: of no maker of tablets
constexpr uint16_t kGeneralStylus = 0x0802;                   // Wacom's transducer code, by which Qt knows a stylus (qnsview_tablet.mm)

void count(unsigned i) {native_pen_stats[i] = native_pen_stats[i] + 1;}
}

class LiuqinPen : public IOHIDDevice {
    OSDeclareDefaultStructors(LiuqinPen)
    IOWorkLoop *inputLoop = nullptr;
    IOCommandGate *gate = nullptr;
    IOBufferMemoryDescriptor *inputReport = nullptr;
    bool gateAdded = false, stopping = false;
    uint32_t modifiers = 0, clickMs = 500;
    uint64_t serviceId = 0;

    static IOReturn submitAction(OSObject *owner, void *event, void *, void *, void *) {
        LiuqinPen *self = static_cast<LiuqinPen *>(owner);
        if (self->stopping) return kIOReturnNotReady;
        return self->inputReport->writeBytes(0, event, kEventBytes) == kEventBytes
            ? self->handleReport(self->inputReport, kIOHIDReportTypeInput, 0) : kIOReturnNoSpace;
    }
    // The event service below this device, if one has attached; retained.
    static IORegistryEntry *eventService(IORegistryEntry *parent, unsigned depth) {
        IORegistryEntry *child = depth ? parent->copyChildEntry(gIOServicePlane) : nullptr;
        if (!child || child->metaCast("IOHIDEventService")) return child;
        IORegistryEntry *found = eventService(child, depth - 1);
        child->release();
        return found;
    }

public:
    // The modifier keys and the double-click time, which the event system leaves on the service (IOHIDEventService::setSystemProperties):
    // an NXEventExt carries its own.
    void readSettings() {
        IORegistryEntry *service = eventService(this, 4);
        if (!service) return;
        serviceId = service->getRegistryEntryID();
        OSObject *value = service->copyProperty("HIDEventServiceProperties");
        if (OSDictionary *settings = OSDynamicCast(OSDictionary, value)) {
            if (OSNumber *flags = OSDynamicCast(OSNumber, settings->getObject("HIDKeyboardGlobalModifiers"))) modifiers = flags->unsigned32BitValue();
            if (OSNumber *ns = OSDynamicCast(OSNumber, settings->getObject("HIDClickTime"))) {
                const uint64_t ms = ns->unsigned64BitValue() / 1000000;
                if (ms >= 50 && ms <= 10000) clickMs = uint32_t(ms);
            }
        }
        OSSafeReleaseNULL(value);
        service->release();
    }
    uint32_t doubleClickMs() const {return clickMs;}

    void post(const liuqinpen::PenEvent &pen) {
        using namespace liuqinpen;
        const PenSample &s = pen.sample;
        if (pen.kind == PenEvent::Enter || pen.kind == PenEvent::Down) readSettings();
        const bool turned = &native_legacy_turned && native_legacy_turned != 0;
        const uint32_t xMax = uint32_t(turned ? kPanelH : kPanelW) - 1, yMax = uint32_t(turned ? kPanelW : kPanelH) - 1;
        const uint16_t device = pen.eraser ? 2 : 1;
        uint64_t ns = 0;
        absolutetime_to_nanoseconds(mach_absolute_time(), &ns);

        NXEventExt out = {};
        NXEventData &data = out.payload.data;
        out.payload.time = ns;
        out.payload.flags = SInt32(modifiers);
        out.payload.service_id = serviceId;
        if (pen.kind == PenEvent::Enter || pen.kind == PenEvent::Leave) {
            out.payload.type = NX_TABLETPROXIMITY;
            out.extension.flags = NX_EVENT_EXTENSION_LOCATION_INVALID;
            data.proximity.vendorID = kVendorId;
            data.proximity.tabletID = kTabletId;
            data.proximity.pointerID = data.proximity.deviceID = device;
            data.proximity.vendorPointerType = kGeneralStylus;
            data.proximity.uniqueID = data.proximity.pointerSerialNumber = 1;
            data.proximity.capabilityMask = NX_TABLET_CAPABILITY_DEVICEIDMASK | NX_TABLET_CAPABILITY_ABSXMASK |
                NX_TABLET_CAPABILITY_ABSYMASK | NX_TABLET_CAPABILITY_BUTTONSMASK | NX_TABLET_CAPABILITY_TILTXMASK |
                NX_TABLET_CAPABILITY_TILTYMASK | NX_TABLET_CAPABILITY_PRESSUREMASK;
            data.proximity.pointerType = pen.eraser ? NX_TABLET_POINTER_ERASER : NX_TABLET_POINTER_PEN;
            data.proximity.enterProximity = pen.kind == PenEvent::Enter;
        } else {
            NXTabletPointData point = {};
            point.x = s.x;
            point.y = s.y;
            point.buttons = UInt16((s.flags & kTip ? NX_TABLET_BUTTON_PENTIPMASK : 0) | (s.flags & kBarrel ? NX_TABLET_BUTTON_PENLOWERSIDEMASK : 0));
            point.pressure = UInt16(s.pressure * 65535 / kPressureMax);
            point.tilt.x = tabletTilt(s.tiltX);
            point.tilt.y = tabletTilt(-s.tiltY);
            point.deviceID = device;
            out.payload.location.x = SInt32(unitFloat(uint32_t(s.x), xMax));
            out.payload.location.y = SInt32(unitFloat(uint32_t(s.y), yMax));
            out.extension.flags = NX_EVENT_EXTENSION_LOCATION_TYPE_FLOAT | NX_EVENT_EXTENSION_LOCATION_DEVICE_SCALED;
            if (pen.kind == PenEvent::Down || pen.kind == PenEvent::Up) {
                const bool press = pen.kind == PenEvent::Down;
                out.payload.type = pen.right ? (press ? NX_RMOUSEDOWN : NX_RMOUSEUP) : (press ? NX_LMOUSEDOWN : NX_LMOUSEUP);
                data.mouse.eventNum = SInt16(pen.press);
                data.mouse.click = pen.clicks;
                data.mouse.pressure = UInt8(point.pressure ? (point.pressure >> 8 ? point.pressure >> 8 : 1) : 0);
                data.mouse.buttonNumber = pen.right;
                data.mouse.subType = NX_SUBTYPE_TABLET_POINT;
                data.mouse.tablet.point = point;
            } else {
                out.payload.type = pen.kind == PenEvent::Move ? NX_MOUSEMOVED : pen.right ? NX_RMOUSEDRAGGED : NX_LMOUSEDRAGGED;
                data.mouseMove.subType = NX_SUBTYPE_TABLET_POINT;
                data.mouseMove.tablet.point = point;
            }
        }
        const IOReturn result = gate->runAction(&LiuqinPen::submitAction, &out);
        if (result) {native_pen_stats[10] = uint32_t(result); return;}
        count(9);
        native_hid_pen_activity();
    }

    IOWorkLoop *getWorkLoop() const override {return inputLoop;}
    OSString *newTransportString() const override {return OSString::withCString("SPI");}
    OSString *newProductString() const override {return OSString::withCString("NT36532 Active Pen");}
    OSNumber *newVendorIDNumber() const override {return OSNumber::withNumber(static_cast<unsigned long long>(kVendorId), 32);}
    OSNumber *newProductIDNumber() const override {return OSNumber::withNumber(static_cast<unsigned long long>(kTabletId), 32);}
    IOReturn newReportDescriptor(IOMemoryDescriptor **out) const override {
        if (!out) return kIOReturnBadArgument;
        *out = IOBufferMemoryDescriptor::withBytes(kPenDescriptor, sizeof kPenDescriptor, kIODirectionNone);
        return *out ? kIOReturnSuccess : kIOReturnNoMemory;
    }
    bool start(IOService *provider) override {
        inputLoop = IOWorkLoop::workLoop();
        if (!inputLoop) return false;
        gate = IOCommandGate::commandGate(this);
        if (!gate || inputLoop->addEventSource(gate) != kIOReturnSuccess) return false;
        gateAdded = true;
        inputReport = IOBufferMemoryDescriptor::withCapacity(kEventBytes, kIODirectionNone);
        if (!inputReport) return false;
        // IOHIDEventDriver of the kernel takes an interface with SupportsIOFastPath whatever its usages are ("HID Fast Path" in
        // Info-IOHIDEventDriver.plist); the other fast path services ask for motion sensors or buttons and leave this one alone.
        // HIDServiceGlobalModifiersUsage 1: the event system tells this source the modifier keys.
        if (!setProperty("HIDDefaultBehavior", true) || !setProperty("SupportsIOFastPath", true) || !setProperty("Built-In", true) ||
            !setProperty("HIDServiceGlobalModifiersUsage", 1ULL, 32)) return false;
        return IOHIDDevice::start(provider);
    }
    void stop(IOService *provider) override {
        if (gateAdded) gate->runAction([](OSObject *owner, void *, void *, void *, void *) -> IOReturn {
            static_cast<LiuqinPen *>(owner)->stopping = true;
            return kIOReturnSuccess;
        });
        IOHIDDevice::stop(provider);
    }
    void free() override {
        if (gateAdded) inputLoop->removeEventSource(gate);
        OSSafeReleaseNULL(inputReport);
        OSSafeReleaseNULL(gate);
        OSSafeReleaseNULL(inputLoop);
        IOHIDDevice::free();
    }
};
OSDefineMetaClassAndStructors(LiuqinPen, IOHIDDevice)

extern "C" IOService *liuqin_pen_allocate(void) {return new LiuqinPen;}

// Published once by HidInputProbe.cpp; the device lives until the restart.
static LiuqinPen *gPen;
extern "C" void liuqin_pen_publish(IOService *device) {__atomic_store_n(&gPen, static_cast<LiuqinPen *>(device), __ATOMIC_RELEASE);}

static liuqinpen::PenTracker gTracker;
static liuqinpen::PenRange gRange;
static liuqinpen::PenSide gSide;
// The side buttons that came over Bluetooth: held now, pressed since the newest frame, and the presses that the frames took for theirs.
static uint8_t gHeld, gFresh, gClaimed;
static liuqinpen::PenAway gAway;   // the Bluetooth side's alone

static void act(liuqinpen::PenClick click, unsigned counter) {
    const liuqinpen::PenKey key = liuqinpen::penKey(click);
    if (!key.usage || !&native_hid_key) return;
    native_pen_actions[counter] = native_pen_actions[counter] + 1;
    native_hid_key(key.modifiers, key.usage);
    native_hid_pen_activity();
}
// LiuqinPenButtons.cpp, on another thread than the frames. A pen that went lets go of its buttons without a click.
extern "C" void liuqin_pen_buttons(uint8_t held, bool connected) {
    using namespace liuqinpen;
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    const uint8_t before = __atomic_load_n(&gHeld, __ATOMIC_ACQUIRE), pressed = uint8_t(held & ~before);
    __atomic_fetch_and(&gClaimed, uint8_t(~pressed), __ATOMIC_ACQ_REL);
    __atomic_fetch_or(&gFresh, pressed, __ATOMIC_ACQ_REL);
    __atomic_store_n(&gHeld, held, __ATOMIC_RELEASE);
    const uint8_t done = uint8_t(gAway.change(before, held, ns / 1000000) & ~__atomic_load_n(&gClaimed, __ATOMIC_ACQUIRE));
    // Not while the pen hangs on the tablet's side, where taking it presses them, and not with the display off.
    if (!done || !connected || __atomic_load_n(&gRange.near, __ATOMIC_ACQUIRE) || (&sheng_battery_pen_docked && sheng_battery_pen_docked()) ||
        (&native_legacy_panel_off && __atomic_load_n(&native_legacy_panel_off, __ATOMIC_ACQUIRE) != 0)) return;
    for (unsigned b = 0; b < 2; ++b) if (done & 1u << b) act(awayClick(__atomic_load_n(&native_pen_actions[0], __ATOMIC_ACQUIRE), b), 2);
}
// LiuqinStatus.cpp: MiPadTools says what they do. False for a number that is none.
extern "C" bool liuqin_pen_choose(uint32_t choices) {
    if (!liuqinpen::penChoicesValid(choices)) return false;
    __atomic_store_n(&native_pen_actions[0], choices, __ATOMIC_RELEASE);
    return true;
}
// TouchProbe.cpp, after liuqin_pen_frame: the finger that scrolls, in the panel's axes as the fingers are.
extern "C" bool liuqin_pen_finger(int *x, int *y) {
    int32_t atX, atY;
    if (!gRange.near || !gSide.scrolls(atX, atY)) return false;
    *x = atX; *y = atY;
    return true;
}

static bool letGo(LiuqinPen *pen) {
    gRange.near = false;
    gSide.gone();
    return pen && gTracker.leave([pen](const liuqinpen::PenEvent &e) {pen->post(e);});
}
// The newest 14 bytes; whether the pen is near.
extern "C" bool liuqin_pen_frame(const uint8_t *bytes, unsigned xMax, unsigned yMax, uint64_t nowMs) {
    using namespace liuqinpen;
    LiuqinPen *pen = __atomic_load_n(&gPen, __ATOMIC_ACQUIRE);
    PenSample sample;
    switch (decode(bytes, xMax, yMax, sample)) {
    case PenDecode::Release:
        if (gRange.near) count(4);
        letGo(pen);
        break;
    case PenDecode::Ignore:
        count(bytes[0] == 0xf0 ? 6 : 7);
        break;
    case PenDecode::Sample:
        // A pen that hangs on the tablet's side and charges is not in use (Xiaomi's driver turns the scan off then): it must not move the
        // pointer or keep the fingers out. One that touches the glass is, whatever the last reading of the battery's side says.
        if (!(sample.flags & kTip) && &sheng_battery_pen_docked && sheng_battery_pen_docked()) {
            letGo(pen);
            break;
        }
        if (!gRange.near) IOLog("liuqin pen: near, %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x\n", bytes[0], bytes[1],
                                bytes[2], bytes[3], bytes[4], bytes[5], bytes[6], bytes[7], bytes[8], bytes[9], bytes[10], bytes[11], bytes[12], bytes[13]);
        gRange.frame(nowMs);
        count(2);
        if (sample.flags & kTip) count(3);
        if (uint32_t(sample.pressure) > native_pen_stats[8]) native_pen_stats[8] = uint32_t(sample.pressure);
        if (!sumsToZero(bytes)) count(11);
        for (unsigned i = 0; i < 4; ++i) {
            uint32_t word = 0;
            for (unsigned k = 0; k < 4; ++k) word = word << 8 | (4 * i + k < kBytes ? bytes[4 * i + k] : 0u);
            native_pen_stats[12 + i] = word;
        }
        {
            // Other makers' pens have their buttons in the frame.
            const uint8_t over = __atomic_load_n(&gHeld, __ATOMIC_ACQUIRE);
            const uint8_t held = uint8_t(over | (sample.flags & kBarrel ? kLowerButton : 0) | (sample.flags & kEraser ? kUpperButton : 0));
            __atomic_fetch_or(&gClaimed, over, __ATOMIC_ACQ_REL);
            const PenSide::Out out = gSide.frame(sample, held, __atomic_exchange_n(&gFresh, uint8_t(0), __ATOMIC_ACQ_REL), nowMs,
                                                 __atomic_load_n(&native_pen_actions[0], __ATOMIC_ACQUIRE));
            const auto emit = [pen](const PenEvent &e) {pen->post(e);};
            if (out.away) native_pen_actions[3] = native_pen_actions[3] + 1;
            if (pen && out.away) gTracker.leave(emit);
            if (pen && out.feed) gTracker.frame(turnTilt(turn(sample, &native_legacy_turned && native_legacy_turned != 0),
                                                         &native_touch_rot ? native_touch_rot : 0), nowMs, pen->doubleClickMs(), emit);
            for (unsigned b = 0; b < 2; ++b) act(PenClick(out.clicks[b]), 1);
        }
        break;
    }
    return gRange.near;
}
// Whether the pen is still near when no frame came.
extern "C" bool liuqin_pen_expire(uint64_t nowMs) {
    if (gRange.expire(nowMs)) {
        count(5);
        letGo(__atomic_load_n(&gPen, __ATOMIC_ACQUIRE));
    }
    return gRange.near;
}
extern "C" void liuqin_pen_leave(void) {letGo(__atomic_load_n(&gPen, __ATOMIC_ACQUIRE));}
