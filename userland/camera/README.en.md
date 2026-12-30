<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
[中文](README.md)

# Liuqin Camera clients

The AppKit window offers live frame preview and PNG capture into `~/Pictures`. The CLI supports `--probe`, `--rear PNG` and `--frames N`; `--frames` saves the last of N frames. Only the rear S5KJN1 is enabled (4080×3060 RAW10, GRBG); there is no lens motor or autofocus.

The clients require Sm8475CameraUserClient ABI 2. Preview follows camera frame delivery without a UI timer duplicating frames; the software ISP unpacks the full 12.5 MP RAW frame and downsamples it to a 1280×960 preview, so the preview rate follows CPU processing rather than the sensor rate.

`--probe` starts the rear camera and receives one frame. It powers the sensor and is not a read-only register survey. The kernel driver publishes the `Sm8475Camera` service only with boot argument `cam=1`.

```sh
python3 userland/camera/build.py OUTPUT
```

The script cross-compiles arm64e with `xcrun`, produces `OUTPUT/Applications/LiuqinCamera.app` and `OUTPUT/bin/liuqin-camera`, and signs them ad hoc with the `org.unixnu.camera.client` entitlement. Standard `desktop` / `bundle` builds invoke it from `scripts/build-wifi-userspace.py`, stage both in the Data addon and merge their CodeDirectory hashes into the boot TrustCache automatically. No developer certificate is required.
The app uses a dark split layout: a 1024×768 live preview (4:3) on the left and a 256×768 parameter sidebar (4:1) on the right. Sliders run top to bottom for exposure compensation, contrast, saturation, white level and black level, with Chinese labels on the left, slider in the middle and numeric value on the right; changes apply live. Built-in defaults are saturation 2.17, exposure 0.00 EV, contrast 1.16, black 0, white 255 (`Sm8475CameraABI.h`).

A round shutter (solid center with a thin outer ring) sits at the bottom center of the sidebar; the small red dot at its upper-right starts/stops video: H.264 High Profile, 1920×1080, 20 Mbps, 16:9 center crop, saved as `.mov` in `~/Pictures`. While recording a timer with a blinking red dot appears centered at the top of the preview. The shutter saves PNG stills to `~/Pictures`. The floppy button at the bottom right shows its explanation on hover/click and writes the current preset to `/Users/Shared/LiuqinCamera/tuning.conf` as the camera default for every app (the CLI and CoreMediaIO extension read the same file at stream start, `LiuqinTuningStore.h`); the Reset button to its left restores built-in defaults. If another app holds the camera the preview shows a waiting message and retries automatically. Contrast uses a soft shoulder and saturation uses hue/luma-preserving gamut compression, so bright saturated areas keep detail instead of clipping. The app icon is `Resources/AppIcon.icns` + `Resources/Assets.car` (`CFBundleIconFile`/`CFBundleIconName`).
