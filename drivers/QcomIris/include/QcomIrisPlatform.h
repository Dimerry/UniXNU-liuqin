/* SPDX-License-Identifier: GPL-2.0-only */
/* Per-SoC constants of the iris decoder/encoder bridge. The build selects the board's generation with
 * -DQCOM_IRIS_SOC_SM8450=1; without it the code keeps the SM8550 (VPU 3.0 / vpu30_4v) defaults. SM8450/SM8475
 * (Iris2 / vpu20_4v) shares the HFI Gen 2 protocol and VPU3 register layout, with the platform capabilities
 * and resume command of the released SM8450 driver. */
#ifndef QCOM_IRIS_PLATFORM_H
#define QCOM_IRIS_PLATFORM_H
#ifndef QCOM_IRIS_SOC_SM8450
#define QCOM_IRIS_SOC_SM8450 0
#endif
#if QCOM_IRIS_SOC_SM8450
/* platform_inst_cap_sm8450 (iris_platform_gen2.c) and resume_without_payload. */
#define QCOM_IRIS_MAX_MBPF (((8192u * 4320u) / 256u) * 2u)
#define QCOM_IRIS_MEDIA_MAX_WIDTH 8192u
#define QCOM_IRIS_MEDIA_MAX_HEIGHT 8192u
#define QCOM_IRIS_RESUME_WITHOUT_PAYLOAD 1
/* The released SM8450 driver and the vpu20_4v.mbn firmware carry H.264, HEVC and VP9 decoders. The firmware has no
 * AV1 decoder symbols at all (strings in vpu20_4v.mbn: 0 AV1 mentions), so AV1 stays off and cannot be opted in. */
#define QCOM_IRIS_DEFAULT_HEVC 1
#define QCOM_IRIS_DEFAULT_VP9 1
#define QCOM_IRIS_DEFAULT_AV1 0
#else
#define QCOM_IRIS_MAX_MBPF ((8192u * 4352u) / 256u)
#define QCOM_IRIS_MEDIA_MAX_WIDTH 8192u
#define QCOM_IRIS_MEDIA_MAX_HEIGHT 4352u
#define QCOM_IRIS_RESUME_WITHOUT_PAYLOAD 0
#define QCOM_IRIS_DEFAULT_HEVC 1
#define QCOM_IRIS_DEFAULT_VP9 1
#define QCOM_IRIS_DEFAULT_AV1 1
#endif
#endif
