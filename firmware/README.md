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

- `novatek/novatek_nt36532_m81_fw_tm.bin` (Tianma panel, default `touch-fw=1`)
- `novatek/novatek_nt36532_m81_fw_csot.bin` (CSOT panel, `touch-fw=0`)

`scripts/check-liuqin.py` validates their sizes and SHA-256 identities before
firmware packaging. They are device initialization data, not Apple software.

## Bluetooth firmware

`bluetooth/manifest.json` pins the QCA6490 firmware files (`hpbtfw21.tlv`,
`hpnv21.bin`, `hpnv21g.bin`) and their sizes and SHA-256 hashes from
`linux-firmware` commit `8ac1360fee2a2144c9ece5a629fc868562ac5985`.
The binaries are not stored in this repository: `scripts/stage-bluetooth-firmware.py`
validates and stages them into the payload's Data addon at package time.

## Required external inputs

The build does not store an IPSW, Apple images, a Data seed, or build outputs.
The normal UniXNU Format 2 flow fetches the pinned macOS 27.3 IPSW into the
core checkout's cache and keeps every generated image local.