# AGENTS.md — UniXNU-liuqin

Device repository for Xiaomi Pad 6 Pro (`liuqin`, SM8475, 8 GB + 128 GB, Tianma panel, `touch-fw=1`), following official UniXNU Format 2 (`schema_version = 2`) and the official `UniXNU-sheng` main layout.

## Rules

- The repository is **build-tested only**. Hardware has not been tested; do not flash images to a device. Any future hardware run requires explicit approval and non-destructive `fastboot boot` first.
- Source-only repository: never commit or publish IPSW files, Apple images, build outputs (`*.img`, `*.fd`, `*.dbr`, `*.macho`, archives) or hardware dumps.
- Keep the README opening warning intact.
- Keep the SoC-wide SM8475 source local in `soc/sm8475` unless a public shared repository is explicitly adopted; do not assume the SM8550 sheng source applies to liuqin.
- Keep `gpu_backend = "m2v"` for liuqin (Adreno 730); official `NativeMetal` targets Adreno 740/750.
- Keep `LIUQIN_VENDOR_HW = 0` until matching stock UEFI DXE modules are verified.
- Default CPU page size is 16 KiB + 4 KiB GPU (`liuqin_macos_defconfig`); `liuqin_macos_4k_defconfig` is the 4 KiB fallback.
- Follow the Format 2 flow: `defconfig` → `fetch` → `status` → `build kernel` → `package` → `firmware` → `prepare-macos-install.py` → `build userdata` → `payload` → `bootimg`.
- Update `porting.toml` source findings when behavior/configuration changes. Run `python3 ../UniXNU/scripts/porting-record.py check --device .` or the porting-record workflow; only claim `device-verified` with actual hardware evidence.
- Use the toolchain Python 3.13 (`tomllib` is required) and do not rely on system Python 3.9.
