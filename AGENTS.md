# AGENTS.md — UniXNU-liuqin

Device repository for Xiaomi Pad 6 Pro (`liuqin`, SM8475). The default build is the 8 GB + 128 GB Tianma tablet (`touch-fw=1`); the 12 GB + 256 GB CSOT reference and 16 GB build remain available as variants. It follows official UniXNU Format 2 (`schema_version = 2`) and the official `UniXNU-sheng` main layout. `main` is the branch that is worked on.

## Rules

- It runs on one tablet; every start is in `reports/ram-starts.md`. Each hardware run needs the owner's explicit approval, a non-destructive `fastboot boot` first. Writing a partition, changing the slot and wiping data each need an approval of their own.
- Versions are `major.release.test`: the third number goes up with every image flashed for a test, a release takes the number of the image that passed, and after it the second goes up and the third starts at 0 (0.1.x, then 0.2.0). The first changes only when the owner says so. Test images are not uploaded; push and publish only when the owner asks (docs/BUILD.md, 版本号).
- Source-only repository: never commit or publish IPSW files, Apple images, build outputs (`*.img`, `*.fd`, `*.dbr`, `*.macho`, archives) or hardware dumps.
- Keep `README.md` and `docs/` in step with the code and with what the tablet has shown: say what was tried where, and take out what no longer holds.
- Keep the SoC-wide SM8475 source local in `soc/sm8475` unless a public shared repository is explicitly adopted; do not assume the SM8550 sheng source applies to liuqin.
- Keep `gpu_backend = "m2v"` for liuqin (Adreno 730): it is the fallback behind TurnipMetal (`userland/metal`, `gpu-turnip=1`, which `scripts/build-mac.sh` sets). Official `NativeMetal` targets Adreno 740/750.
- Keep `LIUQIN_VENDOR_HW = 0` until matching stock UEFI DXE modules are verified.
- Default CPU page size is 16 KiB + 4 KiB GPU (`liuqin_macos_defconfig`); `liuqin_macos_4k_defconfig` is the 4 KiB fallback.
- Follow the Format 2 flow: `defconfig` → `fetch` → `status` → `build kernel` → `package` → `firmware` → `prepare-macos-install.py` → `build userdata` → `payload` → `bootimg`. `scripts/build-mac.sh` runs all of it.
- Update `porting.toml` source findings when behavior/configuration changes. Run `python3 ../UniXNU/scripts/porting-record.py check --device .` or the porting-record workflow; only claim `device-verified` with actual hardware evidence.
- Use the toolchain Python 3.13 (`tomllib` is required) and do not rely on system Python 3.9.
