// SPDX-License-Identifier: BSD-2-Clause-Patent
// sheng board entry of the QcomDwc3 driver: the controller's classes register here, after the hardware answered, the way a module
// load would register them (see HidInputProbe.cpp for the same deferred metaclass registration).
#include <IOKit/IOLib.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOService.h>
#include <libkern/c++/OSMetaClass.h>
#include <libkern/OSKextLib.h>
#include <pexpert/pexpert.h>
#include <kern/thread.h>
#include "UsbLog.h"
extern kmod_info_t g_kernel_kmod_info;
extern "C" bool qcom_dwc3_bring_up(void);
extern "C" volatile uint32_t *qcom_dwc3_registers(void);
extern "C" void qcom_dwc3_publish(void);
extern "C" bool qcom_dwc3_publish_beside(int (*pause)(void), int (*resume)(void));
extern "C" void qcom_dwc3_diag(bool);
extern "C" void qcom_dwc3_static_init(void) __asm__("__GLOBAL__sub_I_QcomDwc3.cpp");
extern "C" volatile uint32_t native_usb_stats[54];
extern "C" void qcom_dwc3_host_load(int);
// Apple's device and host controller classes and this driver's subclasses of them. False when they cannot be had; native_usb_stats[0] says why.
static bool load_classes(void) {
    // AppleUSBXDCI has no personality of its own, so nothing has loaded it: its constructors and metaclasses, and those of
    // IOUSBDeviceFamily below it, run on this load.
    const OSReturn loaded = OSKextLoadKextWithIdentifier("com.apple.driver.AppleUSBXDCI");
    native_usb_stats[21] = (uint32_t)loaded;
    if (loaded != kOSReturnSuccess && loaded != kOSKextReturnStartStopError) {native_usb_stats[0] = (uint32_t)-9; return false;}
    // The same for host mode: Apple's xHCI driver and the USB host family below it.
    qcom_dwc3_host_load((int)OSKextLoadKextWithIdentifier("com.apple.driver.usb.AppleUSBXHCI"));
    void *handle = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
    if (!handle) {native_usb_stats[0] = (uint32_t)-10; return false;}
    qcom_dwc3_static_init();
    if (OSMetaClass::postModLoad(handle)) {native_usb_stats[0] = (uint32_t)-11; return false;}
    return true;
}
static void worker(void *, wait_result_t) {
    IOSleep(3000);
    if (qcom_dwc3_bring_up() && load_classes()) {
        qcom_dwc3_publish();
        unsigned mode = 0;
        PE_parse_boot_argn("usb", &mode, sizeof mode);
        if (mode == 2 || mode == 3) qcom_dwc3_diag(mode == 3);
    }
    thread_terminate(current_thread());
}
// usb=4: the kernel's messages over the cable (UsbLog.c), and Apple's host stack while a dock or another peripheral is on the port. No wait
// before the log: the start it is for may not last that long. usb-host-role=0 leaves the host stack out.
static void log_worker(void *, wait_result_t) {
    volatile uint32_t *core = qcom_dwc3_bring_up() ? qcom_dwc3_registers() : nullptr;
    IOBufferMemoryDescriptor *dma = core ? IOBufferMemoryDescriptor::withOptions(
        (IOOptionBits)kIODirectionInOut | (IOOptionBits)kIOMemoryPhysicallyContiguous, UsbLogDmaBytes, 4096) : nullptr;
    if (dma && dma->prepare() == kIOReturnSuccess) {
        liuqin_usb_log_start(core, dma->getBytesNoCopy(), dma->getPhysicalSegment(0, nullptr, 0));
        unsigned host = 1;
        PE_parse_boot_argn("usb-host-role", &host, sizeof host);
        IOSleep(3000);
        if (host && (!load_classes() || !qcom_dwc3_publish_beside(liuqin_usb_log_pause, liuqin_usb_log_resume)))
            IOLog("[usb host] not available: %d\n", (int)native_usb_stats[0]);
    } else IOLog("[usb log] no port: bring-up stage %d\n", (int)native_usb_stats[0]);
    thread_terminate(current_thread());
}
extern "C" void sheng_usb_probe(void) {
    unsigned enabled = 0;
    if (!PE_parse_boot_argn("usb", &enabled, sizeof enabled) || !enabled) return;
    thread_t thread = nullptr;
    if (kernel_thread_start(enabled == 4 ? log_worker : worker, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);
}
