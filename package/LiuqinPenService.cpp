// SPDX-License-Identifier: BSD-2-Clause-Patent
// Native macOS IOHIDEventService graphics-tablet stylus driver for Xiaomi Pad 6 Pro (liuqin).
// Posts NXEventExt (NX_TABLETPROXIMITY, NX_MOUSEMOVED, NX_LMOUSE*/NX_RMOUSE* with full 16-bit
// 4096-level NXTabletPointData pressure + tilt) inside AppleVendor/NXEvent (0xff00/0x17) events,
// matching macOS WindowServer's native graphics tablet path (same mechanism proven in
// onepluspad-2pro-macos ErhaiPenService on macOS 27 26C5035r).
#include <IOKit/IOService.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOLib.h>
#include <IOKit/hid/IOHIDDevice.h>
#include <IOKit/hidsystem/IOLLEvent.h>
#include <IOKit/hidsystem/IOHIDParameter.h>
#include <kern/clock.h>
#include <libkern/c++/OSArray.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#undef KERNEL_PRIVATE
#include <IOKit/hidevent/IOHIDEventService.h>
#define KERNEL_PRIVATE 1

#include "LiuqinPenTracker.h"

class IOHIDEvent : public OSObject {
public:
    static IOHIDEvent *vendorDefinedEvent(uint64_t timeStamp, uint32_t usagePage, uint32_t usage,
                                          uint32_t version, uint8_t *data, uint32_t length,
                                          IOOptionBits options = 0);
};

static_assert(sizeof(IOHIDEventService) == 0xc8, "IOHIDEventService instance size must match 26C5035r");

extern "C" {
void native_pen_set_sink(void (*)(void *), void *) __attribute__((weak_import));
void native_hid_input_observed(unsigned, int) __attribute__((weak_import));
extern volatile uint32_t native_pen_seq, native_pen_range, native_pen_touch, native_pen_pressure,
    native_pen_buttons, native_pen_hid_reports;
extern volatile int native_pen_x, native_pen_y, native_pen_tilt_x, native_pen_tilt_y;
extern volatile uint32_t native_legacy_turned __attribute__((weak_import));
extern volatile uint32_t native_touch_rot __attribute__((weak_import));
volatile uint32_t native_pen_pmax = liuqin_pen::kDefaultPressureMax;
volatile uint32_t native_pen_drag_ms = 16u;
volatile uint32_t native_pen_coalesced = 0u;
}

namespace {

inline bool pictureTurned() { return &native_legacy_turned && native_legacy_turned != 0u; }

inline uint32_t currentDisplayRotation() {
    if (!&native_touch_rot) return 0u;
    const uint32_t r = __atomic_load_n(&native_touch_rot, __ATOMIC_ACQUIRE);
    return (r == 90u || r == 180u || r == 270u) ? r : 0u;
}

inline int32_t scalePanelCoord(int value, int maximum) {
    if (value < 0) value = 0;
    if (value >= maximum) value = maximum - 1;
    return static_cast<int32_t>((static_cast<int64_t>(value) * liuqin_pen::kCoordMax) / (maximum - 1));
}

inline void rotateTilt(int32_t &tx, int32_t &ty, uint32_t rot) {
    const int32_t otx = tx, oty = ty;
    switch (rot) {
    case 90u:  tx = -oty; ty = otx; break;
    case 180u: tx = -otx; ty = -oty; break;
    case 270u: tx = oty; ty = -otx; break;
    default:   break;
    }
}

inline int32_t clampTilt(int32_t v) {
    return v < -liuqin_pen::kTiltMax ? -liuqin_pen::kTiltMax : (v > liuqin_pen::kTiltMax ? liuqin_pen::kTiltMax : v);
}

}  // namespace

class LiuqinPenService : public IOHIDEventService {
    OSDeclareDefaultStructors(LiuqinPenService)

    static constexpr uint32_t kPageAppleVendor = 0xff00, kUsageNXEvent = 0x17;
    static constexpr uint16_t kVendorId = 0x2717, kTabletId = 0x5055; // Xiaomi VID
    static constexpr uint16_t kGeneralStylus = 0x0802; // Wacom transducer code recognized by AppKit/Qt/Krita

    IOWorkLoop *penLoop = nullptr;
    IOTimerEventSource *flushTimer = nullptr;
    liuqin_pen::PenTracker tracker{};
    liuqin_pen::PenSample deferredSample{};
    uint64_t deferredMs = 0;
    uint64_t lastMotionNs = 0;
    uint32_t modifiers = 0;
    uint32_t clickMs = 500;
    uint32_t lastSeq = 0;
    uint32_t logBudget = 16;
    uint8_t lastFlags = 0;
    bool hasDeferred = false;

    static void penNotify(void *context) {
        auto *self = static_cast<LiuqinPenService *>(context);
        if (self && self->penLoop) self->penLoop->runAction(&LiuqinPenService::penAction, self);
    }

    static IOReturn penAction(OSObject *owner, void *, void *, void *, void *) {
        auto *self = OSDynamicCast(LiuqinPenService, owner);
        if (self) self->processPending();
        return kIOReturnSuccess;
    }

    static void flushFired(OSObject *owner, IOTimerEventSource *) {
        auto *self = OSDynamicCast(LiuqinPenService, owner);
        if (self) self->flushDeferred();
    }

    void flushDeferred() {
        if (!hasDeferred) return;
        hasDeferred = false;
        uint64_t ns = 0;
        absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
        const uint32_t dclick = __atomic_load_n(&clickMs, __ATOMIC_RELAXED);
        tracker.frame(deferredSample, deferredMs, dclick, [this](const liuqin_pen::PenEvent &e) { post(e); });
        lastFlags = deferredSample.flags;
        lastMotionNs = ns;
    }

    void post(const liuqin_pen::PenEvent &pen) {
        using namespace liuqin_pen;
        const uint16_t device = pen.eraser ? 2u : 1u;
        const uint64_t now = mach_absolute_time();
        uint64_t ns = 0;
        absolutetime_to_nanoseconds(now, &ns);

        NXEventExt out{};
        NXEventData &data = out.payload.data;
        out.payload.time = ns;
        out.payload.flags = SInt32(__atomic_load_n(&modifiers, __ATOMIC_RELAXED));
        out.payload.service_id = getRegistryEntryID();

        if (pen.kind == PenEvent::Enter || pen.kind == PenEvent::Leave) {
            out.payload.type = NX_TABLETPROXIMITY;
            out.extension.flags = NX_EVENT_EXTENSION_LOCATION_INVALID;
            data.proximity.vendorID = kVendorId;
            data.proximity.tabletID = kTabletId;
            data.proximity.pointerID = data.proximity.deviceID = device;
            data.proximity.vendorPointerType = kGeneralStylus;
            data.proximity.uniqueID = data.proximity.pointerSerialNumber = 1;
            data.proximity.capabilityMask =
                NX_TABLET_CAPABILITY_DEVICEIDMASK | NX_TABLET_CAPABILITY_ABSXMASK |
                NX_TABLET_CAPABILITY_ABSYMASK | NX_TABLET_CAPABILITY_BUTTONSMASK |
                NX_TABLET_CAPABILITY_TILTXMASK | NX_TABLET_CAPABILITY_TILTYMASK |
                NX_TABLET_CAPABILITY_PRESSUREMASK;
            data.proximity.pointerType = pen.eraser ? NX_TABLET_POINTER_ERASER : NX_TABLET_POINTER_PEN;
            data.proximity.enterProximity = (pen.kind == PenEvent::Enter) ? 1 : 0;
        } else {
            NXTabletPointData point{};
            point.x = pen.sample.x;
            point.y = pen.sample.y;
            point.buttons = ((pen.sample.flags & kFlagTip) ? NX_TABLET_BUTTON_PENTIPMASK : 0u) |
                            ((pen.sample.flags & kFlagBarrel) ? NX_TABLET_BUTTON_PENLOWERSIDEMASK : 0u);
            const uint32_t pmax = __atomic_load_n(&native_pen_pmax, __ATOMIC_RELAXED);
            point.pressure = scalePressure16(pen.sample.pressure, pmax);
            // macOS tablet tilt Y grows away from the user (opposite screen Y).
            point.tilt.x = SInt16((pen.sample.tiltX * 32767) / kTiltMax);
            point.tilt.y = SInt16((-pen.sample.tiltY * 32767) / kTiltMax);
            point.deviceID = device;

            out.payload.location.x = SInt32(unitFloat(static_cast<uint32_t>(pen.sample.x), kCoordMax));
            out.payload.location.y = SInt32(unitFloat(static_cast<uint32_t>(pen.sample.y), kCoordMax));
            out.extension.flags = NX_EVENT_EXTENSION_LOCATION_TYPE_FLOAT | NX_EVENT_EXTENSION_LOCATION_DEVICE_SCALED;

            if (pen.kind == PenEvent::Down || pen.kind == PenEvent::Up) {
                const bool press = (pen.kind == PenEvent::Down);
                out.payload.type = pen.right
                    ? (press ? NX_RMOUSEDOWN : NX_RMOUSEUP)
                    : (press ? NX_LMOUSEDOWN : NX_LMOUSEUP);
                data.mouse.eventNum = SInt16(pen.press);
                data.mouse.click = pen.clicks;
                const uint8_t p8 = UInt8(point.pressure >> 8);
                data.mouse.pressure = point.pressure ? (p8 ? p8 : 1u) : 0u;
                data.mouse.buttonNumber = pen.right ? 1 : 0;
                data.mouse.subType = NX_SUBTYPE_TABLET_POINT;
                data.mouse.tablet.point = point;
            } else {
                out.payload.type = (pen.kind == PenEvent::Move)
                    ? NX_MOUSEMOVED
                    : (pen.right ? NX_RMOUSEDRAGGED : NX_LMOUSEDRAGGED);
                data.mouseMove.subType = NX_SUBTYPE_TABLET_POINT;
                data.mouseMove.tablet.point = point;
            }
        }

        IOHIDEvent *event = IOHIDEvent::vendorDefinedEvent(
            now, kPageAppleVendor, kUsageNXEvent, 0,
            reinterpret_cast<UInt8 *>(&out), static_cast<uint32_t>(sizeof(out)), 0);
        if (!event) return;
        dispatchEvent(event);
        event->release();
        native_pen_hid_reports = native_pen_hid_reports + 1;
        if (&native_hid_input_observed) native_hid_input_observed(6, 0);
        if (logBudget > 0) {
            --logBudget;
            IOLog("[pen] nx kind=%u type=%u xy=%d,%d p=%u clicks=%d right=%u\n",
                  static_cast<unsigned>(pen.kind), static_cast<unsigned>(out.payload.type),
                  pen.sample.x, pen.sample.y, pen.sample.pressure, pen.clicks, pen.right ? 1u : 0u);
        }
    }

    void processPending() {
        const uint32_t before = native_pen_seq;
        if ((before & 1u) || before == lastSeq) return;
        __asm__ volatile("dmb ish" ::: "memory");
        const uint32_t range = native_pen_range, touch = native_pen_touch;
        const uint32_t pressure = native_pen_pressure, btns = native_pen_buttons;
        const int px = native_pen_x, py = native_pen_y;
        int32_t tx = native_pen_tilt_x, ty = native_pen_tilt_y;
        __asm__ volatile("dmb ish" ::: "memory");
        if (native_pen_seq != before) return;
        lastSeq = before;

        if (!range) {
            if (flushTimer) flushTimer->cancelTimeout();
            if (hasDeferred) flushDeferred();
            tracker.leave([this](const liuqin_pen::PenEvent &e) { post(e); });
            lastFlags = 0;
            lastMotionNs = 0;
            return;
        }

        int32_t x = scalePanelCoord(px, 18000);
        int32_t y = scalePanelCoord(py, 28800);
        if (pictureTurned()) {
            const int32_t col = x;
            x = y;
            y = static_cast<int32_t>(liuqin_pen::kCoordMax) - col;
            const int32_t otx = tx;
            tx = ty;
            ty = -otx;
        }
        // SkyLight rotates DEVICE_SCALED cursor position with display rotation automatically;
        // tilt is passed through raw, so rotate tilt here.
        rotateTilt(tx, ty, currentDisplayRotation());

        liuqin_pen::PenSample sample{};
        sample.x = x;
        sample.y = y;
        sample.pressure = pressure > liuqin_pen::kPressureMax ? liuqin_pen::kPressureMax : pressure;
        sample.tiltX = clampTilt(tx);
        sample.tiltY = clampTilt(ty);
        sample.flags = static_cast<uint8_t>(
            (touch ? liuqin_pen::kFlagTip : 0u) |
            ((btns & 1u) ? liuqin_pen::kFlagBarrel : 0u) |
            ((btns & 2u) ? liuqin_pen::kFlagEraser : 0u));

        uint64_t ns = 0;
        absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
        const uint64_t nowMs = ns / 1000000ull;

        // Pace steady-state Move/Drag frames to match the 120 Hz display cadence (default 8 ms) so
        // 240 Hz SPI packets cannot starve AppKit / PencilKit live-stroke Metal presentation during
        // thick high-pressure strokes. Enter/Down/Up/Leave and button changes dispatch immediately,
        // flushing any held tail sample first so zero stroke endpoints are ever lost.
        const bool steadyState = tracker.inRange() && (sample.flags == lastFlags);
        uint32_t dragMs = __atomic_load_n(&native_pen_drag_ms, __ATOMIC_RELAXED);
        if (dragMs > 32u) dragMs = 32u;
        if (steadyState && dragMs > 0u && lastMotionNs != 0u) {
            const uint64_t minNs = static_cast<uint64_t>(dragMs) * 1000000ull;
            if (ns >= lastMotionNs && (ns - lastMotionNs) < minNs) {
                deferredSample = sample;
                deferredMs = nowMs;
                hasDeferred = true;
                native_pen_coalesced = native_pen_coalesced + 1u;
                const uint32_t remUs = static_cast<uint32_t>((minNs - (ns - lastMotionNs) + 999ull) / 1000ull);
                if (flushTimer) flushTimer->setTimeoutUS(remUs ? remUs : 1u);
                return;
            }
        }

        if (flushTimer) flushTimer->cancelTimeout();
        if (hasDeferred) {
            if (!steadyState) flushDeferred();
            else hasDeferred = false;
        }

        const uint32_t dclick = __atomic_load_n(&clickMs, __ATOMIC_RELAXED);
        tracker.frame(sample, nowMs, dclick, [this](const liuqin_pen::PenEvent &e) { post(e); });
        lastFlags = sample.flags;
        lastMotionNs = ns;
    }

protected:
    bool handleStart(IOService *provider) override {
        if (!IOHIDEventService::handleStart(provider)) return false;
        penLoop = IOWorkLoop::workLoop();
        if (!penLoop) return false;
        flushTimer = IOTimerEventSource::timerEventSource(this, &LiuqinPenService::flushFired);
        if (!flushTimer || penLoop->addEventSource(flushTimer) != kIOReturnSuccess) {
            OSSafeReleaseNULL(flushTimer);
            OSSafeReleaseNULL(penLoop);
            return false;
        }

        OSDictionary *pair = OSDictionary::withCapacity(2);
        OSNumber *page = OSNumber::withNumber(kPageAppleVendor, 32);
        OSNumber *usage = OSNumber::withNumber(kUsageNXEvent, 32);
        const OSObject *first = pair;
        OSArray *pairs = nullptr;
        if (pair && page && usage &&
            pair->setObject(kIOHIDDeviceUsagePageKey, page) &&
            pair->setObject(kIOHIDDeviceUsageKey, usage)) {
            pairs = OSArray::withObjects(&first, 1);
        }
        const bool ok = pairs &&
            setProperty(kIOHIDDeviceUsagePairsKey, pairs) &&
            setProperty(kIOHIDServiceGlobalModifiersUsageKey, 1, 32) &&
            setProperty(kIOHIDTransportKey, "SPI") &&
            setProperty(kIOHIDProductKey, "Xiaomi Smart Pen") &&
            setProperty(kIOHIDBuiltInKey, true);
        OSSafeReleaseNULL(pairs);
        OSSafeReleaseNULL(usage);
        OSSafeReleaseNULL(page);
        OSSafeReleaseNULL(pair);
        if (!ok) {
            penLoop->removeEventSource(flushTimer);
            OSSafeReleaseNULL(flushTimer);
            OSSafeReleaseNULL(penLoop);
            return false;
        }
        if (&native_pen_set_sink) native_pen_set_sink(&LiuqinPenService::penNotify, this);
        IOLog("[pen] LiuqinPenService (IOHIDEventService NXEventExt) started\n");
        return true;
    }

    void handleStop(IOService *provider) override {
        if (&native_pen_set_sink) native_pen_set_sink(nullptr, nullptr);
        if (flushTimer) {
            flushTimer->cancelTimeout();
            if (penLoop) penLoop->removeEventSource(flushTimer);
            OSSafeReleaseNULL(flushTimer);
        }
        hasDeferred = false;
        tracker.leave([this](const liuqin_pen::PenEvent &e) { post(e); });
        OSSafeReleaseNULL(penLoop);
        IOHIDEventService::handleStop(provider);
    }

    OSString *getTransport() override { return OSDynamicCast(OSString, getProperty(kIOHIDTransportKey)); }
    OSString *getProduct() override { return OSDynamicCast(OSString, getProperty(kIOHIDProductKey)); }
    OSArray *getDeviceUsagePairs() override { return OSDynamicCast(OSArray, getProperty(kIOHIDDeviceUsagePairsKey)); }

public:
    IOReturn setSystemProperties(OSDictionary *properties) override {
        if (properties) {
            if (auto *flags = OSDynamicCast(OSNumber, properties->getObject(kIOHIDKeyboardGlobalModifiersKey)))
                __atomic_store_n(&modifiers, flags->unsigned32BitValue(), __ATOMIC_RELAXED);
            if (auto *ns = OSDynamicCast(OSNumber, properties->getObject(kIOHIDClickTimeKey)))
                __atomic_store_n(&clickMs, uint32_t(ns->unsigned64BitValue() / 1000000ull), __ATOMIC_RELAXED);
        }
        return IOHIDEventService::setSystemProperties(properties);
    }
};

OSDefineMetaClassAndStructors(LiuqinPenService, IOHIDEventService)

extern "C" IOService *native_pen_service_allocate(void) { return new LiuqinPenService; }
