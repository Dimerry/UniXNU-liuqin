#!/usr/bin/env bash
# UniXNU-liuqin packaging entrypoint for the Xiaomi Pad 6 Pro (liuqin, SM8475).
# Builds boot.img, payload.img, kernel.macho and package.manifest.json through
# the UniXNU "unixnu release" pipeline, after preparing the macOS Data seed and
# signed root policy windows.
set -euo pipefail

usage() {
  cat <<'EOF'
Usage: scripts/package.sh [OPTIONS] [-- EXTRA_UNIXNU_ARGS...]

Options:
  --os <macos|macos-27|macos-27.3-26C5035r>
                          Target OS profile (default: macos-27).
  --unixnu <path>         Path to UniXNU checkout (overrides UNIXNU_ROOT and board.toml).
  --page-size <16k|4k>    CPU page size (default: 16k = 16 KiB CPU + 4 KiB GPU hybrid).
  --gpu-backend <m2v|native>
                          Metal GPU backend (default/qualified for liuqin: m2v metal2vulkan/Turnip).
  --ram <12gb|8gb|16gb>   Hardware variant: default 12 GB + 256 GB CSOT; 8gb selects the 8 GB + 128 GB Tianma map, 16gb the 16 GB map (or LIUQIN_RAM_GB).
  --uefi <path>           Path to uefi-sheng checkout (forwarded to unixnu).
  --init-data             Create a new installation Data seed if none exists (forwarded).
  --dry-run               Print resolved paths, defconfig and command without building.
  -h, --help              Show this help text and exit.

Other options (such as --no-deps, --check, --unique-chip-id, --data-ramdisk)
are forwarded directly to "unixnu release".
EOF
}

DEVICE=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
OS_RAW=""
UNIXNU_ARG="${UNIXNU_ROOT:-}"
PAGE_SIZE_RAW=""
GPU_BACKEND="${UNIXNU_GPU_BACKEND:-m2v}"
RAM_RAW="${LIUQIN_RAM_GB:-12}"
UEFI_ARG="${UNIXNU_UEFI:-}"
INIT_DATA=0
DRY_RUN=0
NO_DEPS=0
EXTRA_ARGS=()

while [ $# -gt 0 ]; do
  case "$1" in
    -h|--help)
      usage; exit 0 ;;
    --os)
      [ $# -ge 2 ] || { echo "error: --os requires a value" >&2; exit 2; }
      OS_RAW="$2"; shift 2 ;;
    --os=*)
      OS_RAW="${1#*=}"; shift ;;
    --unixnu)
      [ $# -ge 2 ] || { echo "error: --unixnu requires a path" >&2; exit 2; }
      UNIXNU_ARG="$2"; shift 2 ;;
    --unixnu=*)
      UNIXNU_ARG="${1#*=}"; shift ;;
    --page-size)
      [ $# -ge 2 ] || { echo "error: --page-size requires 16k or 4k" >&2; exit 2; }
      PAGE_SIZE_RAW="$2"; shift 2 ;;
    --page-size=*)
      PAGE_SIZE_RAW="${1#*=}"; shift ;;
    --gpu-backend)
      [ $# -ge 2 ] || { echo "error: --gpu-backend requires m2v or native" >&2; exit 2; }
      GPU_BACKEND="$2"; shift 2 ;;
    --gpu-backend=*)
      GPU_BACKEND="${1#*=}"; shift ;;
    --ram)
      [ $# -ge 2 ] || { echo "error: --ram requires 12gb, 8gb or 16gb" >&2; exit 2; }
      RAM_RAW="$2"; shift 2 ;;
    --ram=*)
      RAM_RAW="${1#*=}"; shift ;;
    --uefi)
      [ $# -ge 2 ] || { echo "error: --uefi requires a path" >&2; exit 2; }
      UEFI_ARG="$2"; shift 2 ;;
    --uefi=*)
      UEFI_ARG="${1#*=}"; shift ;;
    --init-data)
      INIT_DATA=1; shift ;;
    --dry-run)
      DRY_RUN=1; shift ;;
    --no-deps)
      NO_DEPS=1; EXTRA_ARGS+=("$1"); shift ;;
    --)
      shift; EXTRA_ARGS+=("$@"); break ;;
    *)
      EXTRA_ARGS+=("$1"); shift ;;
  esac
done

case "${OS_RAW:-macos}" in
  macos|macos-27|macos-27.3-26C5035r)
    OS_ARG="macos-27"
    OS_PROFILE="macos-27.3-26C5035r"
    ;;
  *)
    echo "error: liuqin currently packages only macOS 27.3 (got --os '$OS_RAW')" >&2
    exit 2
    ;;
esac

case "${PAGE_SIZE_RAW:-16k}" in
  16k|16K|16384)
    PAGE_SIZE_LABEL="16k"; PAGE_SIZE_BYTES="16384" ;;
  4k|4K|4096)
    PAGE_SIZE_LABEL="4k"; PAGE_SIZE_BYTES="4096" ;;
  *)
    echo "error: unsupported --page-size '${PAGE_SIZE_RAW}' (expected 16k or 4k)" >&2
    exit 2 ;;
esac

case "$GPU_BACKEND" in
  m2v|native) ;;
  *)
    echo "error: unsupported --gpu-backend '$GPU_BACKEND' (expected m2v or native)" >&2
    exit 2 ;;
esac

case "$RAM_RAW" in
  12|12gb|12GB) RAM_LABEL="12gb" ;;
  8|8gb|8GB) RAM_LABEL="8gb" ;;
  16|16gb|16GB) RAM_LABEL="16gb" ;;
  *)
    echo "error: unsupported --ram '$RAM_RAW' (expected 12gb, 8gb or 16gb)" >&2
    exit 2 ;;
esac

DEFCONFIG_OVERRIDE=""
if [ "$PAGE_SIZE_LABEL" = "4k" ]; then
  DEFCONFIG_OVERRIDE="liuqin_macos_4k_defconfig"
fi

if [ -n "$UNIXNU_ARG" ]; then
  UNIXNU="$UNIXNU_ARG"
else
  UNIXNU=$(python3 - "$DEVICE/board.toml" <<'PY'
import sys, tomllib
package = tomllib.load(open(sys.argv[1], 'rb')).get('package', {})
if 'unixnu' not in package:
    sys.exit('board.toml needs [package] unixnu = "<path of the UniXNU checkout, relative to this repository>"')
print(package['unixnu'])
PY
  )
fi
case "$UNIXNU" in
  /*) ROOT="$UNIXNU" ;;
  *) ROOT=$(cd "$DEVICE/$UNIXNU" && pwd) ;;
esac
[ -f "$ROOT/unixnu" ] || { echo "error: UniXNU entrypoint not found at $ROOT/unixnu" >&2; exit 1; }

export UNIXNU_PAGE_SIZE="$PAGE_SIZE_BYTES"
export UNIXNU_GPU_BACKEND="$GPU_BACKEND"
export UNIXNU_UNIQUE_CHIP_ID="${UNIXNU_UNIQUE_CHIP_ID:-00000001}"
export LIUQIN_RAM_GB="${RAM_LABEL%gb}"
export UNIXNU_ROOT="$ROOT"
BUILD_DEVICE="$DEVICE"
if [ "$LIUQIN_RAM_GB" != 12 ]; then
  BUILD_DEVICE=$(python3 "$DEVICE/scripts/liuqin_variant.py" --ram "$LIUQIN_RAM_GB" --prepare "$DEVICE/build/liuqin-device-$RAM_LABEL")
fi
export UNIXNU_DEVICE="$BUILD_DEVICE"
# Apple's original kernel cache for the prelink step: the copy that the release step extracts from the IPSW.
export UNIXNU_KERNELCACHE="${UNIXNU_KERNELCACHE:-$ROOT/out/ipsw/${OS_PROFILE##*-}/kernelcache.decompressed}"

# Device-side core patches (initrd FAT scan, fileset-reference stubs, Adreno740
# board dependency, OpenSSL discovery). Apply idempotently before any build step.
if [ "$DRY_RUN" = 0 ]; then
  for patch in "$DEVICE"/patches/unixnu/*.patch; do
    [ -f "$patch" ] || continue
    if git -C "$ROOT" apply --check "$patch" >/dev/null 2>&1; then
      git -C "$ROOT" apply "$patch"
    elif ! git -C "$ROOT" apply --reverse --check "$patch" >/dev/null 2>&1; then
      echo "error: device patch does not apply cleanly: $patch" >&2
      exit 1
    fi
  done
  # Adreno 730 fixes for the Metal plugin, applied to the core's AdrenoMetal submodule.
  for patch in "$DEVICE"/patches/adrenometal/*.patch; do
    [ -f "$patch" ] || continue
    if git -C "$ROOT/drivers/AdrenoMetal" apply --check "$patch" >/dev/null 2>&1; then
      git -C "$ROOT/drivers/AdrenoMetal" apply "$patch"
    elif ! git -C "$ROOT/drivers/AdrenoMetal" apply --reverse --check "$patch" >/dev/null 2>&1; then
      echo "error: AdrenoMetal patch does not apply cleanly: $patch" >&2
      exit 1
    fi
  done
  # Landscape picture on this portrait panel, applied to the core's GopFramebuffer submodule.
  for patch in "$DEVICE"/patches/gopframebuffer/*.patch; do
    [ -f "$patch" ] || continue
    if git -C "$ROOT/drivers/GopFramebuffer" apply --check "$patch" >/dev/null 2>&1; then
      git -C "$ROOT/drivers/GopFramebuffer" apply "$patch"
    elif ! git -C "$ROOT/drivers/GopFramebuffer" apply --reverse --check "$patch" >/dev/null 2>&1; then
      echo "error: GopFramebuffer patch does not apply cleanly: $patch" >&2
      exit 1
    fi
  done
  # The account's SecureToken, without which macOS refuses to change a password, applied to the core's key store submodule.
  for patch in "$DEVICE"/patches/applekeystorestate/*.patch; do
    [ -f "$patch" ] || continue
    if git -C "$ROOT/drivers/AppleKeyStoreState" apply --check "$patch" >/dev/null 2>&1; then
      git -C "$ROOT/drivers/AppleKeyStoreState" apply "$patch"
    elif ! git -C "$ROOT/drivers/AppleKeyStoreState" apply --reverse --check "$patch" >/dev/null 2>&1; then
      echo "error: AppleKeyStoreState patch does not apply cleanly: $patch" >&2
      exit 1
    fi
  done
  # Power parents for what is plugged into the USB port, UniXNU/ArmDTPlatform 3f19fa8 on the core's pin of that submodule.
  for patch in "$DEVICE"/patches/armdtplatform/*.patch; do
    [ -f "$patch" ] || continue
    if git -C "$ROOT/drivers/ArmDTPlatform" apply --check "$patch" >/dev/null 2>&1; then
      git -C "$ROOT/drivers/ArmDTPlatform" apply "$patch"
    elif ! git -C "$ROOT/drivers/ArmDTPlatform" apply --reverse --check "$patch" >/dev/null 2>&1; then
      echo "error: ArmDTPlatform patch does not apply cleanly: $patch" >&2
      exit 1
    fi
  done
  # The kernel's loader, a submodule as well.
  for patch in "$DEVICE"/patches/darwinboot/*.patch; do
    [ -f "$patch" ] || continue
    if git -C "$ROOT/drivers/DarwinBoot" apply --check "$patch" >/dev/null 2>&1; then
      git -C "$ROOT/drivers/DarwinBoot" apply "$patch"
    elif ! git -C "$ROOT/drivers/DarwinBoot" apply --reverse --check "$patch" >/dev/null 2>&1; then
      echo "error: DarwinBoot patch does not apply cleanly: $patch" >&2
      exit 1
    fi
  done
fi

RELEASE_ARGS=(release -D "$BUILD_DEVICE" --os "$OS_ARG" --gpu-backend "$GPU_BACKEND")
[ -n "$UEFI_ARG" ] && RELEASE_ARGS+=(--uefi "$UEFI_ARG")
[ "$INIT_DATA" = 1 ] && RELEASE_ARGS+=(--init-data)
[ ${#EXTRA_ARGS[@]} -gt 0 ] && RELEASE_ARGS+=("${EXTRA_ARGS[@]}")

if [ "$DRY_RUN" = 1 ]; then
  echo "device:        $BUILD_DEVICE"
  echo "source:        $DEVICE"
  echo "unixnu:        $ROOT"
  echo "os:            $OS_ARG ($OS_PROFILE)"
  echo "page_size:     $PAGE_SIZE_LABEL ($PAGE_SIZE_BYTES bytes)"
  echo "gpu_backend:   $GPU_BACKEND"
  echo "ram_target:    $RAM_LABEL"
  echo "defconfig:     ${DEFCONFIG_OVERRIDE:-<board.toml default>}"
  echo "command:       python3 $ROOT/unixnu ${RELEASE_ARGS[*]}"
  exit 0
fi

# Prepare the Data seed and signed root windows even when invoked directly.
if [ -f "$BUILD_DEVICE/scripts/prepare-macos-install.py" ]; then
  python3 "$BUILD_DEVICE/scripts/prepare-macos-install.py" --page-size "$PAGE_SIZE_LABEL"
fi

run_unixnu() {
  if [ -n "$DEFCONFIG_OVERRIDE" ]; then
    python3 - "$ROOT" "$BUILD_DEVICE" "$DEFCONFIG_OVERRIDE" "$@" <<'PY'
import sys
from pathlib import Path

root, device, defconfig, *argv = sys.argv[1:]
sys.path.insert(0, str(Path(root) / 'scripts'))
from unixnu import cli, config as cfg

board_path = (Path(device) / 'board.toml').resolve()
orig_load_toml = cfg.load_toml


def patched_load_toml(path):
    data = orig_load_toml(path)
    if Path(path).resolve() == board_path:
        pkg = data.setdefault('package', {}).setdefault('defconfig', {})
        for key in list(pkg):
            if defconfig.startswith('liuqin_macos') and key.startswith('macos-'):
                pkg[key] = defconfig
    return data


cfg.load_toml = patched_load_toml
cli.main(argv)
PY
  else
    python3 "$ROOT/unixnu" "$@"
  fi
}

run_unixnu "${RELEASE_ARGS[@]}"

CONFIG_DIR_NAME="${DEFCONFIG_OVERRIDE%_defconfig}"
[ -n "$CONFIG_DIR_NAME" ] || CONFIG_DIR_NAME="liuqin_macos"
WORK_DIR="$ROOT/out/liuqin/$OS_PROFILE/$CONFIG_DIR_NAME"
if [ -f "$WORK_DIR/boot/boot.img" ]; then
  cp -f "$WORK_DIR/boot/boot.img" "$WORK_DIR/boot/boot-${RAM_LABEL}.img"
fi