// SPDX-License-Identifier: BSD-2-Clause-Patent
// Copyright (c) 2026 Leo Zhang; Copyright (c) 2026-2027, UniXNU contributors.
// Xiaomi's pen as a Bluetooth device: macOS pairs and connects it, and this takes its HID interface in place of macOS's keyboard driver,
// which would type Page Up and Page Down. The buttons go to LiuqinPen.cpp, which has the pen's place on the glass. After PianoPenReports of
// lenzhang/UniXNU-xiaomipad8pro (package/PianoTouch/PianoTouch.cpp, c065d760).
//
// A pen that is not paired has no interface, and its buttons reach nobody: the panel's frames do not have them.
// The class is an IOService of this kernel and calls one function of IOHIDInterface that IOService does not have, open() with an action: the
// first of its own in the public header. It has no reference to that class's metaclass, which the build would have to bind.
#include <libkern/c++/OSOrderedSet.h>
#include <IOKit/IOCatalogue.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/hid/IOHIDInterface.h>
#include <IOKit/hid/IOHIDKeys.h>
#include <libkern/c++/OSArray.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSUnserialize.h>
#include "LiuqinPenButtons.h"

extern "C" {
void liuqin_pen_buttons(uint8_t held, bool connected);   // LiuqinPen.cpp
// kern.unixnu_disp_diag: [0] pens connected now, [1] vendor << 16 | product of the newest, [2] reports, [3] of them with keys, [4] presses of
// the lower button, [5] of the upper one, [6] held now, [7] pens whose report map does not tell where the keys are
volatile uint32_t native_pen_buttons[8];
}

static void count(unsigned i, int by = 1) {__atomic_fetch_add(&native_pen_buttons[i], uint32_t(by), __ATOMIC_RELAXED);}

class LiuqinPenButtons : public IOService {
    OSDeclareDefaultStructors(LiuqinPenButtons)
    IOHIDInterface *interface = nullptr;
    liuqinpen::PenKeys keys;

    // On the HID device's gate.
    void taken(uint8_t held, bool connected) {
        const uint32_t before = __atomic_exchange_n(&native_pen_buttons[6], held, __ATOMIC_ACQ_REL);
        if (held & ~before & liuqinpen::kLowerButton) count(4);
        if (held & ~before & liuqinpen::kUpperButton) count(5);
        liuqin_pen_buttons(held, connected);
    }
    static void arrived(OSObject *owner, AbsoluteTime, IOMemoryDescriptor *report, IOHIDReportType type, UInt32, void *) {
        LiuqinPenButtons *self = static_cast<LiuqinPenButtons *>(owner);
        uint8_t data[liuqinpen::PenKeys::kReportBytes];
        const IOByteCount length = report->getLength(), bytes = length < sizeof data ? length : sizeof data;
        if (type != kIOHIDReportTypeInput || report->readBytes(0, data, bytes) != bytes) return;
        count(2);
        if (!self->keys.report(data, bytes)) return;
        count(3);
        self->taken(self->keys.held(), true);
    }

public:
    IOService *probe(IOService *provider, SInt32 *score) override {
        if (!provider->metaCast("IOHIDInterface")) return nullptr;
        // All three are the HID device's, above the interface.
        OSObject *vendor = provider->copyProperty(kIOHIDVendorIDKey, gIOServicePlane);
        OSObject *product = provider->copyProperty(kIOHIDProductIDKey, gIOServicePlane);
        OSObject *map = provider->copyProperty(kIOHIDReportDescriptorKey, gIOServicePlane);
        const OSNumber *v = OSDynamicCast(OSNumber, vendor), *p = OSDynamicCast(OSNumber, product);
        const OSData *m = OSDynamicCast(OSData, map);
        bool mine = false;
        if (v && p && liuqinpen::penProduct(v->unsigned32BitValue(), p->unsigned32BitValue())) {
            native_pen_buttons[1] = v->unsigned32BitValue() << 16 | p->unsigned32BitValue();
            mine = m && keys.parse(static_cast<const uint8_t *>(m->getBytesNoCopy()), m->getLength());
            if (!mine) {
                count(7);
                IOLog("liuqin pen: %08x has no side buttons where they are looked for\n", native_pen_buttons[1]);
            }
        }
        OSSafeReleaseNULL(vendor); OSSafeReleaseNULL(product); OSSafeReleaseNULL(map);
        return mine ? IOService::probe(provider, score) : nullptr;   // macOS's own driver keeps the others
    }
    bool start(IOService *provider) override {
        if (!IOService::start(provider)) return false;
        interface = static_cast<IOHIDInterface *>(provider);
        if (!interface->open(this, 0, &LiuqinPenButtons::arrived, nullptr)) {
            interface = nullptr;
            IOService::stop(provider);
            return false;
        }
        count(0);
        IOLog("liuqin pen: %08x connected, its side buttons are taken\n", native_pen_buttons[1]);
        registerService();
        return true;
    }
    bool didTerminate(IOService *provider, IOOptionBits options, bool *defer) override {
        if (interface) {
            interface->close(this);
            interface = nullptr;
            count(0, -1);
            taken(0, false);   // a button held while the connection went is let go
        }
        return IOService::didTerminate(provider, options, defer);
    }
};
OSDefineMetaClassAndStructors(LiuqinPenButtons, IOService)

// After the class is registered (HidInputProbe.cpp). The catalogue keeps an entry with KernelConfigTable when the extension daemon fills it
// anew (IOCatalogue::resetAndAddDrivers); one without a bundle belongs to the kernel. The score is above those of macOS's own HID drivers.
extern "C" void liuqin_pen_buttons_match(void) {
    OSArray *drivers = OSArray::withCapacity(4);
    for (const liuqinpen::PenProduct &pen : liuqinpen::kPenProducts) {
        char text[512];
        snprintf(text, sizeof text,
                 "<dict><key>IOClass</key><string>LiuqinPenButtons</string><key>IOProviderClass</key><string>IOHIDInterface</string>"
                 "<key>KernelConfigTable</key><true/><key>VendorID</key><integer>%u</integer><key>ProductID</key><integer>%u</integer>"
                 "<key>IOProbeScore</key><integer>3000</integer></dict>", pen.vendor, pen.product);
        OSObject *one = OSUnserializeXML(text);
        if (drivers && one) drivers->setObject(one);
        OSSafeReleaseNULL(one);
    }
    if (!drivers || drivers->getCount() != sizeof liuqinpen::kPenProducts / sizeof *liuqinpen::kPenProducts || !gIOCatalogue ||
        !gIOCatalogue->addDrivers(drivers, true)) IOLog("liuqin pen: its side buttons cannot be matched\n");
    OSSafeReleaseNULL(drivers);
}
