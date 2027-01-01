/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * YudiCameraProbe.cpp - Board entry point for Xiaomi Pad 6 Max 14 (yudi, SM8475)
 * Titan 680 CAMSS cameras (Front Sony IMX596 + Rear Samsung S5KJN1 + Depth SC202CS).
 *
 * On macOS 27.3, enabled by default (pass cam=0 to disable) and started asynchronously
 * after USB host family initialization so boot is never blocked. Strongly references
 * sheng_uvc_start() so ShengVirtualUvc.late.o is pulled from libNativeLegacyDisplay.late.a.
 */
#include <IOKit/IOLib.h>
#include <kern/thread.h>
#include <pexpert/pexpert.h>
#include "QcomCameraDarwin.h"

#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
extern "C" void sheng_uvc_start(void);
extern "C" int liuqin_camera_raw_publish(void);

static void cameraWorker(void *, wait_result_t)
{
    /* Wait for QcomDwc3 / IOUSBHostFamily & apps-smmu initial load to settle before attaching virtual UVC. */
    IOSleep(5000);
    unsigned lazy = 1u;
    PE_parse_boot_argn("cam-lazy", &lazy, sizeof(lazy));
    if (lazy) {
        /* Stage 146 Lazy Camera Bringup: only program static apps-smmu IFE bypass SMRs (0 mW) before CDSP
         * boots at T+35s, publish Virtual UVC Front/Rear immediately, and defer Titan 680 GDSC/PLL/PMIC
         * power-up until first real camera capture (Photo Booth / FaceTime / `cam probe`). */
        if (qcom_camera_prepare_smmu_only() == 0) {
            (void)liuqin_camera_raw_publish();
            sheng_uvc_start();
        }
    } else if (qcom_camera_probe() == 0) {
        (void)liuqin_camera_raw_publish();
        sheng_uvc_start();
    }
    thread_terminate(current_thread());
}
#endif

extern "C" void sheng_camera_probe(void)
{
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
    unsigned enabled = 1;
    PE_parse_boot_argn("cam", &enabled, sizeof(enabled));
    if (!enabled) return;
    thread_t thread = nullptr;
    if (kernel_thread_start(cameraWorker, nullptr, &thread) == KERN_SUCCESS) {
        thread_deallocate(thread);
    }
#else
    unsigned enabled = 0;
    PE_parse_boot_argn("cam", &enabled, sizeof(enabled));
    if (!enabled) return;
    (void)qcom_camera_probe();
#endif
}
