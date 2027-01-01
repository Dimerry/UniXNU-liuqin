# LiuqinVideo

The video processor (VPU 2.0, "iris") of the Xiaomi Pad 6 Pro under macOS: H.264, HEVC and VP9 decoded, H.264 and HEVC encoded
by the hardware, for every program that uses VideoToolbox. The screen recording of macOS is one of them.

**On the tablet (0.5.1) it decodes HEVC, 8-bit and 4K 10-bit. Since 0.5.5 it encodes too, and from 0.5.6 on the encoder is on.** 0.5.2, the first version that
gives it pictures, stopped the whole tablet at the login, where a remote desktop program tries the encoder, and so did 0.5.4 at the
first picture of a test, after a bus error of the VPU. The encoder's ARP buffer needs protected memory behind a stream of its own
(`LiuqinVideoSecure.h`). With it 0.5.5 encodes H.264 and HEVC on the tablet, 2880 x 1800 at about 200 pictures a second in a test;
a screen recording with it was made too, but lost its key pictures: one had more bytes than the queue to the program (256 KiB). 0.5.6
waits for room in that queue: a recording lost none of 1612 pictures in 44 s, then broke off beside a playing web video, whose
message had overwritten a picture's surface number. Web pages' one-frame previews also crashed the decoder's firmware, by ports
stopped right after a resume. 0.5.9 has a fix for both; not yet tried on the tablet. reports/installer-runs.md has the
details, `scripts/hw-encoder-test/run.sh` tries it.

| Part | Where from |
| --- | --- |
| The driver itself: the firmware's queues and messages, sessions, buffers, VideoToolbox's paravirtualized codecs over it | UniXNU/QcomIris, pinned in `scripts/liuqin_video_sources.py`; not in this repository |
| What this chip does otherwise than the SM8550 that QcomIris is written for | `patches/qcom-iris/`, after Qualcomm's own driver for this chip (msm_vidc, platform waipio) |
| `LiuqinVideo.cpp`: registers, memory for the VPU, interrupt, rails, loading the firmware | after `package/VideoProbe.cpp` of UniXNU-sheng |
| `LiuqinVideoCc.c`: clocks, power domains, resets | after UniXNU-sm8550-common's `Sm8550VideoCc.c`, with the registers of Linux' `videocc-sm8450.c` for the SM8475 |
| `LiuqinVideoSmmu.c`: a context bank of the SMMU for the VPU's two streams | after UniXNU-sm8550-common's `Sm8550AppsSmmu.c`, with the mask that this chip's streams have |
| `LiuqinVideoSecure.h`: the encoder's protected memory, given to the hypervisor's owner CP_NON_PIXEL at the first encoder session | what Qualcomm's device tree and driver do for this chip (`venus_sec_non_pixel`, stream 0x2184), and Linux' `qcom_scm_assign_mem` |
| The firmware, `vpu20_4v.mbn`, signed by Xiaomi for this tablet | fetched by its SHA-256 (`scripts/stage-liuqin-video-firmware.py`); never in this repository |

## What the chip has not

No AV1: the VPU of the Snapdragon 8+ Gen 1 has no decoder for it, so AV1 stays with macOS' software decoder. The driver does not
offer it. A site that sends AV1 to a program that can take HEVC or VP9 as well decides that by itself.

## Boot arguments

| Argument | What it does |
| --- | --- |
| `hw-video=0` | leaves the VPU off; macOS uses its software codecs, as before |
| `hw-encoder=0` | the encoder is not offered; `sudo sysctl kern.hwencoder=0` does the same until the next restart, 1 is the usual setting. 3 copies the pictures without encoding them, +4 is a slow clock, +8 holds the power of the encoding core, +16 asks the firmware for its messages, +32 is one stage, +64 one pipe |
| `vt-paravirt=0` | the VPU is up but VideoToolbox is not told of it |
| `vt-hevc=0`, `vt-vp9=0` | leaves out one of the decoders |
| `log-video=1` | the firmware's messages in the log |

The log's `[video]`, `[video vt]` and `[video media]` rows say how far the start came and what is decoded or encoded.
`sysctl -n kern.hwvideo_diag` says it at any time without root: the firmware's messages, translation faults, the last commands and
buffers, and the state before the last reset. A firmware that stays busy for six seconds with no session is reset.

The firmware is loaded, and the VPU has its clocks, only from the first video on. Between videos its clocks and its own power
domains go off. The rails it votes for stay up, because the panel hangs on the same ones.

## Checked

`scripts/check-video.py`, on a computer: the clocks and the SMMU against register models, and QcomIris' own tests with this chip's
settings, including recordings of 2880 x 1800. On the tablet itself Linux decodes H.264 with the same VPU, firmware, clocks and
memory (yzddmr6/xiaomipad-6pro-mainline); nobody has published a run of its encoder there under anything but Android.

The clock file and everything that links with it is GPL-2.0-only (`LICENSE-GPL-2.0-only`), the rest BSD-2-Clause-Patent (`LICENSE`).
