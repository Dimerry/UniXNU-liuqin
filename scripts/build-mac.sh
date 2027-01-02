#!/bin/bash
# Build macOS for the Xiaomi Pad 6 Pro on a Mac, one step at a time. docs/BUILD.md says what each step is for.
#
#   scripts/build-mac.sh tools                 the build tools, into tools/ (about 2 GB)
#   scripts/build-mac.sh sources               UniXNU and uefi-sheng at the revisions this port is made for
#   scripts/build-mac.sh images                macOS from Apple's server (about 14 GB to fetch), decrypted
#   scripts/build-mac.sh account [custom]      the tablet's account: admin with the password admin, or, with custom, one it asks you for;
#                                              needs this Mac's password too, so run it yourself in Terminal
#   scripts/build-mac.sh driver                TurnipMetal, the graphics driver for the Adreno 730
#   scripts/build-mac.sh boot NAME [ARG...]    first-start/boot-NAME.img; each ARG is a kernel argument, such as data-reset=1
#   scripts/build-mac.sh system                first-start/userdata-root.simg, the system for the userdata partition
#   scripts/build-mac.sh pack VERSION          pack/VERSION, what scripts/build-installer.py puts into installer.img; after the step system;
#                                              the first time it asks for this Mac's password
#
# The default build is the 8 GB + 128 GB Tianma tablet. LIUQIN_RAM_GB=12 in front of a step builds the 12 GB + 256 GB CSOT reference;
# LIUQIN_RAM_GB=16 builds the 16 GB tablet (pack only; boot and system would take 256 GB storage for it). pack then adds another
# memory variant to the pack/VERSION that already exists, so one installer.img has all builds and the tablet takes its own.
# Everything goes into the folder that holds this checkout. Nothing here touches the tablet, and nothing outside that folder is
# written, except disk images in the system's temporary folder. What it makes holds Apple's files and your account: keep it to yourself.
set -euo pipefail
DEVICE=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
PROJ=$(dirname "$DEVICE"); T="$PROJ/tools"
CORE_REV=733ec93c4b6e41e9b08eef71c7062a9f4758418f UEFI_REV=f8cd5789f33614fabee0901fbb512b050efbaa58
SEED="$PROJ/seed-backup/data-account.dbr" CHIP="$PROJ/seed-backup/chip-id" OUT="$PROJ/first-start"
IPSW=https://updates.cdn-apple.com/2026FallSeed/53df7654-4865-4259-8dae-30177b76f104/UniversalMac_27.3_26C5035r_Restore.ipsw
WORK="$PROJ/UniXNU/out/liuqin/macos-27.3-26C5035r/liuqin_macos"

export DEVELOPER_DIR="${DEVELOPER_DIR:-$(xcode-select -p 2> /dev/null || true)}"
export RUSTUP_HOME="$T/rustup" CARGO_HOME="$T/cargo" UNIXNU_UEFI="$PROJ/uefi-sheng" CLANG_BIN="$T/uefi-toolchain/"
export PATH="$T/bin:$T/env/bin:$T/cargo/bin:$T/mtools/bin:$T/platform-tools:/usr/bin:/bin:/usr/sbin:/sbin"
export PYTHONDONTWRITEBYTECODE=1 PIP_CACHE_DIR="$T/pip-cache" PIP_DISABLE_PIP_VERSION_CHECK=1 XDG_CACHE_HOME="$T/cache"
export UNIXNU_KERNELCACHE="$PROJ/UniXNU/out/ipsw/26C5035r/kernelcache.decompressed"
export UNIXNU_ROOT="$PROJ/UniXNU"

die() { echo "error: $*" >&2; exit 1; }

ram_gb() {
  case "${LIUQIN_RAM_GB:-8}" in
    12|12gb|12GB) echo 12 ;;
    8|8gb|8GB) echo 8 ;;
    16|16gb|16GB) echo 16 ;;
    *) die "unsupported LIUQIN_RAM_GB '${LIUQIN_RAM_GB:-}': expected 8, 12 or 16" ;;
  esac
}

variant_device() {
  local ram; ram=$(ram_gb)
  if [ "$ram" != 12 ]; then
    "$T/env/bin/python3" "$DEVICE/scripts/liuqin_variant.py" --ram "$ram" --prepare "$DEVICE/build/liuqin-device-${ram}gb"
  else
    echo "$DEVICE"
  fi
}

tools() {
  [ "$(uname -m)" = arm64 ] || die "a Mac with Apple silicon is needed"
  [ -d "$DEVELOPER_DIR/Platforms/iPhoneOS.platform" ] || die "Xcode itself is needed, not only the command line tools; set DEVELOPER_DIR if it is not selected"
  local D="$T/downloads" jobs=() failed=0 v n name
  mkdir -p "$T/bin" "$D"; cd "$D"
  export MAMBA_ROOT_PREFIX="$T/mamba" CONDA_PKGS_DIRS="$T/mamba/pkgs"
  ( if [ ! -x "$T/bin/micromamba" ]; then
      curl -fsSL --retry 3 https://micro.mamba.pm/api/micromamba/osx-arm64/latest -o mm.tar.bz2
      tar -xjf mm.tar.bz2 -C "$T" bin/micromamba
    fi
    create() { "$T/bin/micromamba" create -y -q --no-rc --no-env -p "$1" -c conda-forge --override-channels "${@:2}"; }
    [ -x "$T/env/bin/python3" ] || create "$T/env" "openssl=3.5" llvm-tools llvmdev lld dtc nasm glslang shaderc spirv-tools unifdef zstd cmake \
      ninja pkgconf bison m4 "python=3.13"
    [ -x "$T/uefi-llvm/bin/clang-23" ] || create "$T/uefi-llvm" "clang-23=23.1.7" "lld=23.1.7" "llvm-tools=23.1.7"
    mkdir -p "$T/uefi-toolchain"; ln -sf "$T/uefi-llvm/bin/clang-23" "$T/uefi-toolchain/clang"
    for n in llvm-lib llvm-rc llvm-nm llvm-objcopy lld-link; do ln -sf "$T/uefi-llvm/bin/$n" "$T/uefi-toolchain/$n"; done ) & jobs+=($!)
  ( if [ ! -x "$T/cargo/bin/rustup" ]; then
      v=https://static.rust-lang.org/rustup/dist/aarch64-apple-darwin/rustup-init
      curl -fsSL --retry 3 $v -o rustup-init; curl -fsSL $v.sha256 -o rustup-init.sha256
      [ "$(shasum -a 256 rustup-init | cut -d' ' -f1)" = "$(cut -d' ' -f1 rustup-init.sha256)" ]
      chmod +x rustup-init; ./rustup-init -y --no-modify-path --profile minimal --default-toolchain none
    fi
    "$T/cargo/bin/rustup" toolchain install 1.98.0 --profile minimal --component rust-src --no-self-update ) & jobs+=($!)
  ( if [ ! -x "$T/mtools/bin/mcopy" ]; then
      curl -fsSL --retry 3 https://ftp.gnu.org/gnu/mtools/mtools-4.0.49.tar.gz -o mtools.tar.gz; tar -xzf mtools.tar.gz; cd mtools-4.0.49
      ./configure --prefix="$T/mtools" --disable-floppyd > configure.log 2>&1; make -j4 > make.log 2>&1; make install > install.log 2>&1
    fi ) & jobs+=($!)
  ( if [ ! -x "$T/bin/ipsw" ]; then
      v=$(curl -fsSLI -o /dev/null -w '%{url_effective}' https://github.com/blacktop/ipsw/releases/latest | sed 's#.*/v##')
      name="ipsw_${v}_macOS_arm64.tar.gz"
      curl -fsSL --retry 3 "https://github.com/blacktop/ipsw/releases/download/v$v/$name" -o "$name"
      curl -fsSL "https://github.com/blacktop/ipsw/releases/download/v$v/checksums.txt" -o ipsw-checksums.txt
      grep " $name\$" ipsw-checksums.txt | shasum -a 256 -c -
      tar -xzf "$name" -C "$T/bin" ipsw
    fi ) & jobs+=($!)
  ( if [ ! -x "$T/platform-tools/fastboot" ]; then
      curl -fsSL --retry 3 https://dl.google.com/android/repository/platform-tools-latest-darwin.zip -o platform-tools.zip
      unzip -q platform-tools.zip -d "$T"
    fi ) & jobs+=($!)
  for v in "${jobs[@]}"; do wait "$v" || failed=1; done
  # Some recipes ask Homebrew where LLVM is; it is in tools/env.
  printf '#!/bin/sh\n[ "$1" = --prefix ] && exec echo "%s"\necho "brew stand-in: unsupported: $*" >&2; exit 1\n' "$T/env" > "$T/bin/brew"
  chmod +x "$T/bin/brew"
  for n in python3 cmake ninja llvm-objcopy dtc nasm glslangValidator bison mcopy ipsw rustup unifdef openssl fastboot; do
    case "$(command -v "$n")" in "$T"/*) ;; *) echo "missing: $n" >&2; failed=1 ;; esac
  done
  for n in clang llvm-lib llvm-rc llvm-nm llvm-objcopy lld-link; do
    [ -x "$T/uefi-toolchain/$n" ] || { echo "missing: uefi-toolchain/$n" >&2; failed=1; }
  done
  [ $failed = 0 ] || die "not every tool was installed; run this step again"
}

checkout() {   # directory, address, revision
  [ -d "$1/.git" ] || git init -q "$1"
  git -C "$1" remote get-url origin > /dev/null 2>&1 || git -C "$1" remote add origin "$2"
  [ "$(git -C "$1" rev-parse -q --verify HEAD || true)" = "$3" ] || { git -C "$1" fetch -q --depth 1 origin "$3" && git -C "$1" checkout -q FETCH_HEAD; }
}

sources() {
  cd "$PROJ"
  ( checkout uefi-sheng https://github.com/UniXNU/uefi-sheng "$UEFI_REV"
    cd uefi-sheng; git submodule update --init --depth 1 -- Common/Mu Common/Mu_OEM_Sample Mu_Basecore Silicium-ACPI \
      Silicon/Silicium/OpensslPkg/Library/OpensslLib/openssl ) & local uefi=$!
  checkout UniXNU https://github.com/UniXNU/UniXNU "$CORE_REV"; cd UniXNU
  git submodule update --init --recursive --depth 1 --jobs 4
  local p
  for p in "$DEVICE"/patches/unixnu/*.patch; do
    if git apply --check "$p" 2> /dev/null; then git apply "$p"
    else git apply --reverse --check "$p" 2> /dev/null || die "does not apply: $p"; fi
  done
  ./unixnu defconfig liuqin_macos_defconfig -D "$DEVICE" --os macos-27
  ./unixnu fetch -D "$DEVICE" --os macos-27
  wait $uefi
}

images() {
  cd "$PROJ/UniXNU"; ./unixnu ipsw fetch -D "$DEVICE" --os macos-27
  UNIXNU_IPSW_JOBS=8 python3 - "$PROJ/UniXNU" "$DEVICE" <<'PY'
import sys
root, device = sys.argv[1:]
sys.path.insert(0, root + '/scripts')
from unixnu.cli import parser
from unixnu.config import Context
from unixnu.ipsw import Ipsw
context = Context(parser().parse_args(['ipsw', 'fetch', '-D', device, '--os', 'macos-27']))
source = Ipsw(context)
for window in context.board['userdata']['windows']:
    print('ready:', window['name'], source.disk_image(window['component']), flush=True)
PY
}

volume_uuid() {
  local uuid; uuid=$(sed -n 's/^CONFIG_XNU_OWNER_DATA_VOLUME_UUID="\([0-9A-F-]*\)"$/\1/p' "$DEVICE/configs/liuqin_macos_defconfig")
  [ ${#uuid} = 36 ] || die "no Data volume UUID in the configuration"
  echo "$uuid"
}

account() {
  [ ! -e "$SEED" ] || { echo "the account exists already and is kept: $SEED"; return; }
  local image="$PROJ/UniXNU/out/ipsw/26C5035r/141-22233-021.dmg" uuid
  [ -f "$image" ] || die "run the step images first"
  uuid=$(volume_uuid)
  mkdir -p "$PROJ/seed-backup"; chmod 700 "$PROJ/seed-backup"
  local who=(--user admin:admin)
  if [ "${1:-}" = custom ]; then
    who=(--interactive-user)
    cat <<'TEXT'

会依次问你（输入密码时屏幕上不显示）：

  Password                      这台 Mac 的管理员密码，用来保留系统文件的属主
  Short account name [admin]    平板的登录名，小写字母开头
  Display name [Admin]          平板上显示的名字
  New administrator password    平板的新密码，再输一遍确认

平板开机会自动登录，密码只做了简单混淆，存在启动镜像里。请用一个没在别处用过的密码，也不要把启动镜像给别人。

TEXT
  else
    echo "平板的账户和密码都是 admin，装好以后请改掉（docs/INSTALL.md“账户和密码”）。下面要输的是这台 Mac 的管理员密码。"
  fi
  local gib
  gib=$("$T/env/bin/python3" "$DEVICE/scripts/liuqin_variant.py" --ram "$(ram_gb)" --data-gib)
  sudo /usr/bin/env PYTHONDONTWRITEBYTECODE=1 "$T/env/bin/python3" "$PROJ/UniXNU/scripts/make-macos-data-seed.py" "$image" "$SEED" \
    --gib "$gib" --volume-uuid "$uuid" --skip-setup "${who[@]}" --auto-login
  chmod 600 "$SEED"; echo "account ready: $SEED"
}

build_jobs() {
  if [ -n "${LIUQIN_JOBS:-}" ]; then echo "$LIUQIN_JOBS"; return; fi
  local mem; mem=$(sysctl -n hw.memsize 2>/dev/null || echo 0)
  if [ "$mem" -gt 0 ] && [ "$mem" -le 15032385536 ]; then echo 4; else echo 8; fi
}

driver() {
  local W="$PROJ/turnip-metal" J; J=$(build_jobs); mkdir -p "$W"
  [ -d "$W/venv" ] || { python3 -m venv "$W/venv" && "$W/venv/bin/pip" -q install meson mako pyyaml packaging ply; }
  PATH="$W/venv/bin:$PATH" python3 "$DEVICE/scripts/build-turnip-metal.py" "$W/work" --jobs "$J"
}

package() {   # data seed, device number, kernel arguments
  local seed=$1 number=$2 arg args=(--kernel-arg exec-log=1 --kernel-arg build-tag=a) before after
  shift 2
  if [ -d "$PROJ/turnip-metal/work/TurnipMetal.bundle" ]; then
    export LIUQIN_TURNIP_METAL="$PROJ/turnip-metal/work/TurnipMetal.bundle"; args+=(--kernel-arg gpu-turnip=1)
  fi
  for arg in "$@"; do args+=(--kernel-arg "$arg"); done
  bash "$DEVICE/scripts/build-status-app.sh" "$PROJ/status-app" > "$PROJ/status-app.log" 2>&1 || { tail -20 "$PROJ/status-app.log" >&2; die "MiPadTools did not build"; }
  export LIUQIN_STATUS_APP="$PROJ/status-app/build/MiPadTools.app"
  UNIXNU_DEVICE="$DEVICE" python3 "$DEVICE/scripts/prepare-uefi-overlay.py" > /dev/null
  # A build that stopped in the firmware leaves uefi-sheng's patches in this generated checkout, and the next one refuses them.
  for arg in "$PROJ"/UniXNU/out/feeds/mu_basecore-*; do [ ! -e "$arg/.git" ] || git -C "$arg" checkout -q -- .; done
  before=$(shasum -a 256 "$WORK/boot/boot.img" 2> /dev/null | cut -c1-64 || true)
  local J; J=$(build_jobs)
  export UNIXNU_IPSW_JOBS=8 JOBS="$J" UNIXNU_DATA_RAMDISK="$seed" UNIXNU_UNIQUE_CHIP_ID="$number" LIUQIN_RAM_GB="$(ram_gb)"
  cd "$DEVICE"; nice -n 10 bash scripts/package.sh --ram "${LIUQIN_RAM_GB}gb" --os macos --page-size 16k --gpu-backend m2v --uefi "$PROJ/uefi-sheng" --data-ramdisk "$seed" "${args[@]}"
  after=$(shasum -a 256 "$WORK/boot/boot.img" | cut -c1-64)
  [ "$before" != "$after" ] || die "boot.img did not change"
}

boot() {
  local name=${1:?a name for the image}
  shift; [[ $name =~ ^[A-Za-z0-9._-]+$ ]] || die "letters, digits, dot, dash and underscore only: $name"
  [ -f "$SEED" ] || die "run the step account first"
  [ ! -e "$OUT/boot-$name.img" ] || die "first-start/boot-$name.img exists already; take another name"
  umask 077; [ -s "$CHIP" ] || openssl rand -hex 6 > "$CHIP"   # the tablet's own number, made once and then kept
  package "$SEED" "$(tr -d '\n' < "$CHIP")" usb=4 "$@"
  mkdir -p "$OUT"; chmod 700 "$OUT"; cp "$WORK/boot/boot.img" "$OUT/boot-$name.img"
  echo "ready: $OUT/boot-$name.img"; echo "sha256: $(shasum -a 256 "$OUT/boot-$name.img" | cut -c1-64)"
}

pack() {   # with an account of nobody's (admin, admin) and a placeholder for the device number, which the installer replaces
  local version=${1:?a version, such as 0.1.0} P="$PROJ/pack" image="$PROJ/UniXNU/out/ipsw/26C5035r/141-22233-021.dmg"
  [[ $version =~ ^[0-9]+\.[0-9]+\.[0-9]+$ ]] || die "three numbers with dots between them: $version"
  local existing=0 primary
  if [ -f "$P/$version/pack.json" ]; then
    existing=1
    primary=$(python3 -c 'import json, sys; print(json.load(open(sys.argv[1]))["memory"])' "$P/$version/pack.json")
    [ "$(ram_gb)" != "$primary" ] || die "pack/$version exists already; take another version"
    [ ! -e "$P/$version/memory-$(ram_gb)" ] || die "pack/$version has a build for $(ram_gb) GB already"
  else
    [ "$(ram_gb)" = 8 ] || die "make pack $version for 8 GB first; the build for $(ram_gb) GB is added to it"
  fi
  [ -f "$image" ] || die "run the step images first"
  [ -f "$WORK/userdata/userdata-root.json" ] || die "run the step system first"
  mkdir -p "$P"
  local gib
  gib=$("$T/env/bin/python3" "$DEVICE/scripts/liuqin_variant.py" --ram "$(ram_gb)" --data-gib)
  [ -f "$P/seed/sizes.json" ] || [ -f "$P/blank.dbr" ] || sudo /usr/bin/env PYTHONDONTWRITEBYTECODE=1 "$T/env/bin/python3" "$PROJ/UniXNU/scripts/make-macos-data-seed.py" "$image" "$P/blank.dbr" \
    --gib "$gib" --volume-uuid "$(volume_uuid)" --skip-setup
  [ -f "$P/seed/sizes.json" ] || python3 "$DEVICE/scripts/make-installer-seed.py" "$PROJ/UniXNU" "$image" "$P/blank.dbr" "$P/seed" --from 24 --to 480
  export LIUQIN_VERSION="$version"
  package "$P/seed/seed.dbr" 0000000000000002
  rm -rf "$P/base"; mkdir "$P/base"; cp "$WORK/boot/boot.img" "$WORK/boot/boot.json" "$WORK/payload/payload.img" "$WORK/payload/payload.json" "$P/base/"
  if [ "$existing" = 0 ]; then
    LIUQIN_RAM_GB="$(ram_gb)" python3 "$DEVICE/scripts/make-installer-pack.py" "$WORK" --base "$P/base" --seed "$P/seed" --kernelcache "$UNIXNU_KERNELCACHE" --ipsw "$IPSW" --version "$version" "$P/$version"
    echo "ready: $P/$version"
  else
    LIUQIN_RAM_GB="$(ram_gb)" python3 "$DEVICE/scripts/make-installer-pack.py" --add-to "$P/$version" --base "$P/base" --seed "$P/seed" --kernelcache "$UNIXNU_KERNELCACHE"
    echo "ready: $P/$version, now also for $(ram_gb) GB"
  fi
}

system() {
  export LIUQIN_RAM_GB="$(ram_gb)"
  export UNIXNU_DEVICE="$(variant_device)"; umask 077
  cd "$DEVICE"
  python3 scripts/prepare-macos-install.py --page-size 16k
  python3 scripts/build-userdata-macos.py --page-size 16k
  mkdir -p "$OUT"; chmod 700 "$OUT"
  python3 "$PROJ/UniXNU/scripts/make-android-sparse.py" "$WORK/userdata/userdata-root.img" "$OUT/userdata-root.simg"
  echo "ready: $OUT/userdata-root.simg"
}

case "${1:-}" in
  account) [ $# = 1 ] || [ "$*" = 'account custom' ] || die "account, or account custom"; account "${2:-}"; echo "STEP account DONE" ;;
  tools|sources|images|driver|system) [ $# = 1 ] || die "$1 takes nothing else"; "$1"; echo "STEP $1 DONE" ;;
  boot) shift; boot "$@"; echo "STEP boot DONE" ;;
  pack) [ $# = 2 ] || die "pack takes a version"; pack "$2"; echo "STEP pack DONE" ;;
  *) sed -n '2,19s/^# \{0,1\}//p' "${BASH_SOURCE[0]}"; exit 2 ;;
esac
