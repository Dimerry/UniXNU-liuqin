> 此源码仅经过构建测试，未经实机测试，请勿刷入设备。
> Build-tested only; not tested on real hardware. Do not flash.

# UniXNU-liuqin（Xiaomi Pad 6 Pro / SM8475）

面向小米平板 6 Pro（`liuqin` / `23046RP50C`，Qualcomm SM8475）的 **UniXNU Format 2 设备仓库**，已重新移植到官方 `UniXNU/UniXNU` 与 `UniXNU/uefi-sheng` main（本次本地构建基线：核心 `733ec93`、UEFI `f8cd578`；对照官方 `UniXNU-sheng` main `358df51`）。

仓库只保存源码、配置、补丁、清单与必要的设备初始化数据；不包含 IPSW、Apple 二进制、内核/启动镜像、userdata 镜像、Data seed 或任何构建输出。

目标配置为 **macOS 27.3（`26C5035r`，arm64e）**，面向 **8 GB RAM + 128 GB 存储** 的 `liuqin`，默认选择 Tianma 面板触控固件（`touch-fw=1`）。

## 当前验证状态

| 项目 | 状态 |
| --- | --- |
| 内核 / package / UEFI 固件 | 已在本地 macOS 27.3（arm64e）完成构建测试 |
| userdata / payload / boot.img | 已按本地流程构建测试（产物未提交） |
| 实机启动与硬件功能 | **未测试** |
| 刷机 / 安装 | **禁止；本仓库源码未经实机验证，请勿刷入** |

没有任何硬件结果来自真实设备。`porting.toml` 只记录当前源码实现状态与已知限制；`reports/` 中保留的是上游早期 iPadOS 27.0.1 / 12 GB + 512 GB 基准的历史记录，不代表当前 macOS 27.3 / 8 GB + 128 GB 配置已完成实机验证。

## 当前板级配置

主要配置位于 `board.toml`：

- 设备：`liuqin`，SoC `SM8475`，SoC 源 `soc/sm8475`（本地 vendored，官方无公开 `UniXNU-sm8475-common`），kit `sheng`
- OS profile：`macos-27.3-26C5035r`
- 默认配置：`configs/liuqin_macos_defconfig`（16 KiB CPU + 4 KiB GPU 混合页表，`CONFIG_XNU_CRYPTO_BOOTSTRAP="source"`，`CONFIG_XNU_NATIVE_CS_HASH_CACHE=n`）
- 可选回退：`configs/liuqin_macos_4k_defconfig`（纯 4 KiB CPU 页面）
- 硬件 SKU：8 GB + 128 GB；`userdata` 几何按该 SKU 固定：
  - `first_lba = 2758144`（`0x2A1600`）
  - `last_lba = 30491642`（`0x1D15CDA`）
  - `lba_bytes = 4096`
  - 分区容量 `113,596,411,904` 字节（105.79 GiB）
- 触控：默认 `touch-fw=1` 选择 Tianma 固件（`firmware/novatek/novatek_nt36532_m81_fw_tm.bin`）；同时保留 CSOT 固件 `novatek_nt36532_m81_fw_csot.bin`（`touch-fw=0`）
- 组件：`ArmDTPlatform`、`ArmCpu`、`XnuPrelink`、`DarwinBoot`、`ShengUfs`、`VerifiedRoot`、`RamBlock`、`GopFramebuffer`、`AppleKeyStoreState`、`SoftwareAES`、`Adreno740`、`AdrenoMetal`、`AirNir`、`QcaBluetooth`、`QcomDwc3`、`QcomGeniSpi`、`ShengHidInput`、`ShengNovatekTouch`
- GPU 后端：`gpu_backend = "m2v"`（official `NativeMetal` 只支持 Adreno 740/750；liuqin 为 Adreno 730，保留审核过的 metal2vulkan/Turnip 路径）
- payload：256 MiB `LIUQINESP` 卷；`root_policies` 指向 `build/sheng-source-storage/root-policies.bin`；Data seed 默认 `data_gib = 80`，使用打包 Data ramdisk 与持久化 Data（`data-persist=2`）
- Data 卷 UUID：`F7F986C9-5BA6-4248-B29F-D978C43D4D25`
- ADT：`Mac17,11` / `K114cAP`，`chip_id = "6050"`，`owned_memory_size = "0x100000000"`（为 8 GB 高内存区留出余量），`unique_chip_id = "required"`（构建时提供合成 8 位十六进制 ID）
- 内核参数共 950 字节（低于 1000 字节上限），默认包含 `native-source-storage=1`、`native-ufs-root=1`、`touch=4 touch-fw=1`、`dpu-scanout=0`、`fb-gpu=1`、`gpu-metal=1`、`gpu-dcvs=1`、`audio=5`、`wifi=0`、`bluetooth=1`、`data-persist=2`、`log=1`、`build-tag=lq-mac27`
- 显示路径：默认走 GPU 呈现（`dpu-scanout=0`）；上游 SM8550 DPU 9.0 直扫路径不适用于 liuqin，SM8475 DPU 8.1 自动探测补丁在源码变化后暂未重新移植。共享 `GopFramebuffer` 的未选可选显示/DPU/standby 钩子由构建脚本提供 hidden weak 默认空实现。

## 仓库结构

| 路径 | 内容 |
| --- | --- |
| `board.toml` | Format 2 板级配置、userdata 几何、组件、内核归档/补丁序列、UEFI overlay、payload/ADT 配置 |
| `feeds.toml`、`unixnu.lock`、`local.toml.example` | SoC 源声明、依赖锁文件与本地覆盖示例 |
| `configs/` | `liuqin_macos_defconfig`（默认 16KiB）、`liuqin_macos_4k_defconfig`（4KiB 回退） |
| `dts/`、`soc/sm8475/` | `liuqin.dts`；vendored SM8475 SoC 配置、`sm8475.dtsi` 及 XNU 补丁 |
| `drivers/` | 设备侧驱动源码：`ShengUfs`、`ShengNovatekTouch`、`ShengHidInput`、`QcomDwc3`、`QcaBluetooth`、`SoftwareAES`（均同步自官方 main 并保留许可）、`LiuqinAdreno`、`LiuqinWifi`、`LiuqinIdentityEthernet`（含 staging 的 IONetworkingFamily 头文件） |
| `package/` | 内核侧板级源码：上游 main 同步的 `BootLog.c`、`BootDiagExport.c`、`BootWatchdogPolicy.c`、`BootReset.c`、`BootLatencyTrace.c`、`SourceStorage.cpp`、`SourceRootBinding.cpp`、`SourceRootPolicies.cpp`、`KeyStoreProbe.cpp` 等，以及保留的 liuqin 硬件探测/后端实现 |
| `firmware/` | `uefi-sheng` overlay（`Platforms/Xiaomi/liuqinPkg`、`Resources/Configs/liuqin.toml`）、Novatek 触控固件、蓝牙固件清单与 `README.md` |
| `hal/` | macOS 音频服务插件 `ShengAudioPlugIn.c` 与 `Info.plist` |
| `patches/` | `unixnu/` 设备侧 UniXNU 补丁、`xnu-12377/` 与 `xnu/` 设备内核补丁、`ram-desktop.patch` |
| `scripts/` | 构建/准备脚本（DTB、显示/GOP、Adreno、以太网 ABI、音频、蓝牙、日志、Data seed、userdata、root policy 准备、静态检查等）、ABI JSON fixture、`policies/macos-27.3-26C5035r` 签名策略头与校验记录 |
| `reports/` | 上游历史 iPadOS 27.0.1 / 12 GB + 512 GB 记录（非当前 macOS 验证） |
| `porting.toml` | 当前源码实现状态、构建流程与未验证限制的 13 个区域记录 |
| `.github/workflows/` | `macos-lab.yml`（Format 2 构建流程，仅上传报告）、`porting-record.yml` |
| `AGENTS.md`、`LICENSE` | 当前开发规则说明与 BSD-2-Clause-Patent 许可；各驱动/组件保留自身许可 |

## 标准 Format 2 构建流程

本仓库是设备仓库，需要外部 UniXNU 核心与 `uefi-sheng` 仓库配合。本次本地构建使用工具链 Python 3.13（系统 Python 3.9 缺少 `tomllib`）以及 macOS + Xcode（iPhoneOS SDK）、Homebrew `llvm`/`lld`、`mtools`、`dtc`、`nasm`、`glslang`、`shaderc`、`spirv-tools`、`ipsw`、`openssl@3`、`unifdef`、`zstd`、`cmake`、`ninja`、`rustup`/`bison` 等主机工具。

在外部 UniXNU main 检出目录内执行（`<device>` 指向本仓库，`<uefi>` 指向 `uefi-sheng` main 检出）：

```sh
# 0. 环境（本地示例：UNIXNU_DEVICE / UNIXNU_UEFI 指向本仓库与 uefi-sheng）
export UNIXNU_DEVICE=/path/to/UniXNU-liuqin
export UNIXNU_UEFI=/path/to/uefi-sheng
export UNIXNU_IPSW_BUILD=26C5035r UNIXNU_XNU_TARGET=macosx

# 1. 在 UniXNU 检出中应用设备侧补丁（scripts/package.sh 也会自动幂等应用），再配置、同步、检查
for patch in "$UNIXNU_DEVICE"/patches/unixnu/*.patch; do git apply "$patch"; done
./unixnu defconfig liuqin_macos_defconfig -D "$UNIXNU_DEVICE" --os macos-27
./unixnu fetch -D "$UNIXNU_DEVICE"
./unixnu status --json -D "$UNIXNU_DEVICE"

# 2. 内核（含设备补丁、归档与 prelink）
./unixnu build kernel -D "$UNIXNU_DEVICE"

# 3. 本地 root policy/Data seed 准备（写 defconfig；首次生成 Data seed 需要本地 seed 或管理员权限）
python3 "$UNIXNU_DEVICE/scripts/prepare-macos-install.py" --page-size 16k
#   可选：已有 Data seed 时传入
#   UNIXNU_DATA_RAMDISK=/path/to/liuqin-data.dbr python3 scripts/prepare-macos-install.py --page-size 16k

# 4. package / firmware
./unixnu build package -D "$UNIXNU_DEVICE"
./unixnu build firmware -D "$UNIXNU_DEVICE" --uefi "$UNIXNU_UEFI"

# 5. userdata（OS / SystemOS / App 镜像 + 三个 .vroot 块哈希对象）
python3 "$UNIXNU_DEVICE/scripts/build-userdata-macos.py" --page-size 16k

# 6. payload（使用合成 unique-chip-id 与本地 Data seed；不提交产物）
./unixnu build payload -D "$UNIXNU_DEVICE" --uefi "$UNIXNU_UEFI" \
  --unique-chip-id 00000001 --data-ramdisk build/liuqin-data.dbr

# 7. boot.img（192 MiB 以内）
./unixnu bootimg -D "$UNIXNU_DEVICE" --uefi "$UNIXNU_UEFI"
```

便捷封装：`scripts/package.sh --os macos --page-size 16k --gpu-backend m2v --uefi ../uefi-sheng` 会先运行 `prepare-macos-install.py`，再以 `unixnu release` 走内核/package/firmware/payload/bootimg 流程；`scripts/build-userdata-macos.py --page-size 16k` 单独生成 userdata。4 KiB CPU 回退请把 `--page-size` 与 defconfig 换成 `4k` / `liuqin_macos_4k_defconfig`。

说明：

- `CONFIG_XNU_SOURCE_STORAGE_TABLES="userdata"` 要求把 `OS.vroot`、`SystemOS.vroot`、`App.vroot` 块哈希对象放进 userdata 镜像；`prepare-macos-install.py` 从本地解密的 IPSW 卷生成 `build/verified-root-{OS,SystemOS,App}` 下的完整哈希表，并校验镜像 SHA-256 与 UUID 与 `scripts/policies/macos-27.3-26C5035r/*/verification.json` 记录一致；本地重新生成时使用 `tree/build/verified-root-host/keys` 中的 owner key（若不存在则由 `make-root-policies.py` 生成新 key），并通过 VerifiedRoot C 校验器对全部 4096 字节块逐块验证。
- `SourceRootPolicies.cpp` / `SourceRootBinding.cpp` 使用官方 main 的 VerifiedRoot 校验路径，已移除旧版 Cupid 阶段“跳过校验”的临时逻辑；`SourceRootBinding.cpp` 仅补充官方 main 缺失的 `native_owner_boot_manifest_provided`、`native_owner_cache_diagnostic` 与 `native_owner_publish_boot_manifest_seeded` 包装函数。
- `BootLog.c` / `BootDiagExport.c` 等上游 main 诊断源码引用了 liuqin 未选择的可选模块（Wi-Fi/Video/Keyboard/指纹/面板电源等）；`scripts/gen-liuqin-weak-defaults.py` 在构建时只为这些 weak_import 生成 hidden weak 默认符号，不改变已启用模块。
- Data seed 由 `scripts/make-macos-data-seed.py` 或传入的本地 `UNIXNU_DATA_RAMDISK` 保留生成，UUID 固定为 `F7F986C9-5BA6-4248-B29F-D978C43D4D25`；seed 与任何构建产物都不提交、不发布。
- `.github/workflows/macos-lab.yml` 采用相同的 Format 2 流程（先 defconfig，再 kernel/package/firmware/userdata/payload/bootimg），仅上传 `build-reports` 文本报告，不上传任何镜像；`porting-record.yml` 复用官方 `UniXNU/UniXNU` 校验工作流。
- **即使本地构建全部通过，当前源码也未经实机测试，禁止刷入设备。**

## 许可与来源

项目主体采用 BSD-2-Clause-Patent（见 `LICENSE`）；`drivers/`、`firmware/`、`hal/` 等目录中的组件保留各自上游许可与来源说明（官方 main 同步的 `ShengUfs`、`ShengHidInput`、`ShengNovatekTouch`、`QcomDwc3`、`QcaBluetooth`、`SoftwareAES` 保留其 `LICENSE`/`NOTICE`/`README.md`）。设备仓库结构源自早期 `UniXNU-liuqin` Format 2 布局，并针对 8 GB + 128 GB / Tianma / macOS 27.3 与官方 main 重新适配；上游版本与锁文件见 `unixnu.lock` 与 `feeds.toml`。