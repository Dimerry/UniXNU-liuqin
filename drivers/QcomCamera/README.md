# QcomCamera

SM8475 (Cape) camera port for the Xiaomi Pad 6 Pro (`liuqin`), following the staged approach of the
OnePlus Pad 2 Pro camera port. The kernel driver implements the rear Samsung S5KJN1 probe, the
CSIPHY3/CSID0/IFE0 RAW10 capture path and the `Sm8475Camera` UserClient (ABI 2 live ring). The
user-space ISP, app, CLI and CoreMediaIO extension live in `userland/camera` and
`userland/camera-extension`.

The whole path is opt-in: pass boot argument `cam=1`. Without it no camera clocks are raised and no
`Sm8475Camera` service is published.

- enable the RPMh `mxc.lvl`/`mmcx.lvl` votes at low_svs, GCC camera AHB/XO, CAMCC
  `GDSC_CLK` (0x1320c), TITAN_TOP GDSC (0x131dc) and the CCI0 / CAMNOC / MCLK2 clocks
  from the 19.2 MHz XO;
- raise the rear sensor supplies (AVDD load switch GPIO52, DVDD load switch GPIO85,
  PM8350C L1 via `ldoc1` at 1.8 V), drive MCLK2 on GPIO102 at 19.2 MHz and release
  reset GPIO126;
- read the S5KJN1 chip ID register `0x0000` through CCI0 master 1 at address `0x10`;
  `0x38e1` is expected; power the sensor and camera clocks back down and restore the pins;
- after a successful probe, publish `Sm8475Camera`; a client starts the only sensor
  (`kSm8475CameraRear = 1`) and receives 4080x3060 RAW10 frames (stride 5104, GRBG, black 64)
  from a three-slot ring of 16 MiB slots with ABI 2 (`LiveStart`, `LiveWait`, `LiveRelease`,
  `LiveStop`, `LiveInfo`, `LiveLens`). Only `kSm8475CameraLensKeep` is accepted; there is no lens
  motor driver yet. The kernel keeps camera clocks/votes/TITAN/IFE on between streams and powers
  only the sensor/MCLK/rails down on every teardown path.

The probe and capture state is the `[cam]` line of `sysctl -n kern.unixnu_disp_diag`:

```
[cam] st=99 fl=0x6ff id=0x38e1 err=0x0 cci=... gdsc=... gcc=... br=... ld=... votes=... ms=...
```

`st` is the last completed step (negative on failure), `fl` the state bits, `err` the
failure detail, `cci` the CCI version / last status / transfers / failures,
`gdsc` the TITAN_TOP GDSCR/CFG readback, `gcc` the camera AHB/XO branches,
`br` the MCLK2/CCI0 branches, `ld` the L1 vote, `votes` the RPMh result bits, and
`ms` the probe duration.

Remote clients need administrator rights or the `org.unixnu.camera.client` entitlement. The
user-space side is:

- `drivers/QcomCamera/LiuqinCameraIsp.h`, built on `CameraIsp.h`: RAW10 unpack, 180-degree rotation
  (the DTS states `rotation = <180>` for the rear camera), gain-adaptive demosaic, AWB,
  neutral CCM, tone LUT, optional denoise and BT.709 420v/32BGRA output. There is no lens-shading
  table and no measured colour matrix for the S5KJN1 yet;
- `userland/camera`: `LiuqinCamera.app` (live preview and PNG into `~/Pictures`) and
  `liuqin-camera` (`--probe`, `--rear PNG`, `--frames N`), both signed with
  `org.unixnu.camera.client` and built/staged by `scripts/build-wifi-userspace.py`;
- `userland/camera-extension`: `LiuqinCameraExtension.systemextension` and its launchd job
  `org.unixnu.liuqin.camera.extension`, exposing the rear camera as `Back Camera` through
  CoreMediaIO (1280x720, 1280x960 and 640x480 32BGRA). The extension reads the same shared tuning
  file as the app and CLI when a stream starts.

The host ISP test is `userland/camera-extension/tests/isp_host.c`:

```sh
xcrun --sdk macosx clang -std=c11 -O2 -Wall -Wextra -Werror \
    -I userland/camera -I drivers/QcomCamera \
    userland/camera-extension/tests/isp_host.c -lm -o /tmp/liuqin-isp-host
/tmp/liuqin-isp-host
```

Hardware facts are from the mainline liuqin port
(`sm8475-xiaomi-liuqin.dts`, `camcc-sm8450.c`, `i2c-qcom-cci.c`, `s5kjn1.c`) and the
SM8475 GDSC descriptions verified on this tablet:

- CAMCC at `0x0ade0000`, CCI0 at `0x0ac15000`, CCI pins GPIO112/113, MCLK2 GPIO102
  (19.2 MHz from XO), reset GPIO126, load switches GPIO52/85, sensor address `0x10`;
- the CCI clock runs from the XO at 19.2 MHz with the 400 kHz v2 timing set;
- TITAN_TOP and IFE_0 use GDSCR `PWR_ON` polling with `RETAIN_FF_ENABLE` (not the
  SM8450 `CFG_GDSCR` completion bits);
- CSIPHY3 (`0x0acea000`), CSID0 (`0x0acb7000`) and IFE0/VFE0 (`0x0ac62000`) use the
  SM8475 CSID/VFE 680 register layouts and the SM8450 CSIPHY table — not the SM8550
  CSID_LITE/VFE_LITE 780 blocks. The liuqin S5KJN1 mode table is 4080x3060 @ 30 fps,
  link frequency 700 MHz, GRBG. The front camera (Sony IMX596) is not enabled.

On the 8 GB + 128 GB Tianma tablet the path has been built and run with `cam=1`: the rear S5KJN1
probe returns `0x38e1`, the CSIPHY3/CSID0/IFE0 RAW10 stream runs at 30 fps, and the live ring
serves the app and CLI. The driver was verified over 1500 consecutive frames without a capture
timeout, and `liuqin-camera --rear PNG --frames 70` produces a valid 1280x960 preview PNG.

Capture details learned on this tablet:

- The VFE write master keeps a queue of DMA addresses. Both ping-pong buffers are queued before
  streaming (`VFE_BUS_IMAGE_ADDR`), and after every `BUF_DONE` the completed buffer is queued
  again; the stream starts with one CSID `REG_UPDATE` after the VFE/csid configuration and before
  enabling RDI (`RDI_CTRL`).
- Do not clear CSID line/level IRQ status or issue `CSID_IRQ_CMD` every millisecond. Only
  `BUF_DONE` and `RUP_DONE` (plus TOP when set) need clearing; high-rate clearing eventually makes
  RDI drop lines and wedges the VFE frame.
- The S5KJN1 outputs black level 64. The in-driver AE samples a Bayer-balanced 64x32 grid every
  frame and adjusts exposure (`0x0202`, 8..`0x0c00`) and gain (`0x0204`, `0x20`..`0x0800` = 1..64x).
  A proportional loop targets ~middle grey (raw mean signal 164 above black) but a p99 highlight
  ceiling of 900/1023 always wins and keeps ~10% headroom in the raw data; every frame moves the
  exposure*gain product by at most 5% (0.07 EV), darkening lowers gain first (more full-well
  headroom) and brightening lengthens exposure first (less noise). `kern.unixnu_cam_log` carries
  `ae mean= p99= clip=/1000 exp= gain= [hl]` lines. `camexp=` / `camgain=` override the values and
  disable AE; `camtestpat=` selects the sensor test pattern (2 = colour bars).
- LiuqinCamera.app has a dark left/right layout (1024x768 preview, 256x768 sidebar): Chinese
  sliders for exposure compensation, contrast, saturation, white level and black level, a shutter
  with a separate red video dot, a blinking recording timer at the top of the preview, Reset and
  Save (floppy) icon buttons at the bottom right. Video is H.264 High Profile 1920x1080 at 20 Mbps
  saved as `.mov` in `~/Pictures`; stills are PNG. The floppy button writes the shared preset.
- The ISP post stage keeps highlight detail without hard channel clipping: black/white levels and
  contrast are combined into one 8-bit curve whose contrast > 1 arm has a rational shoulder
  (contrast slope at mid-grey, asymptote at 0/255), and saturation is followed by hue/luma-preserving
  gamut compression so saturated highlights lose chroma instead of clipping. The AWB digital gain
  caps p98 at 0.82 full instead of 1.18, and the tone LUT has 1.5x linear headroom for AWB gains.
- The camera driver lines can be read on the running system without rebooting with
  `sysctl -n kern.unixnu_cam_log` (last 32 KiB of lines containing `liuqin camera`).
- `drivers/QcomCamera/LiuqinTuningStore.h` implements the shared look preset: built-in defaults
  from `Sm8475CameraABI.h`, optionally overridden by `/Users/Shared/LiuqinCamera/tuning.conf`
  (written by the LiuqinCamera floppy button, read at client/extension stream start).

Not yet covered: lens shading correction, a measured colour matrix and autofocus. In dim scenes
the AE can still reach its maximum exposure and gain; a lower-noise AE curve/longer integration
would need a lower frame rate or VTS change.
