// SPDX-License-Identifier: BSD-2-Clause-Patent
// The fields and values of IOHIDFamily's IOLLEvent.h that LiuqinPen.cpp uses, with the original layout (liuqin_pen_host.cpp checks the offsets).
#pragma once
#include <cstdint>
using SInt16 = int16_t; using SInt32 = int32_t; using UInt8 = uint8_t; using UInt16 = uint16_t; using UInt32 = uint32_t; using UInt64 = uint64_t;
enum {NX_LMOUSEDOWN = 1, NX_LMOUSEUP, NX_RMOUSEDOWN, NX_RMOUSEUP, NX_MOUSEMOVED, NX_LMOUSEDRAGGED, NX_RMOUSEDRAGGED, NX_TABLETPROXIMITY = 24};
enum {NX_SUBTYPE_TABLET_POINT = 1, NX_TABLET_POINTER_PEN = 1, NX_TABLET_POINTER_ERASER = 3};
enum {NX_TABLET_BUTTON_PENTIPMASK = 1, NX_TABLET_BUTTON_PENLOWERSIDEMASK = 2};
enum {NX_TABLET_CAPABILITY_DEVICEIDMASK = 1, NX_TABLET_CAPABILITY_ABSXMASK = 2, NX_TABLET_CAPABILITY_ABSYMASK = 4,
      NX_TABLET_CAPABILITY_BUTTONSMASK = 0x40, NX_TABLET_CAPABILITY_TILTXMASK = 0x80, NX_TABLET_CAPABILITY_TILTYMASK = 0x100,
      NX_TABLET_CAPABILITY_PRESSUREMASK = 0x400};
enum {NX_EVENT_EXTENSION_LOCATION_INVALID = 1, NX_EVENT_EXTENSION_LOCATION_TYPE_FLOAT = 2, NX_EVENT_EXTENSION_LOCATION_DEVICE_SCALED = 4};
struct NXTabletPointData {
    SInt32 x, y, z;
    UInt16 buttons, pressure;
    struct {SInt16 x, y;} tilt;
    UInt16 rotation;
    SInt16 tangentialPressure;
    UInt16 deviceID;
    SInt16 vendor1, vendor2, vendor3;
};
struct ProximityEvent {
    UInt16 vendorID, tabletID, pointerID, deviceID, systemTabletID, vendorPointerType;
    UInt32 pointerSerialNumber;
    UInt64 uniqueID __attribute__((packed));
    UInt32 capabilityMask;
    UInt8 pointerType, enterProximity;
    SInt16 reserved1;
    SInt32 reserved2[4];
};
union NXEventData {
    struct {
        UInt8 subx, suby; SInt16 eventNum; SInt32 click; UInt8 pressure, buttonNumber, subType, reserved2; SInt32 reserved3;
        union {NXTabletPointData point;} tablet;
    } mouse;
    struct {
        SInt32 dx, dy; UInt8 subx, suby, subType, reserved1; SInt32 reserved2;
        union {NXTabletPointData point;} tablet;
    } mouseMove;
    ProximityEvent proximity;
};
struct NXEvent {
    SInt32 type;
    struct {SInt32 x, y;} location;
    UInt64 time __attribute__((packed));
    SInt32 flags;
    UInt32 window;
    UInt64 service_id __attribute__((packed));
    SInt32 ext_pid;
    NXEventData data;
};
struct NXEventExt {
    NXEvent payload;
    struct {UInt32 flags; UInt32 audit[8];} extension;
};
