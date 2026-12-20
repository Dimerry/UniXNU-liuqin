> [!WARNING]
> **此源码仅经过构建测试，未经实机测试，请勿刷入设备。**
> **Build-tested only; not tested on real hardware. Do not flash.**

# UniXNU-liuqin（Xiaomi Pad 6 Pro / SM8475）

面向小米平板 6 Pro（`liuqin` / `23046RP50C`，Qualcomm SM8475）的 **UniXNU Format 2 设备仓库** 源码快照。仓库只保存源码、配置、补丁与少量输入数据，不包含 IPSW、Apple 二进制、内核/启动镜像、userdata 镜像、Data seed 或任何构建输出。

当前树的目标配置是 **macOS 27.3（`26C5035r`，arm64e）**，面向 **8 GB RAM + 128 GB 存储** 的 `liuqin` 硬件，默认使用 **Tianma 面板触控固件**。

## 当前验证状态

| 项目 | 状态 |
| --- | --- |
| 内核 / package / UEFI 固件 | 已在本地 macOS 27.3（arm64e）完成构建测试 |
| userdata / payload / boot.img | 已在本地完成构建测试（产物未提交） |
| 实机启动与硬件功能 | **未测试** |
| 刷机 / 安装 | **禁止；本仓库源码未经实机验证，请勿刷入** |

本快照对应的本地构建曾完成 `kernel`、`package`、`firmware`、`userdata`、`payload`、`bootimg` 全流程；但没有任何结果来自真实设备。`porting.toml` 与 `reports/` 中保留的是上游历史 **iPadOS 27.0.1（`24A446`）12 GB + 512 GB 基准** 的实机记录，不代表当前 macOS 27.3 / 8 GB + 128 GB 配置已完成实机验证。`AGENTS.md` 中的旧描述和操作规则也属于上游历史内容。

## 当前板级配置

主要配置位于 `board.toml`：

- 设备：`liuqin`，SoC `SM8475`，本地 SoC 源 `soc/sm8475`，kit `sheng`
- OS profile：`macos-27.3-26C5035r`，默认 defconfig `liuqin_macos27_defconfig`
- 硬件 SKU：8 GB + 128 GB；`userdata` 几何按该 SKU 固定：
  - `first_lba = 2758144`（`0x2A1600`）
  - `last_lba = 30491642`（`0x1D15CDA`）
  - `lba_bytes = 4096`
  - 分区容量 `113,596,411,904` 字节（105.79 GiB）
- 面板触控：默认内核参数 `touch-fw=1` 选择 Tianma 固件（`firmware/novatek/novatek_nt36532_m81_fw_tm.bin`）；同时包含 CSOT 固件 `novatek_nt36532_m81_fw_csot.bin`，对应切换为 `touch-fw=0`
- 组件：`ArmDTPlatform`、`ArmCpu`、`XnuPrelink`、`DarwinBoot`、`ShengUfs`、`QcomGeniSpi`、`QcaBluetooth`、`RamBlock`、`Adreno740`、`AdrenoMetal`、`AirNir`、`GopFramebuffer`、`AppleKeyStoreState`
- payload：256 MiB `LIUQINESP` 卷；`root_policies` 指向 `sheng-source-storage/root-policies.bin`；Data seed 默认 `data_gib = 80`，使用打包 Data ramdisk 与持久化 Data（`data-persist=2`）
- Data 卷 UUID：`F7F986C9-5BA6-4248-B29F-D978C43D4D25`
- ADT：`Mac17,11` / `K114cAP`，`chip_id = "6050"`，`owned_memory_size = "0x100000000"`（为 8 GB 高内存区留出余量），`unique_chip_id = "required"`（构建时必须提供合成 ID）
- 内核参数默认包含 `native-source-storage=1`、`native-ufs-root=1`、`touch=4 touch-fw=1`、`dpu-scanout=0`、`fb-gpu=1`、`gpu-metal=1`、`gpu-dcvs=1`、`audio=5`、`wifi=0`、`bluetooth=1`、`data-persist=2`、`build-tag=lq-mac27`

## 仓库结构

| 路径 | 内容 |
| --- | --- |
| `board.toml` | Format 2 板级配置、userdata 几何、组件、内核归档/补丁序列、UEFI overlay、payload/ADT 配置 |
| `feeds.toml`、`unixnu.lock`、`local.toml.example` | SoC 源声明、依赖锁文件与本地覆盖示例 |
| `configs/` | `liuqin_macos27_defconfig`（当前 macOS 27.3 目标）、`liuqin_ipados27_defconfig`（历史 iPadOS 27.0.1 配置）、`liuqin-wifi-sm8475.json` |
| `dts/`、`soc/sm8475/` | `liuqin.dts`；vendored SM8475 SoC 配置、`sm8475.dtsi` 及 XNU 补丁 |
| `drivers/` | 设备侧驱动源码：`ShengUfs`、`ShengNovatekTouch`、`ShengHidInput`、`LiuqinAdreno`、`LiuqinWifi`、`LiuqinIdentityEthernet`（含 staging 的 IONetworkingFamily 头文件）、`SoftwareAES`、`QcomDwc3` |
| `package/` | 内核侧板级探测/后端源码（存储、根策略、显示、GPU、触控、按键、音频、电源、USB、诊断等） |
| `firmware/` | `uefi-sheng` overlay（`Platforms/Xiaomi/liuqinPkg`、`Resources/Configs/liuqin.toml`）、Novatek 触控固件、蓝牙固件清单 |
| `hal/` | macOS/iPadOS 音频服务插件 `ShengAudioPlugIn.c` 与 `Info.plist` |
| `patches/` | `unixnu/` 设备侧 UniXNU 补丁、`xnu-12377/` 内核补丁、`metal2vulkan-ios-read-pages.patch`、`ram-desktop.patch` |
| `scripts/` | 构建/准备脚本（DTB、显示/GOP、Adreno、UFS/存储、以太网 ABI、音频、蓝牙、日志、Data seed 等）、ABI JSON fixture、`policies/` 下 iPadOS 27.0.1 与 macOS 27.3 的签名策略头/校验记录 |
| `reports/`、`porting.toml` | 上游历史实机报告与移植记录（iPadOS 27.0.1 12 GB + 512 GB 基准；非当前 macOS 构建验证） |
| `.github/workflows/` | `macos-build.yml`（8 GB macOS 27.3 构建流程）、`userdata.yml`（历史 iPadOS userdata 流程）、`porting-record.yml` |
| `AGENTS.md`、`LICENSE` | 上游规则说明（部分内容已过时）与 BSD-2-Clause-Patent 许可；各驱动/组件保留自身许可 |

## 构建流程（Format 2）

本仓库是设备仓库，需要外部 UniXNU 核心与 UEFI 仓库配合。`.github/workflows/macos-build.yml` 固定使用并自动 staging 以下输入：

- UniXNU 核心：`UniXNU/UniXNU` @ `8542980d02b4d2cc5c32ee3542de1760b2562aac`
- UEFI：`UniXNU/uefi-sheng` @ `b303410c8e401fc9419ae65a024356ed09a438ef`
- macOS ABI/策略输入：`UniXNU/UniXNU-sheng` @ `d2e65cc112bf0b4d3e9637c8610b33b0e306f77d`
- liuqin A7 以太网身份控制器：`verssionhack/UniXNU-liuqin` @ `c0d93bc96330d21faa54bdce6990ed503453f043`
- IONetworkingFamily 头文件：`apple-oss-distributions/IONetworkingFamily` @ `bb910e2b458939f6b1f53c0fa6907f258b431ea4`

主机需要 macOS + Xcode（iPhoneOS SDK）、Python 3.13，以及 Workflow 中安装的 Homebrew 工具（LLVM/LLD、mtools、dtc、nasm、glslang、bison、shaderc、spirv-tools、ipsw、openssl@3、unifdef）和 Rust 1.98.0 + `rust-src`。

通用步骤（在外部 UniXNU 检出目录内执行，`<device>` 指向本仓库）：

```sh
# 1. 配置（并应用 device/patches/unixnu/*.patch 到 UniXNU 工作树）
./unixnu defconfig liuqin_macos27_defconfig -D ../<device>
./unixnu fetch -D ../<device>
./unixnu status --json -D ../<device>

# 2. 构建设备 DTB（在 device 仓库目录，需 dtc）
python3 scripts/build-liuqin-dtb.py

# 3. 内核、EFI package、UEFI 固件
./unixnu build kernel -D ../<device>
./unixnu build package -D ../<device>
./unixnu build firmware -D ../<device> --uefi ../uefi-sheng

# 4. userdata（OS / SystemOS / App 窗口 + 对应 .vroot 块哈希对象）
./unixnu build userdata -D ../<device> \
  --object OS.vroot=<OS.vroot> \
  --object SystemOS.vroot=<SystemOS.vroot> \
  --object App.vroot=<App.vroot>

# 5. payload（首次安装 Data seed 需 root 生成，并传入合成 unique-chip-id）
./unixnu build payload -D ../<device> --uefi ../uefi-sheng \
  --unique-chip-id 0x<16-hex-digits> --data-ramdisk build/liuqin-data.dbr

# 6. boot.img
./unixnu bootimg -D ../<device> --uefi ../uefi-sheng \
  --dtb ../<device>/build/liuqin/liuqin.dtb
```

说明：

- `configs/liuqin_macos27_defconfig` 的 `CONFIG_XNU_SOURCE_STORAGE_TABLES="userdata"` 要求把 `OS.vroot`、`SystemOS.vroot`、`App.vroot` 块哈希对象放进 userdata 镜像；哈希表可由解密后的 IPSW 卷按 4096 字节块计算，并与 `scripts/policies/macos-27.3-26C5035r` 中签名头的 `table_hash` / `image_sha256` 核对。
- `payload.runtime.data_gib = 80` 的 Data seed 需要用管理员权限运行 `scripts/make-macos-data-seed.py` 生成，并保留卷 UUID `F7F986C9-5BA6-4248-B29F-D978C43D4D25`。
- `.github/workflows/macos-build.yml` 自动完成 macOS 27.3 的 staging、Data seed、kernel、package、firmware、payload 与 boot.img；`userdata.yml` 仍是历史 iPadOS 流程。不要把生成的 `.img` / `.fd` / `.dbr` / seed 提交到仓库。
- **即使构建成功，当前源码也未经实机测试，禁止刷入设备。**

## 许可与来源

项目主体采用 BSD-2-Clause-Patent（见 `LICENSE`）；`drivers/`、`firmware/`、`hal/` 等目录中的组件保留各自上游许可。设备仓库结构基于 ASGPIPO `UniXNU-liuqin-ipados27`（`951291c`）的 Format 2 布局并针对 8 GB + 128 GB / Tianma / macOS 27.3 做了本地适配；上游依赖与版本见 Workflow 和 `unixnu.lock`。