/* SPDX-License-Identifier: GPL-2.0-only */
/* The board half of VideoToolbox's paravirtualized codecs: once LiuqinVideo.cpp has the platform up, the transport registers its
 * classes and publishes AppleVideoToolboxParavirtualizationDriver (QcomIris' kernel/VtParavirt.cpp), whose host (VtHost.cpp) decodes
 * and encodes on the VPU (IrisMedia.cpp). vt-paravirt=0 leaves VideoToolbox its own codecs. As in UniXNU-sheng. */
extern "C" int vt_paravirt_attach(void);
/* 1 attached, -1 failed, 0 not reached */
extern "C" volatile int native_vtpv_stats[4];
volatile int native_vtpv_stats[4];

/* Called by LiuqinVideo.cpp once the platform is ready. */
extern "C" void qcom_iris_video_publish(void)
{
    native_vtpv_stats[0] = vt_paravirt_attach() ? -1 : 1;
}
