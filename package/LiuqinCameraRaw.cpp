// SPDX-License-Identifier: BSD-2-Clause-Patent
// Sm8475Camera user client: maps the camera RAW10 ring into user space and lets
// Liuqin Camera run its own ISP without going through Virtual UVC / AVFoundation.
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <IOKit/IOKitKeys.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOPlatformExpert.h>
#include <kern/clock.h>
#include <libkern/OSKextLib.h>
#include <libkern/c++/OSDictionary.h>
#include <mach/kmod.h>
#include <mach/mach_time.h>
#include "QcomCameraDarwin.h"
#include "Sm8475CameraABI.h"

extern kmod_info_t g_kernel_kmod_info;
extern "C" void liuqin_camera_raw_static_init(void) __asm__("__GLOBAL__sub_I_LiuqinCameraRaw.cpp");

namespace {

enum SlotState : uint8_t { slotFree, slotWriting, slotReady, slotHeld };

struct RawToken {
    IOBufferMemoryDescriptor *ring = nullptr;
    uint32_t sensor = 0;       // ABI sensor: 1 rear, 2 front
    uint64_t serial = 0;
    uint64_t lastSeq = 0;
    uint64_t produced = 0;
    uint64_t dropped = 0;
};

IOLock *gServeLock = nullptr;
RawToken gToken;
SlotState gSlotState[kSm8475CameraSlots];
Sm8475CameraLiveFrame gSlots[kSm8475CameraSlots];
Sm8475CameraLiveStatus gStatus;
uint64_t gTokenSerial = 0;
bool gPublished = false;

void describeFrame(Sm8475CameraLiveFrame &f, uint32_t slot, const QcomCameraRawInfo &ri)
{
    memset(&f, 0, sizeof f);
    f.version = kSm8475CameraLiveVersion;
    f.sensor = ri.sensor;
    f.slot = slot;
    f.width = ri.width;
    f.height = ri.height;
    f.stride = ri.stride;
    f.bayer = ri.bayer;
    f.black = ri.black;
    f.exposure = ri.exposure;
    f.gain = ri.gain;
    f.gainUnit = ri.gain_unit;
    f.bytes = ri.bytes;
    f.sequence = ri.sequence;
    f.sofTicks = mach_absolute_time();
    f.drops = gStatus.dropped;
}

void clearSlots()
{
    for (unsigned i = 0; i < kSm8475CameraSlots; ++i) gSlotState[i] = slotFree;
}

} // namespace

class Sm8475Camera;

class Sm8475CameraUserClient : public IOUserClient {
    OSDeclareDefaultStructors(Sm8475CameraUserClient)
public:
    bool initWithTask(task_t owningTask, void *securityToken, UInt32 type, OSDictionary *properties) override;
    bool start(IOService *provider) override;
    IOReturn clientClose() override;
    void free() override;
    IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *a, IOExternalMethodDispatch *dispatch,
                            OSObject *target, void *reference) override;
    IOReturn clientMemoryForType(UInt32 type, IOOptionBits *options, IOMemoryDescriptor **memory) override;
private:
    IOReturn liveMethod(uint32_t selector, IOExternalMethodArguments *a);
    IOReturn startLive(const Sm8475CameraLiveStartArgs &args);
    IOReturn stopLive(uint32_t sensor);
    IOReturn liveLens(const Sm8475CameraLiveLensArgs &args, void *out);
    IOReturn liveWait(void *out);
    IOReturn liveRelease(const Sm8475CameraLiveReleaseArgs &args);
    task_t owningTask_ = nullptr;
    bool closed_ = false;
    bool active_ = false;
    uint32_t sensor_ = 0;       // 1 rear, 2 front
    uint64_t serial_ = 0;
};

OSDefineMetaClassAndStructors(Sm8475CameraUserClient, IOUserClient)

class Sm8475Camera : public IOService {
    OSDeclareDefaultStructors(Sm8475Camera)
public:
    bool start(IOService *provider) override;
    IOReturn newUserClient(task_t owningTask, void *securityID, UInt32 type, OSDictionary *properties,
                           IOUserClient **handler) override;
};
OSDefineMetaClassAndStructors(Sm8475Camera, IOService)

bool Sm8475Camera::start(IOService *provider)
{
    if (!IOService::start(provider)) return false;
    setProperty("IOUserClientClass", "Sm8475CameraUserClient");
    registerService();
    IOLog("liuqin raw camera: service registered\n");
    return true;
}

IOReturn Sm8475Camera::newUserClient(task_t owningTask, void *securityID, UInt32 type, OSDictionary *properties,
                                     IOUserClient **handler)
{
    return IOService::newUserClient(owningTask, securityID, type, properties, handler);
}

bool Sm8475CameraUserClient::initWithTask(task_t owningTask, void *securityToken, UInt32 type, OSDictionary *properties)
{
    if (type != 0) return false;
    bool allowed = clientHasPrivilege(securityToken, kIOClientPrivilegeAdministrator) == kIOReturnSuccess ||
                   clientHasPrivilege(securityToken, "console") == kIOReturnSuccess;
    if (!allowed) {
        OSObject *e = copyClientEntitlement(owningTask, "org.unixnu.camera.client");
        allowed = (e == kOSBooleanTrue);
        if (e) e->release();
    }
    if (!allowed) {
        IOLog("liuqin raw camera: client rejected (no admin/console/entitlement)\n");
        return false;
    }
    if (!IOUserClient::initWithTask(owningTask, securityToken, type, properties)) return false;
    owningTask_ = owningTask;
    return true;
}

bool Sm8475CameraUserClient::start(IOService *provider)
{
    if (!IOUserClient::start(provider)) return false;
    setProperty(kIOUserClientDefaultLockingKey, kOSBooleanTrue);
    return true;
}

IOReturn Sm8475CameraUserClient::clientClose()
{
    if (!gServeLock) return kIOReturnSuccess;
    IOReturn rc = kIOReturnSuccess;
    IOLockLock(gServeLock);
    closed_ = true;
    IOBufferMemoryDescriptor *ring = nullptr;
    uint32_t sensor = 0;
    const bool owned = active_ && serial_ != 0 && serial_ == gToken.serial;
    if (owned) {
        sensor = sensor_;
        gToken.serial = 0;
        gToken.sensor = 0;
        gToken.lastSeq = 0;
        gStatus.state = kSm8475CameraStopped;
        gStatus.cleanOff = 1;
        active_ = false;
        serial_ = 0;
        sensor_ = 0;
        clearSlots();
        ring = gToken.ring;
        gToken.ring = nullptr;
    }
    IOLockUnlock(gServeLock);
    if (ring) ring->release();
    if (owned && (sensor == 1u || sensor == 2u)) qcom_camera_stop(sensor - 1u);
    if (!isInactive()) terminate();
    return rc;
}

void Sm8475CameraUserClient::free()
{
    if (gServeLock) {
        IOBufferMemoryDescriptor *ring = nullptr;
        IOLockLock(gServeLock);
        if (serial_ != 0 && serial_ == gToken.serial) {
            gToken.serial = 0;
            gToken.sensor = 0;
            gToken.lastSeq = 0;
            clearSlots();
            ring = gToken.ring;
            gToken.ring = nullptr;
        }
        active_ = false;
        serial_ = 0;
        sensor_ = 0;
        IOLockUnlock(gServeLock);
        if (ring) ring->release();
    }
    IOUserClient::free();
}

IOReturn Sm8475CameraUserClient::startLive(const Sm8475CameraLiveStartArgs &args)
{
    if (args.version != kSm8475CameraLiveVersion || (args.sensor != kSm8475CameraRear && args.sensor != kSm8475CameraFront))
        return kIOReturnBadArgument;
    const IOOptionBits options = IOOptionBits(kIODirectionInOut) | IOOptionBits(kIOMemoryKernelUserShared);
    const uint64_t ringBytes = kSm8475CameraSlots * uint64_t(kSm8475CameraSlotBytes);
    auto *ring = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, options, ringBytes, 1);
    if (!ring || !ring->getBytesNoCopy()) {
        if (ring) ring->release();
        IOLog("liuqin raw camera: ring allocation failed\n");
        return kIOReturnNoMemory;
    }
    memset(ring->getBytesNoCopy(), 0, ringBytes);

    IOLockLock(gServeLock);
    if (gToken.serial != 0 || active_) {
        IOLockUnlock(gServeLock);
        ring->release();
        return kIOReturnBusy;
    }
    gToken.ring = ring;
    gToken.sensor = args.sensor;
    gToken.serial = ++gTokenSerial;
    gToken.lastSeq = 0;
    gToken.produced = 0;
    gToken.dropped = 0;
    sensor_ = args.sensor;
    serial_ = gToken.serial;
    active_ = true;
    closed_ = false;
    clearSlots();
    memset(&gStatus, 0, sizeof gStatus);
    gStatus.version = kSm8475CameraLiveVersion;
    gStatus.sensor = args.sensor;
    gStatus.state = kSm8475CameraStarting;
    IOLockUnlock(gServeLock);

    const int rc = qcom_camera_start(args.sensor - 1u);
    if (rc != 0) {
        IOBufferMemoryDescriptor *ringToFree = nullptr;
        IOLockLock(gServeLock);
        if (gToken.serial == serial_) {
            ringToFree = gToken.ring;
            gToken.ring = nullptr;
            gToken.serial = 0;
            gToken.sensor = 0;
            gToken.lastSeq = 0;
            active_ = false;
            serial_ = 0;
            sensor_ = 0;
            clearSlots();
            gStatus.state = kSm8475CameraFailed;
            gStatus.failedStep = 1;
            gStatus.cleanOff = 1;
        }
        IOLockUnlock(gServeLock);
        if (ringToFree) ringToFree->release();
        IOLog("liuqin raw camera: start sensor=%u failed rc=%d\n", args.sensor, rc);
        return kIOReturnError;
    }

    IOBufferMemoryDescriptor *staleRing = nullptr;
    uint32_t staleSensor = 0;
    IOLockLock(gServeLock);
    if (closed_ || !active_ || gToken.serial != serial_ || serial_ != gToken.serial) {
        /* clientClose() may have won the race while we were starting hardware. */
        staleRing = (gToken.serial == serial_) ? gToken.ring : nullptr;
        if (gToken.serial == serial_) {
            gToken.ring = nullptr;
            gToken.serial = 0;
            gToken.sensor = 0;
            gToken.lastSeq = 0;
            clearSlots();
        }
        staleSensor = args.sensor;
        active_ = false;
        serial_ = 0;
        sensor_ = 0;
        gStatus.state = kSm8475CameraStopped;
        gStatus.cleanOff = 1;
        IOLockUnlock(gServeLock);
        if (staleRing) staleRing->release();
        if (staleSensor == 1u || staleSensor == 2u) qcom_camera_stop(staleSensor - 1u);
        return kIOReturnNotOpen;
    }
    gStatus.state = kSm8475CameraStreaming;
    IOLockUnlock(gServeLock);
    IOLog("liuqin raw camera: started sensor=%u\n", args.sensor);
    return kIOReturnSuccess;
}

IOReturn Sm8475CameraUserClient::stopLive(uint32_t sensor)
{
    if (!gServeLock) return kIOReturnNotReady;
    IOBufferMemoryDescriptor *ring = nullptr;
    IOLockLock(gServeLock);
    if (gToken.serial == 0 || !active_ || serial_ != gToken.serial) {
        IOLockUnlock(gServeLock);
        return kIOReturnNotOpen;
    }
    gToken.serial = 0;
    gToken.sensor = 0;
    gToken.lastSeq = 0;
    active_ = false;
    serial_ = 0;
    sensor_ = 0;
    clearSlots();
    ring = gToken.ring;
    gToken.ring = nullptr;
    gStatus.state = kSm8475CameraStopped;
    gStatus.cleanOff = 1;
    gStatus.produced = gToken.produced;
    gStatus.dropped = gToken.dropped;
    IOLockUnlock(gServeLock);
    if (ring) ring->release();
    (void)sensor;
    return kIOReturnSuccess;
}

IOReturn Sm8475CameraUserClient::liveLens(const Sm8475CameraLiveLensArgs &args, void *out)
{
    if (args.version != kSm8475CameraLiveVersion) return kIOReturnBadArgument;
    if (args.position != kSm8475CameraLensKeep && args.position > 1023u) return kIOReturnBadArgument;
    Sm8475CameraLiveLensState st = {};
    st.version = kSm8475CameraLiveVersion;
    if (args.position != kSm8475CameraLensKeep) {
        if (qcom_camera_set_lens_position(args.position) != 0) return kIOReturnError;
        st.position = args.position;
    } else {
        uint32_t pos = 0;
        (void)qcom_camera_get_lens_position(&pos);
        st.position = pos;
    }
    st.state = kSm8475CameraLensOn;
    memcpy(out, &st, sizeof st);
    return kIOReturnSuccess;
}

IOReturn Sm8475CameraUserClient::liveWait(void *out)
{
    IOLockLock(gServeLock);
    if (closed_ || !active_ || gToken.serial == 0 || serial_ != gToken.serial) {
        IOLockUnlock(gServeLock);
        return kIOReturnNotOpen;
    }
    unsigned slot = 0;
    while (slot < kSm8475CameraSlots && gSlotState[slot] != slotFree) ++slot;
    if (slot == kSm8475CameraSlots) {
        ++gToken.dropped;
        gStatus.dropped = gToken.dropped;
        IOLockUnlock(gServeLock);
        return kIOReturnBusy;
    }
    IOBufferMemoryDescriptor *ring = gToken.ring;
    if (!ring) { IOLockUnlock(gServeLock); return kIOReturnNotReady; }
    ring->retain();
    uint8_t *slotBase = static_cast<uint8_t *>(ring->getBytesNoCopy()) + uint64_t(slot) * kSm8475CameraSlotBytes;
    gSlotState[slot] = slotWriting;
    const uint32_t sensor = sensor_;
    const uint64_t serial = serial_;
    uint32_t lastSeq = (uint32_t)gToken.lastSeq;
    IOLockUnlock(gServeLock);

    QcomCameraRawInfo ri = {};
    const int rc = qcom_camera_grab_raw(sensor - 1u, slotBase, kSm8475CameraSlotBytes, &ri, &lastSeq, 250u);

    IOLockLock(gServeLock);
    ring->release();
    if (closed_ || !active_ || gToken.serial != serial || serial_ != serial) {
        gSlotState[slot] = slotFree;
        IOLockUnlock(gServeLock);
        return kIOReturnNotOpen;
    }
    gToken.lastSeq = lastSeq;
    if (rc == 1) {
        Sm8475CameraLiveFrame f;
        describeFrame(f, slot, ri);
        gSlots[slot] = f;
        gSlotState[slot] = slotHeld;
        ++gToken.produced;
        gStatus.state = kSm8475CameraStreaming;
        gStatus.produced = gToken.produced;
        gStatus.dropped = gToken.dropped;
        memcpy(out, &f, sizeof f);
        IOLockUnlock(gServeLock);
        return kIOReturnSuccess;
    }
    gSlotState[slot] = slotFree;
    IOLockUnlock(gServeLock);
    return rc == 0 ? kIOReturnTimeout : kIOReturnNotReady;
}

IOReturn Sm8475CameraUserClient::liveRelease(const Sm8475CameraLiveReleaseArgs &args)
{
    IOLockLock(gServeLock);
    if (args.version != kSm8475CameraLiveVersion || args.slot >= kSm8475CameraSlots) {
        IOLockUnlock(gServeLock);
        return kIOReturnBadArgument;
    }
    IOReturn rc = kIOReturnBadArgument;
    if (gSlotState[args.slot] == slotHeld && gSlots[args.slot].sequence == args.sequence) {
        gSlotState[args.slot] = slotFree;
        rc = kIOReturnSuccess;
    }
    IOLockUnlock(gServeLock);
    return rc;
}

IOReturn Sm8475CameraUserClient::liveMethod(uint32_t selector, IOExternalMethodArguments *a)
{
    if (selector == kSm8475CameraLiveStart) {
        if (!a->structureInput || a->structureInputSize != sizeof(Sm8475CameraLiveStartArgs) || a->structureOutputSize)
            return kIOReturnBadArgument;
        Sm8475CameraLiveStartArgs args;
        memcpy(&args, a->structureInput, sizeof args);
        return startLive(args);
    }
    if (selector == kSm8475CameraLiveLens) {
        if (!a->structureInput || a->structureInputSize != sizeof(Sm8475CameraLiveLensArgs) ||
            !a->structureOutput || a->structureOutputSize != sizeof(Sm8475CameraLiveLensState))
            return kIOReturnBadArgument;
        Sm8475CameraLiveLensArgs args;
        memcpy(&args, a->structureInput, sizeof args);
        return liveLens(args, a->structureOutput);
    }
    if (selector == kSm8475CameraLiveStop) {
        if (a->structureInputSize || !a->structureOutput || a->structureOutputSize != sizeof(Sm8475CameraLiveStatus))
            return kIOReturnBadArgument;
        uint32_t sensor = 0;
        IOLockLock(gServeLock);
        sensor = sensor_;
        IOLockUnlock(gServeLock);
        IOReturn rc = stopLive(sensor);
        if (!rc) {
            IOLockLock(gServeLock);
            memcpy(a->structureOutput, &gStatus, sizeof gStatus);
            IOLockUnlock(gServeLock);
        }
        if (sensor == 1u || sensor == 2u) qcom_camera_stop(sensor - 1u);
        return rc;
    }
    if (selector == kSm8475CameraLiveInfo) {
        if (a->structureInputSize || !a->structureOutput || a->structureOutputSize != sizeof(Sm8475CameraLiveStatus))
            return kIOReturnBadArgument;
        IOLockLock(gServeLock);
        memcpy(a->structureOutput, &gStatus, sizeof gStatus);
        IOLockUnlock(gServeLock);
        return kIOReturnSuccess;
    }
    if (selector == kSm8475CameraLiveWait) {
        if (a->structureInputSize || !a->structureOutput || a->structureOutputSize != sizeof(Sm8475CameraLiveFrame))
            return kIOReturnBadArgument;
        return liveWait(a->structureOutput);
    }
    if (selector == kSm8475CameraLiveRelease) {
        if (!a->structureInput || a->structureInputSize != sizeof(Sm8475CameraLiveReleaseArgs) || a->structureOutputSize)
            return kIOReturnBadArgument;
        Sm8475CameraLiveReleaseArgs args;
        memcpy(&args, a->structureInput, sizeof args);
        return liveRelease(args);
    }
    return kIOReturnUnsupported;
}

IOReturn Sm8475CameraUserClient::externalMethod(uint32_t selector, IOExternalMethodArguments *a, IOExternalMethodDispatch *,
                                                OSObject *, void *)
{
    if (!a || a->scalarInputCount || a->scalarOutputCount || !gServeLock) return kIOReturnBadArgument;
    if (selector >= kSm8475CameraLiveStart && selector <= kSm8475CameraLiveLens) return liveMethod(selector, a);
    return kIOReturnUnsupported;
}

IOReturn Sm8475CameraUserClient::clientMemoryForType(UInt32 type, IOOptionBits *options, IOMemoryDescriptor **memory)
{
    if (!gServeLock) return kIOReturnNotReady;
    IOBufferMemoryDescriptor *buffer = nullptr;
    IOLockLock(gServeLock);
    if (!closed_ && type == kSm8475CameraMemoryRing && gToken.ring && serial_ == gToken.serial) {
        buffer = gToken.ring;
        buffer->retain();
    }
    IOLockUnlock(gServeLock);
    if (!buffer) return kIOReturnBadArgument;
    *memory = buffer;
    *options = kIOMapReadOnly;
    return kIOReturnSuccess;
}

extern "C" int liuqin_camera_raw_publish(void)
{
    if (gPublished) return 0;
    gServeLock = IOLockAlloc();
    if (!gServeLock) return -1;
    void *handle = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
    if (!handle) return -2;
    liuqin_camera_raw_static_init();
    if (OSMetaClass::postModLoad(handle)) return -3;
    Sm8475Camera *service = OSTypeAlloc(Sm8475Camera);
    if (!service || !service->init() || !service->attach(IOService::getPlatform())) {
        if (service) service->release();
        return -4;
    }
    if (!service->start(IOService::getPlatform())) {
        service->detach(IOService::getPlatform());
        service->release();
        return -5;
    }
    service->release();
    gPublished = true;
    IOLog("liuqin raw camera: publish ok\n");
    return 0;
}
