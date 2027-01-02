# liuqin firmware inputs

This directory holds the device-owned UEFI overlay for `UniXNU/uefi-sheng` and
the small input files referenced by the liuqin build.

## UEFI overlay

`Platforms/Xiaomi/liuqinPkg/` and `Resources/Configs/liuqin.toml` are copied
over the external `uefi-sheng` checkout by `scripts/prepare-uefi-overlay.py`.
The platform uses `LIUQIN_VENDOR_HW = 0` (pure Mu-Silicium with `SimpleFbDxe`
on the bootloader-provided framebuffer). `LIUQIN_VENDOR_HW = 1` is reserved for
a later stage with vendor DXE modules from a matching stock firmware image.

## Touch firmware

The Novatek NT36532 panel firmware inputs are tracked as device data:

- `novatek/novatek_nt36532_m81_fw_tm.bin` (Tianma panel, `touch-fw=1`)
- `novatek/novatek_nt36532_m81_fw_csot.bin` (CSOT panel, `touch-fw=0`, the default `board.toml`)

The kernel carries both blobs and selects one with `touch-fw=`. The start page
is built with the CSOT one (`StartStage/head.S`); both have one size, and the
installer puts the one of its tablet's panel into the start page and into the
kernel's arguments (`installer/tablet/bootimage.py`). The 8 GB build's
MemoryMapLib is `variants/8gb/MemoryMapLib.c`, the 16 GB build's
`variants/16gb/MemoryMapLib.c`.

`scripts/check-liuqin.py` validates their sizes and SHA-256 identities before
firmware packaging. They are device initialization data, not Apple software.

## Bluetooth firmware

`bluetooth/manifest.json` pins the QCA6490 firmware files (`hpbtfw21.tlv`,
`hpnv21.bin`, `hpnv21g.bin`) and their sizes and SHA-256 hashes from
`linux-firmware` commit `8ac1360fee2a2144c9ece5a629fc868562ac5985`.
The binaries are not stored in this repository: `scripts/stage-bluetooth-firmware.py`
validates and stages them into the payload's Data addon at package time.

## Sensor configuration

`firmware/sensors/` carries the liuqin SLPI sensor registry inputs extracted from
stock HyperOS (`proprietary/vendor/etc/sensors`: `sns_reg_config` and
`config/*.json`; source `LosSantosPro/proprietary_vendor_xiaomi_liuqin`, commit
`ce504c27fd3238af700876a3955e05deb6c3a581`, extracted from OS3.0.5.0.VMYCNXM).
`scripts/build-liuqin-gop-display-27.py` packs them into a ZSF1 archive with
`scripts/pack-liuqin-sensors.py` and embeds it in the kernel, so a fresh install
or update always has the seed even when no copy exists on the Data volume.
`LIUQIN_SENSORS_FS` still overrides the archive path. The DSP requests under
`/system/etc/sensors` or `/etc/sensors` are aliased to the vendor layout in
`package/SlpiStd.h`.

## Required external inputs

The build does not store an IPSW, Apple images, a Data seed, or build outputs.
The normal UniXNU Format 2 flow fetches the pinned macOS 27.3 IPSW into the
core checkout's cache and keeps every generated image local.