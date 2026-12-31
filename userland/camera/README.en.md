<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
[中文](README.md)

# Liuqin Camera clients

LiuqinCamera.app offers live preview, tap-to-focus, still capture, video recording and white-balance/exposure/colour controls. The `liuqin-camera` CLI supports `--probe`, `--rear PNG`, `--frames N` and `--lens 0..1023`. The rear S5KJN1 (4080×3060 RAW10 GRBG) has a GT9764 autofocus actuator and requires boot argument `cam=1`.

The left side is a 4:3 preview; the right sidebar holds white-balance/tint, exposure, contrast, saturation, white/black levels, mirror, shutter and record controls, and the window supports fullscreen. Settings can be saved to `/Users/Shared/LiuqinCamera/tuning.conf` for the app, CLI and CoreMediaIO extension; video is 1920×1080 H.264 saved in `~/Pictures`.

```sh
python3 userland/camera/build.py OUTPUT
```

The script cross-compiles arm64e with `xcrun` and ad-hoc signs `OUTPUT/Applications/LiuqinCamera.app` and `OUTPUT/bin/liuqin-camera`; `scripts/build-wifi-userspace.py` stages them in the Data addon and TrustCache.
