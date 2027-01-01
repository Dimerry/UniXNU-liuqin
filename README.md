<div align="center">

# 小米平板 6 pro运行原生macOS

小米平板 6 Pro（`liuqin`，骁龙 8+ Gen 1）直接运行 macOS 27，支持 120 Hz 高刷、前后双摄像头、自动旋转与自动亮度、小米灵感触控笔 2 代及磁吸充电弹窗、触屏、弹出式屏幕键盘、键盘保护套和快充，可以登录 Apple 账户。

不是虚拟机、远程桌面或模拟器：macOS 的内核直接运行在平板上。

[![最新版本](https://img.shields.io/github/v/release/Dimerry/UniXNU-liuqin?label=%E6%9C%80%E6%96%B0%E7%89%88%E6%9C%AC)](https://github.com/Dimerry/UniXNU-liuqin/releases/latest) ![macOS](https://img.shields.io/badge/macOS-27.3_beta-lightgrey) ![设备](https://img.shields.io/badge/liuqin-12_GB-orange) [![许可](https://img.shields.io/badge/license-BSD--2--Clause--Patent-blue)](LICENSE)

[支持状态](#支持状态) · [已知问题](#已知问题) · [支持的机型](#支持的机型) · [安装](#安装) · [关于 Mac & Android 双系统](#关于-mac--android-双系统) · [关于更新](#关于更新) · [赞助](#赞助) · [更新历史](#更新历史) · [鸣谢](#鸣谢)

</div>

> **分支说明（`0.5.27`）**
> 本分支已合入上游 [fangjiejiee/xiaomi-pad-6pro-2-macos](https://github.com/fangjiejiee/xiaomi-pad-6pro-2-macos) `0.5.26`（USB 3、内屏 60/120/144 Hz、硬件视频编解码、外接显示器 GPU 复制、合成器优化、天气修复和 16 GB 支持），并保留本分支此前的社区功能与实机调优：**120 Hz 高刷新率与 60/120 Hz 菜单栏切换**、**前后双摄像头与相机调优（CDAF 自动对焦、ISP AE/AWB/LSC）**、**SLPI 传感器四向自动旋转与连续自动亮度**、**小米灵感触控笔 2 代**、**磁吸充电检测与顶部悬浮弹窗 (`liuqin-pen-hud`)**、**麦克风降噪**、**8 GB 低位内存**、QcomIris 硬件视频编解码和 **FPC1264 触控 ID（指纹解锁）**；安装器检查更新会同时检查我们的发布页与上游发布页，可选择更新渠道，连接 Wi-Fi 后可填写 HTTP 代理。
> - 下载地址：[Release `0.5.27`](https://github.com/Dimerry/UniXNU-liuqin/releases/tag/0.5.27)（同时包含 **12 GB / 8 GB / 16 GB** 配置，兼容华星屏与天马屏）
> - 本分支额外参考与移植的全部开源项目均列于文末 [鸣谢](#鸣谢)。

## 支持状态

✅ 支持　🟡 部分支持　❌ 暂不支持

以下状态基于 **`0.5.27`** 在真机（小米平板 6 Pro，8 GB + 128 GB 天马屏，HyperOS 3 底包）上验证；12 GB + 256 GB 华星屏沿用既有的 0.4.11 / 0.4.12 验证基础。基础系统承接自上游 `0.5.26`（以及 `0.2.6` / `0.3.0` / `0.4.10` 的扩展坞、外接显示器、充电修复），并保留 0.4.4 社区硬件功能、Dimerry 的 PR #34 / 8 GB 低位内存、QcomIris 视频硬件编解码、FPC1264 触控 ID 指纹解锁和相机调优。别的内存、容量和屏幕见[支持的机型](#支持的机型)。记录在 [reports/ram-starts.md](reports/ram-starts.md) 和 [reports/installer-runs.md](reports/installer-runs.md)。

### 系统与性能

| 状态 | 功能 | 说明 |
| :---: | --- | --- |
| ✅ | 系统 | macOS 27.3 测试版（26C5035r），开机自动登录到桌面，只有桌面，不再打开上次的访达窗口；只能运行 arm64 应用 |
| 🟡 | 处理器与内存 | 八核全部启用；12 GB 机型可用 10.98 GiB。8 GB 机型实验性启用 1,055 MiB 低位内存后可用约 6.82 GiB（其中 64 MiB 留给外接显示器缓冲；仅在天马屏单系统上验证过临时启动；0.3.0 / 0.4.4 安装包仍为约 5.74 GiB，需使用包含该实验的 8 GB 构建） |
| ✅ | 存储 | 装在内置存储里，文件和设置在重启后保留。安装程序会给 macOS 单独分一个区，安卓留多少自己选 |
| ✅ | 状态栏 | MiPadTools：菜单栏显示处理器、内存、网速和整机功耗，点开是详细面板，内置 **60/120 Hz 刷新率切换、自动旋转开关与自动亮度开关**；随镜像自带，登录后自动打开。点面板右上角的叉或面板外面收起；有新版本时图标前面多一个绿色标记（标记还没有在平板上试过）。从 0.4.10 起读数会常驻菜单栏，面板里的“菜单栏常驻”开关可以关掉它，重启后保持所选（还没有在平板上试过） |
| ✅ | 安装与开机 | 安装在平板上完成，装好以后不用电脑就能开机进 macOS。输完密码约 6 秒进桌面，之后约一分钟里各个程序陆续启动，会慢一些。安装时自己设账户、选语言和地区，以及只装 macOS，是 [@Dimerry](https://github.com/Dimerry) 在自己的平板上试过的，项目的平板上没有试过 |
| ✅ | Mac & Android 双系统 | 开机先出现选择页，可以选 macOS、安卓或“安装与更新”，点屏幕或者按键；两边的数据互不影响。“恢复安卓”只在虚拟机里走通过。见[关于 Mac & Android 双系统](#关于-mac--android-双系统) |
| ✅ | 在平板上更新 | 平板自己从本仓库下载新版本并更新，不用电脑，文件和设置都保留。见[关于更新](#关于更新) |
| 🟡 | Apple 账户 | 能登录，重启后账户还在；iCloud 云盘（包括“桌面与文稿文件夹”）能同步，App Store 能下载，“查找”能用。登录后“查找”里没有平板的话，重启一次。iMessage 和 FaceTime 没有试过。0.1.20 和更早的版本登录不了，输完验证码后提示无法联系服务器，请先更新 |
| ❌ | Apple 的系统更新、FileVault | 请关闭系统的自动更新 |

### 显示与输入

| 状态 | 功能 | 说明 |
| :---: | --- | --- |
| ✅ | 显示与图形 | Adreno 730 硬件加速（TurnipMetal + GPU/Mesa 性能调优 + Core Image 修复）；**原生 120 Hz 高刷新率**，支持在 MiPadTools 一键切换 **60 Hz / 120 Hz**，默认 HiDPI 缩放 1440 × 900；从 0.4.10 起也可以在系统设置里换别的分辨率，之前换了以后图标会反复闪的问题已修复。Safari 测试网页 120 fps 需先关闭功能标志里的 `Prefer Page Rendering Updates near 60fps` |
| ✅ | 亮度与自动亮度 | 手动调节亮度 + **SLPI 环境光传感器（ALS）连续自动亮度**，可在 MiPadTools 中开关 |
| ✅ | 自动旋转 | **SLPI 重力传感器四向自动旋转**（0°/90°/180°/270°），显示画面、手指触控与手写笔坐标同步旋转，可在 MiPadTools 中锁定/开启 |
| 🟡 | 触屏 | 基本可用；支持多点触控并随屏幕四向旋转自动对齐坐标，但多种场景下会失灵、长按无法保持，正在修复（见[已知问题](#已知问题)） |
| ✅ | 手写笔与磁吸充电弹窗 | **小米灵感触控笔 2 代（NT36532 / WGP）**，支持悬停、压感（`pmax=2048`）、倾斜、按键与 16 ms 平滑拖拽节流（无边记/备忘录书写跟手）；笔吸上磁吸充电条时通过 ADSP PMIC GLINK 实时检测吸附、无线充电状态与笔电量，顶部弹出类 Apple Pencil 悬浮胶囊窗（`liuqin-pen-hud`） |
| ✅ | 触控 ID（指纹） | 侧边 FPC1264 指纹传感器可用，支持在系统设置录入指纹，并用指纹解锁锁屏（AKS BioUnlock，无需输入密码）；已在 8 GB 天马屏平板上验证录入、匹配与解锁 |
| ✅ | 屏幕键盘 | 没有接键盘时，点输入框会从底部弹出，锁屏和开机的登录页也能用（登录页用的是系统自带的键盘） |
| ✅ | 键盘保护套 | 按键和触控板可用；触控板最多识别三根手指，手势要设成“用三指轻扫” |
| 🟡 | 外接显示器 | 从 0.4.10 起，用带 HDMI 或 DP 口的扩展坞、转接头接显示器，macOS 把它当作第二块屏幕，镜像或扩展在系统设置里选。12 GB 的平板上用 C 转 DP 的扩展坞接 1920×1080、165 Hz 的显示器正常；HDMI、更高的分辨率和 8 GB 的平板还没有试过，8 GB 上现在的做法不会出画面；没有声音 |
| ❌ | 夜览 | |

### 网络与外设

| 状态 | 功能 | 说明 |
| :---: | --- | --- |
| ✅ | Wi-Fi | 从系统菜单连接 WPA2 网络，开机和睡眠唤醒后自动连上存过的网络；WPA3 已写好，没有试过。从 0.2.6 起每台平板用自己的 Wi‑Fi 地址，同一个网络里可以有几台；从旧版更新上来，这个地址会变一次，路由器上按它设过固定 IP 或白名单的要改一下。在有的网络里，同一个 Wi‑Fi 上的别的设备过一阵子会连不上平板（比如 SSH），平板自己上网不受影响 |
| ✅ | 蓝牙 | 能发现和连接设备；配对在重启后是否保留还没有确认 |
| ✅ | 隔空投送 | 能搜到设备、能接收照片和视频；一次收到几个时，要在“照片”里再点一下“导入所有新项目”。从平板往外发还没有确认 |
| 🟡 | USB-C 外设 | 从 0.4.10 起插上扩展坞或转接头会自动切换，用来接鼠标、键盘和 2.4G 接收器，速度是 USB 2.0；拔掉后回到向电脑输出启动日志。更早的版本里数据口只能输出日志。接扩展坞实测：鼠标和键盘正常，硬盘能读能写，扩展坞的供电口可以给平板充电 |

### 电源

| 状态 | 功能 | 说明 |
| :---: | --- | --- |
| ✅ | 电池与充电 | 显示电量和功率；普通充电约 15 到 18 W。0.3.0 和更早的版本里，充电时系统显示的电量不往上走，离充满的时间也不对，0.4.10 改好了 |
| ✅ | 快充 | 默认打开，小米充电器和支持 PPS 的 PD 充电器插上就用。发布前的测试版上实测：小米 33 W 的约 23 W，67 W 的充进电池约 45 W。电池到 45 °C、接口太热或合盖睡眠时，电流会降到约 2 A。别的牌子还没有试过，第一次用时请看着点；macOS 卡死时平板不会自己降电流，只剩充电固件的保护。不想快充，在“终端”里运行 `sudo sysctl kern.fastcharge=0`，到重启为止。有的平板充电固件版本不同，到 0.3.0 为止快充启动不了，一直不到 20 W（[#28](https://github.com/fangjiejiee/xiaomi-pad-6pro-2-macos/issues/28)），从 0.4.10 起会先认出固件的编号，还没有在这样的平板上试过。在 0.1.20 上打开过快充的，关掉开关停不下来，请拔掉充电器再更新 |
| ✅ | 睡眠与唤醒 | 合盖或按电源键睡眠，开盖或按电源键唤醒，唤醒后显示锁屏并可用密码或指纹解锁。0.4.12 修复了 `loginwindow` 着色器缓存目录权限，锁屏准备从约 4–5 秒降到约 1–2 秒，首次唤醒不再长时间黑屏；桌面和锁屏下电源键息屏响应也统一缩短。睡着时只有处理器停下，别的芯片还通着电：由一晚的读数推算，每小时约掉 7 % 的电，过夜请接着充电器或关机 |
| ✅ | 温度保护 | 过热时自动降频 |
| 🟡 | 低电量模式 | 已写好，没有试过 |

### 影音

| 状态 | 功能 | 说明 |
| :---: | --- | --- |
| 🟡 | 扬声器 | 有声音，音量在重启后保留；**没有扬声器保护，请勿长时间大音量播放** |
| ✅ | 麦克风 | 已打通 AudioReach 采集并集成麦克风降噪处理，实机采集有正常音频波形 |
| ✅ | 摄像头 | **前置（IMX596）与后置（S5KJN1）双摄像头**可用（纯内核 Virtual UVC 1.1，Photo Booth 等应用可直接调用；后置默认已修正为正向无镜像 `kern.liuqin_rear_cam_flip=2`） |
| ✅ | 视频 | 硬件视频解码：H.264 / HEVC / VP9（VideoToolbox → QcomIris / SM8475 VPU）；AV1 固件不支持，保持关闭 |
| ❌ | 手电筒 | |

## 已知问题

| 问题 | 现在的情况 |
| --- | --- |
| 8 GB 内存的平板，用 0.2.6 或更早的安装包装好后卡在苹果标志 | 0.3.0 修好了，华星屏和天马屏都要用它。已经卡住的不用重装：在开机的选择页点“安装与更新”，再点“检查更新”；或者[用电脑更新](docs/INSTALL.md#更新)，点“更新 macOS”，不要点“重新安装” |
| 开机后日期不对 | 没有联网时日期是错的（项目的平板上每次都从 12 月 24 日开始），连上网自动改正 |
| 连不上要用户名和密码的 Wi‑Fi（802.1X，常见于学校和公司） | 还不支持，安装程序和 macOS 里都一样，可以改用手机热点（[#12](https://github.com/fangjiejiee/xiaomi-pad-6pro-2-macos/issues/12)） |
| 连接 SMB 网络存储失败 | 有人反映，原因还没有查（[#15](https://github.com/fangjiejiee/xiaomi-pad-6pro-2-macos/issues/15)） |
| 屏幕键盘的大写锁定点了马上弹回 | 有人反映，还没有查；可以先用 shift 打大写（[#19](https://github.com/fangjiejiee/xiaomi-pad-6pro-2-macos/issues/19)） |
| App Store 下载的 macOS 应用可以正常使用，但 iPad 和 iPhone 应用无法使用 | 原因是这些应用无法解密，目前没有解决办法 |
| 多种场景下触控失灵 | 正在修复 |
| 触控长按无法保持 | 正在修复 |
| 8 GB 低位内存实验 | 仅在一台 8 GB + 128 GB 天马屏的单系统上验证过临时启动；多系统、Android、拔线冷启动、内存压力和长期稳定性尚未验证，内存冲突可能导致崩溃或数据损坏 |

遇到别的问题，欢迎提 [Issue](https://github.com/fangjiejiee/xiaomi-pad-6pro-2-macos/issues)，写上内存、容量、屏幕和版本号。

## 支持的机型

小米平板 6 Pro 有几种内存、存储和屏幕。安装程序在安装和更新之前会自己检测平板，有对应的版本才继续；没有就提示，什么都不写。

| 内存 | 存储 | 屏幕 | 状态 |
| --- | --- | --- | --- |
| 12 GB | 256 GB | 华星屏 | ✅ **`0.5.27` 安装包包含此配置**（设备布局沿用 0.4.11 / 0.4.12 验证基础） |
| 12 GB | 其他容量 | 华星屏 | 🟡 **社区适配**，`0.5.27` 安装包包含此配置；上游有人在 512 GB 的平板上装好并正常开机（[#19](https://github.com/fangjiejiee/xiaomi-pad-6pro-2-macos/issues/19)） |
| 12 GB | 不限 | 天马屏 | 🟡 **社区适配**，`0.5.27` 安装包已内置天马屏触控固件（安装器自动识别） |
| 8 GB | 不限 | 天马屏 / 华星屏 | ✅ **`0.5.27` 安装包包含 8 GB 配置**；8 GB + 128 GB 天马屏已实机验证，华星屏和其他配置为社区适配 |
| 16 GB | 不限 | 不限 | 🟡 **社区适配，还没有人试过**；`0.5.27` 安装包包含 16 GB 配置，内存表按一台 16 GB + 512 GB 华星屏平板读出的数据写成（[#40](https://github.com/fangjiejiee/xiaomi-pad-6pro-2-macos/issues/40)），只在电脑上检查过 |
| 其他内存、没见过的屏幕 | | | ❌ 安装程序会提示并停下 |

**社区适配**的意思是：由贡献者按自己的平板写成，项目作者没有这种平板，没有测试过。可能有功能不正常，也可能进不了 macOS。安装程序会先说明，由你决定要不要继续。安装会清空平板，请先备份，准备好小米的官方线刷包；试过以后欢迎提 Issue 说说结果。

0.1.7 和更早的安装包没有这个检测，只适合 12 GB 华星屏。

## 安装

### 让 AI 助手引导安装或升级

把下面这段发给能在你的电脑上运行命令的 AI 编程助手（它要遵守的规则在 [docs/AGENT-INSTALL.md](docs/AGENT-INSTALL.md)）：

```text
请先完整阅读 https://github.com/Dimerry/UniXNU-liuqin/blob/main/docs/AGENT-INSTALL.md，逐项向我确认平板型号、内存和容量、屏幕面板、给安卓留多少空间，以及这次是安装、更新还是恢复安卓。确认后再帮我把 macOS 装到小米平板 6 Pro。每次启动平板之前都先问我。
```

### 准备

- 小米平板 6 Pro（`liuqin`，23046RP50C），已解锁 Bootloader；内存和屏幕见[支持的机型](#支持的机型)，8 GB 内存的要用 0.3.0 或更新的安装包
- 一台装有 Google [Platform-Tools](https://developer.android.com/tools/releases/platform-tools)（`fastboot`）的电脑，Windows、macOS 或 Linux 都可以；一根 USB-C 数据线
- 能上网的 Wi‑Fi：平板从 Apple 的服务器下载约 14 GB 系统文件
- 充电器；先备份平板上的全部数据，安装会清空它
- 安装包 [`installer.img`](https://github.com/Dimerry/UniXNU-liuqin/releases/latest/download/installer.img)（约 115 MB，包含 12 GB / 8 GB / 16 GB 配置），在本仓库的[最新 Release](https://github.com/Dimerry/UniXNU-liuqin/releases/latest) 里；校验值在同一页的 [`installer.json`](https://github.com/Dimerry/UniXNU-liuqin/releases/latest/download/installer.json)

### 步骤

1. **启动安装程序**：平板关机，按住 **音量下 + 电源** 进 fastboot，接上电脑，运行下面这一条。它只在内存里运行，不写平板。

   ```sh
   fastboot boot installer.img
   ```

   在 `fastboot` 所在的文件夹里运行；Windows PowerShell 写成 `.\fastboot`，macOS 和 Linux 写成 `./fastboot`。

2. **在平板上安装**：点“安装 macOS”，选给安卓留多少空间（双系统默认 16 GB；选 0 GB 就是只装 macOS 的单系统），选语言和地区，再选“使用默认账户”（`admin` / `admin`）或者自己设置管理员用户名和密码，连 Wi‑Fi，确认。平板自己下载、写入、核对。中途断开可以接着装。
3. **开机选系统**：重新启动后先出现选择页，点一下要进的系统，或者按一下对应的键：**音量上**进 macOS，**音量下**进安卓，**电源键**进“安装与更新”。
4. **改密码**：用了默认账户的话，账户和密码都是 `admin`，装好以后请马上改，方法见[账户和密码](docs/INSTALL.md#账户和密码)。自动登录存的还是旧密码：想继续开机直接进桌面，改完要重新选一次“自动以此身份登录”。自己设置过账户的，用安装时设的用户名和密码。

| 平板上的安装程序 | 开机选择页 |
| :---: | :---: |
| <img src="docs/images/installer.png" alt="平板上的安装程序" width="440"> | <img src="docs/images/start-page.png" alt="开机选择页" width="440"> |

每一页怎么点、会写哪些分区、出错时怎么办，都在[安装说明](docs/INSTALL.md)。

开发者自己构建和仓库结构见[构建说明](docs/BUILD.md)。平板是用安装程序装的，又想换上自己构建的启动镜像，要先[读回平板上的数据种子](docs/SEED-READBACK.md)，否则镜像认不出原来的数据。用安装程序安装和更新的不用管这个。

## 关于 Mac & Android 双系统

macOS 和安卓装在同一台平板里，各用各的空间，每次开机选一个进。安卓还是平板原来的那个系统和版本，只是数据清空了。

**配置**

1. **分空间**：安装时有一页“给安卓留多少空间？”，拖动滑块或点按钮。默认给安卓 16 GB，剩下的全部给 macOS；安卓里要装很多应用就多留一些。0–16 GB 之间滑块会磁吸到 0 GB 或 16 GB，不会出现 1–15 GB。选 **0 GB** 就是只装 macOS 的单系统：不给安卓留空间，开机选择页没有安卓入口。以后想用回安卓，先在“安装与更新”里点“把空间还给安卓”，再用电脑刷小米的官方线刷包。以后要改比例只能重新安装。
2. **第一次进安卓**：重新启动，在选择页点 Android（或按**音量下**）。平板会进小米的 recovery，因为安卓的数据分区还没有格式化。选“清除数据”，再重新启动，在选择页再点一次 Android，然后像新平板一样设置。这一步只清安卓自己的空间，macOS 里的文件和设置都在。只有第一次需要这样做。

**切换系统**：重新启动，在选择页点要进的那个。

| 系统 | 点卡片，或者按 |
| --- | --- |
| macOS | 音量上 |
| Android | 音量下 |
| 安装与更新 | 电源键 |

**用双系统时**

- 不要接受安卓的系统更新。更新会切到另一套启动分区，开机就没有选择页了
- 两边的文件互相看不到，要用网盘或局域网传
- 更新 macOS 不影响安卓
- 不想要 macOS 了，在选择页进“安装与更新”，点“恢复安卓”：空间全部还给安卓，两边的数据都会清空

## 关于更新

更新在平板上直接做，不用电脑，需要连着 Wi‑Fi。文件、软件、设置、账户和密码都保留，安卓也不动。

**从 macOS 里更新**（0.1.3 或更新的版本）

1. 点开菜单栏的 MiPadTools。有新版本时，它的图标前面有一个绿色标记（从 0.2.6 起），面板里标题旁边的版本号会变成“↑ 新版本号”；想马上查，点它右上角的 ⋯，再点“检查更新”
2. 点“↑ 新版本号”，会打开更新说明的窗口。右下角有“重启并更新”，点它并确认，平板会直接打开更新页。已经是最新版本时没有这个按钮；面板上的“重启到 Fastboot”是用电脑刷机时用的，不是更新
3. 连上 Wi‑Fi，点“下载并更新”，约 110 MB，下载完会接着更新；如果停在“你想做什么？”这一页，点“更新 macOS”
4. 显示“更新好了”以后点“重新启动”，在选择页进 macOS

**从选择页更新**：重新启动，点“安装与更新”（或按**电源键**），再点“检查更新”，后面和上面的第 3、4 步一样。进不了 macOS 时也可以这样更新。

**连不上 GitHub**：先再试一次，或者换一个网络，比如手机热点；0.1.4 开始还可以填 HTTP 代理。都不行就在电脑上下载新的 `installer.img`，平板进 fastboot，运行 `fastboot boot installer.img`，点“更新 macOS”。

**更新中断或想退回旧版**：中断了就再打开“安装与更新”，点“继续安装”，数据还在。想退回去，从电脑启动旧版的 `installer.img`，点“更新 macOS”。

macOS 自己的“软件更新”装不上，请在系统设置里关掉自动更新。

## 赞助

下方为上游作者 [@fangjiejiee](https://github.com/fangjiejiee) 的微信赞赏码。适配和调试都在真机上一点点试出来，如果这个项目对你有帮助，欢迎支持上游作者，完全自愿。

<div align="center">
<table>
<tr><th>微信赞赏</th></tr>
<tr><td align="center"><img src="docs/images/sponsor-wechat.jpg" height="300" alt="微信赞赏码"></td></tr>
</table>
</div>

## 更新历史

| 日期 | 变化 |
| --- | --- |
| 2027-01-01 | [0.5.27](https://github.com/Dimerry/UniXNU-liuqin/releases/tag/0.5.27)（合入上游 0.5.26 + 相机调优 + 双渠道更新器）：合入上游 0.5.26 的 USB 3、内屏 60/120/144 Hz、硬件视频编解码、外接显示器 GPU 复制、合成器优化、天气修复和 16 GB 支持；加入相机调优（CDAF 自动对焦、ISP AE/AWB/LSC）；安装器检查更新同时检查我们的发布页与上游发布页，可选择更新渠道并提示上游版本不含我们的功能，连上 Wi-Fi 后提示填写 HTTP 代理，更新包大小以 MB 显示；修复面板速率先行更新内核预链接失败与 `-Wno-volatile` 主机检查 |
| 2027-01-01 | [0.4.12](https://github.com/Dimerry/UniXNU-liuqin/releases/tag/0.4.12)（触控 ID + 睡眠/电源键修复）：新增 FPC1264 侧边指纹录入、匹配与锁屏指纹解锁（AKS BioUnlock）；修复 `loginwindow` Metal 缓存目录不可写导致的首次唤醒约 5 秒黑屏，锁屏准备降至约 1–2 秒；统一桌面/锁屏电源键息屏响应；缓存目录启动任务按当前用户动态授权，新安装数据卷预置通用权限 |
| 2026-12-31 | [0.4.11](https://github.com/Dimerry/UniXNU-liuqin/releases/tag/0.4.11)（硬件视频解码）：合入 QcomIris 驱动、SM8475 视频时钟与 apps SMMU、VPU 固件 `vpu20_4v.mbn` 和 VideoToolbox paravirtual 解码；默认开放 H.264 / HEVC / VP9，AV1 保持关闭 |
| 2026-12-31 | [0.4.10](https://github.com/fangjiejiee/xiaomi-pad-6pro-2-macos/releases/tag/0.4.10)：接扩展坞可以用鼠标、键盘、2.4G 接收器和硬盘，12 GB 的平板还能接显示器。内屏可以换分辨率，不再闪。充电时系统电量会跟着涨，离充满的时间也对了。MiPadTools 的读数可以常驻菜单栏。有的平板快充一直不到 20 W，这一版换了认固件的办法，还没有在那样的平板上试过 |
| 2026-12-31 | [0.4.4](https://github.com/paigugaijiao/xiaomi-pad-6pro-2-macos/releases/tag/0.4.4)（社区功能融合版，12 GB 机型）：新增 120 Hz 原生刷新率与 MiPadTools 60/120 Hz 切换；前后双摄像头（IMX596 + S5KJN1，Virtual UVC 1.1，已修正后置正向无镜像）；SLPI 四向自动旋转与连续自动亮度（含菜单栏开关）；小米灵感触控笔 2 代（悬停/压感/倾斜/16 ms 平滑拖拽）；ADSP PMIC GLINK 磁吸充电检测与类 Apple Pencil 顶部悬浮弹窗（`liuqin-pen-hud`）；麦克风降噪、GPU/TurnipMetal 调优与 Core Image 修复 |
| 2026-12-30 | [0.3.0](https://github.com/fangjiejiee/xiaomi-pad-6pro-2-macos/releases/tag/0.3.0)：修好 8 GB 内存的平板装好后卡在苹果标志。12 GB 的平板没有功能变化 |
| 2026-12-30 | [0.2.6](https://github.com/fangjiejiee/xiaomi-pad-6pro-2-macos/releases/tag/0.2.6)：可以登录 Apple 账户，iCloud 云盘、App Store 和“查找”都能用。快充默认打开，太热、合盖或关掉开关时会停下来。每台平板用自己的 Wi‑Fi 地址，开机后更稳定地自动连上。开机只显示桌面，不再打开上次的访达窗口。MiPadTools 可以点叉或点旁边收起，有新版本时菜单栏显示绿色标记，去掉了鼠标和触控板反向 |
| 2026-12-30 | [0.1.20](https://github.com/fangjiejiee/xiaomi-pad-6pro-2-macos/releases/tag/0.1.20)：输完密码不再黑屏，从登录到壁纸画好由约 23 秒缩短到约 6 秒；忙的时候内存跑得更快。睡眠唤醒后自动重连 Wi‑Fi，亮屏时直接是锁屏，不会先露出桌面。可以在系统设置里改用户名和密码，登录页有屏幕键盘。安装程序会自动检测机型，支持社区适配的 8 GB 内存和天马屏，安装时可以自己设账户、语言和地区，或者只装 macOS |
| 2026-12-28 | [0.1.7](https://github.com/fangjiejiee/xiaomi-pad-6pro-2-macos/releases/tag/0.1.7)：修好安装程序里 Wi‑Fi 识别不全、macOS 里搜不到手机热点的问题 |
| 2026-12-28 | [0.1.6](https://github.com/fangjiejiee/xiaomi-pad-6pro-2-macos/releases/tag/0.1.6)：没有活动时隐藏灵动岛的黑胶囊；让出 HyperOS 3 底层固件占用的内存 |
| 2026-12-28 | [0.1.5](https://github.com/fangjiejiee/xiaomi-pad-6pro-2-macos/releases/tag/0.1.5)：进 macOS 后也能搜到 2.4 GHz 的 12、13 频道的 Wi‑Fi |
| 2026-12-28 | [0.1.4](https://github.com/fangjiejiee/xiaomi-pad-6pro-2-macos/releases/tag/0.1.4)：开机选择页改成三张一样大的卡片，点一下或者按一下对应的键就进，没有倒计时。检查更新改走更容易连上的地址，连不上时可以重试、换网络或填 HTTP 代理 |
| 2026-12-28 | [0.1.3](https://github.com/fangjiejiee/xiaomi-pad-6pro-2-macos/releases/tag/0.1.3)：在平板上更新。菜单栏的 MiPadTools 显示版本号、提示新版本，一键重启进更新页 |
| 2026-12-28 | [0.1.2](https://github.com/fangjiejiee/xiaomi-pad-6pro-2-macos/releases/tag/0.1.2)：第一次在平板上完整装好并自己开机。修好 0.1.0 的安装程序黑屏、用不了 Wi‑Fi、接着键盘保护套时触摸失灵；连上的 Wi‑Fi 不能上网会当场说明，下载时可以停下换网络 |
| 2026-12-28 | 第一个安装包 0.1.0。它在平板上是黑屏，请用 0.1.2 |
| 2026-12-27 | 新的安装方式：电脑只运行一条 `fastboot boot installer.img`，其余在平板上点；可以选给安卓留多少空间；开机选 macOS 或安卓；在平板上更新 |
| 2026-12-27 | 隔空投送可以接收照片和视频；修好屏幕键盘和网页小图标缺块的问题 |
| 2026-12-27 | 状态栏软件改名 MiPadTools，有了自己的图标，随镜像自带并在登录后打开 |
| 2026-12-27 | 可用内存从 9.62 GiB 增加到 10.98 GiB；蓝牙可用；显卡驱动预先编译常用着色器，桌面不再长时间停顿 |
| 2026-12-27 | 换用一加平板项目的 TurnipMetal 显卡驱动；屏幕键盘改成 MacBook 布局；每台平板有自己的编号 |
| 2026-12-26 | 过热自动降频；弹出式屏幕键盘，锁屏可用；新的 Wi-Fi 协议栈；状态栏软件；睡眠后重新锁屏 |
| 2026-12-26 | Wi-Fi 联网，Safari 和“照片”能打开；亮度可调；电源键睡眠和唤醒；键盘保护套的按键和触控板可用 |
| 2026-12-25 | 显卡启动，第一次看到桌面；改为横屏，触屏可用 |
| 2026-12-25 | 第一次在平板上启动内核，第一次把 macOS 写入内置存储 |

逐次启动的记录见 [reports/ram-starts.md](reports/ram-starts.md)，和一加平板项目的功能对照见 [reports/onepluspad-gap.md](reports/onepluspad-gap.md)。

## 鸣谢

这个项目是站在很多人的工作上做出来的。下面是实际用到或参考过的项目，感谢它们的作者和贡献者。

**移植的基础**

| 项目 | 用在哪里 |
| --- | --- |
| [UniXNU/UniXNU](https://github.com/UniXNU/UniXNU) | 让 macOS 在这类平板上启动的公共核心：内核补丁、系统配置和构建系统 |
| [UniXNU/UniXNU-sheng](https://github.com/UniXNU/UniXNU-sheng) | 小米平板 6S Pro 的移植，音频、电池、Wi-Fi 接口、外接显示器等许多部分以它为底 |
| [Dimerry/UniXNU-liuqin](https://github.com/Dimerry/UniXNU-liuqin) | 小米平板 6 Pro 的移植，本仓库从它开始 |
| [jcs66/UniXNU-liuqin-ipados27](https://github.com/jcs66/UniXNU-liuqin-ipados27) | 同型号平板的移植：存储、USB、Wi-Fi 底层和睡眠唤醒的实机参数 |
| [Dimerry](https://github.com/Dimerry)、[ClozyA](https://github.com/ClozyA)、[qyxxw998](https://github.com/qyxxw998)、[Cocoeasy](https://github.com/Cocoeasy) | 本仓库的社区适配：8 GB 内存的布局、天马屏、其他容量；找到并修复 8 GB 华星屏卡在苹果标志的原因（Cocoeasy）；安装时自己设置账户、语言和地区，以及只装 macOS（Dimerry） |
| [1696108518/UniXNU-liuqin-ipados27](https://github.com/1696108518/UniXNU-liuqin-ipados27) | 同型号平板的移植：12 GB 型号的内存布局 |
| [verssionhack/unixnu-liuqin](https://github.com/verssionhack/unixnu-liuqin) | 同型号平板的移植，参考了它的实机结果 |
| [yzddmr6/onepluspad-2pro-macos](https://github.com/yzddmr6/onepluspad-2pro-macos) | 一加平板 2 Pro 的移植：TurnipMetal 显卡驱动、弹出式屏幕键盘、内存和睡眠的做法，以及在平板上安装和更新的方式。本页的结构也参照它的首页 |
| [yzddmr6/ErhaiStatus](https://github.com/yzddmr6/ErhaiStatus) | 菜单栏状态软件，MiPadTools 就是在它上面改的 |

**`0.4.x` 社区功能融合额外参考与引用**

| 项目 | 用在哪里 |
| --- | --- |
| [fangjiejiee/xiaomi-pad-6pro-2-macos](https://github.com/fangjiejiee/xiaomi-pad-6pro-2-macos) | 本分支直接基于的上游仓库（`0.3.0` 基座：安装器、快充、音频、蓝牙、Wi-Fi、睡眠唤醒与系统主体） |
| [UniXNU/QcomCamera](https://github.com/UniXNU/QcomCamera) | 高通 CAMSS 独立 C11 驱动核心与 Darwin 内核桥接（前后双摄底层框架） |
| [LOBO2874/xnu-liuqin-camera](https://github.com/LOBO2874/xnu-liuqin-camera)、[minsaiwaka/liuqin-camera-macos](https://github.com/minsaiwaka/liuqin-camera-macos) | 小米平板 6 Pro (`liuqin`) 前置 IMX596 + 后置 S5KJN1 摄像头传感器配置与纯内核 Virtual UVC 1.1 参考 |
| [LOBO2874/xnu-liuqin-mic](https://github.com/LOBO2874/xnu-liuqin-mic) | `liuqin` 麦克风与降噪链路参考 |
| [a414339491-source/xiaomi-pad6max-macos](https://github.com/a414339491-source/xiaomi-pad6max-macos) | 同平台 SM8475 小米平板 6 Max (`yudi`) 的 SLPI 传感器、摄像头 ISP/传感器表、120 Hz 与麦克风降噪移植参考 |
| [ClozyA/xiaomi-pad-6pro-2-macos](https://github.com/ClozyA/xiaomi-pad-6pro-2-macos)、[fengyuany857-beep/xiaomi-pad-6pro-2-macos](https://github.com/fengyuany857-beep/xiaomi-pad-6pro-2-macos)、[lyc81944-pixel/xiaomi-pad-6pro-2-macos](https://github.com/lyc81944-pixel/xiaomi-pad-6pro-2-macos) | `xiaomi-pad-6pro-2-macos` 社区分支：120 Hz、SLPI 传感器、GPU/TurnipMetal 调优、触控笔与多项实机适配参考 |
| [QPRS-6/iPadOS18-liuqin](https://github.com/QPRS-6/iPadOS18-liuqin) | 同机型 NT36532 主动笔（小米灵感触控笔 2 代 / WGP）与传感器驱动参数参考 |
| [Xiaomi-SM8475/android_device_xiaomi_liuqin](https://github.com/Xiaomi-SM8475/android_device_xiaomi_liuqin)、[Xiaomi-SM8475/android_device_xiaomi_liuqin-kernel](https://github.com/Xiaomi-SM8475/android_device_xiaomi_liuqin-kernel) | 原厂 `liuqin` (`m81`) 设备树、`PenUtilsService` 与 `qti_battery_charger_main_m81.ko` 磁吸触控笔霍尔/无线充电/电量 PMIC GLINK 协议核对 |
| [liuqin-LAB/proprietary_vendor_xiaomi_liuqin](https://github.com/liuqin-LAB/proprietary_vendor_xiaomi_liuqin)、[LosSantosPro/proprietary_vendor_xiaomi_liuqin](https://github.com/LosSantosPro/proprietary_vendor_xiaomi_liuqin)、[Sickyman678/proprietary_vendor_xiaomi_sm8450-common](https://github.com/Sickyman678/proprietary_vendor_xiaomi_sm8450-common) | `liuqin` SLPI 传感器注册表配置结构参考 |

**引导和驱动**

| 项目 | 用在哪里 |
| --- | --- |
| [UniXNU/uefi-sheng](https://github.com/UniXNU/uefi-sheng)、[Project-Silicium/Mu-Silicium](https://github.com/Project-Silicium/Mu-Silicium)、[tianocore/edk2](https://github.com/tianocore/edk2) | 引导固件 |
| [ShengUfs](https://github.com/UniXNU/ShengUfs)、[QcomDwc3](https://github.com/UniXNU/QcomDwc3)、[ShengHidInput](https://github.com/UniXNU/ShengHidInput)、[ShengNovatekTouch](https://github.com/UniXNU/ShengNovatekTouch)、[SoftwareAES](https://github.com/UniXNU/SoftwareAES) | 存储、USB、输入、触摸和加密 |
| [Ath12kWifi](https://github.com/UniXNU/Ath12kWifi)、[torvalds/linux](https://github.com/torvalds/linux) 的 ath11k | Wi-Fi 和点对点 Wi-Fi |
| [QcaBluetooth](https://github.com/UniXNU/QcaBluetooth)、[daimile2/renoir_xnu_bluethooth](https://github.com/daimile2/renoir_xnu_bluethooth)、[ianchb/sm8550-mainline](https://github.com/ianchb/sm8550-mainline)、[ianchb/debian-sheng](https://github.com/ianchb/debian-sheng)、[bluez/bluez](https://github.com/bluez/bluez) | 蓝牙 |
| [Mesa](https://gitlab.freedesktop.org/mesa/mesa)（Turnip）、[UniXNU/AdrenoMetal](https://github.com/UniXNU/AdrenoMetal)、[llvm/llvm-project](https://github.com/llvm/llvm-project) | 显卡驱动和着色器编译器 |
| [lenzhang/UniXNU-xiaomipad8pro](https://github.com/lenzhang/UniXNU-xiaomipad8pro)、[Droid-VM/UniXNU](https://github.com/Droid-VM-UniXNU/UniXNU)、[Thxsry/unixnu-elden](https://github.com/Thxsry/unixnu-elden) | 显卡驱动里的几个 Mesa 补丁 |
| [yzddmr6/linux-sm8450-liuqin](https://github.com/yzddmr6/linux-sm8450-liuqin)、[yzddmr6/xiaomipad-6pro-mainline](https://github.com/yzddmr6/xiaomipad-6pro-mainline) | 小米平板 6 Pro 的主线 Linux：键盘保护套、扬声器、外接显示器、快充流程和板级资料；安装程序就运行在它的内核上 |
| [linux-apfs/linux-apfs-rw](https://github.com/linux-apfs/linux-apfs-rw) | 安装程序的 `apfs.ko`：在平板上把选好的账户、语言和地区写进新的数据卷 |
| [FFT-infra/QcomXnuUsbDebug](https://github.com/FFT-infra/QcomXnuUsbDebug)、[AsahiLinux/m1n1](https://github.com/AsahiLinux/m1n1) | 经 USB 输出启动日志 |
| [linux-firmware](https://gitlab.com/kernel-firmware/linux-firmware) | 蓝牙固件 |
| [lvgl/lvgl](https://github.com/lvgl/lvgl)、[DaveGamble/cJSON](https://github.com/DaveGamble/cJSON)、[Ubuntu](https://ubuntu.com)、[notofonts/noto-cjk](https://github.com/notofonts/noto-cjk) | 安装程序的界面、工具和字体 |
| [blacktop/ipsw](https://github.com/blacktop/ipsw) | 下载和解开 Apple 的系统文件 |

各部分的来源、提交号和许可写在对应目录的说明里。如果漏了你的项目，请提 Issue 告诉我们。

## 许可

项目主体采用 BSD-2-Clause-Patent（见 [LICENSE](LICENSE)），`drivers/`、`firmware/`、`hal/`、`userland/` 等目录里的组件保留各自的许可和来源说明。仓库不包含、也不分发 Apple 的系统文件；它们由你的平板（或你的 Mac）从 Apple 下载，在本机组装，组装出来的镜像不要发给别人。

## 免责声明

<details>
<summary>构建、安装或使用本项目，即表示你已阅读并同意以下条款（点击展开）</summary>

- 本项目是实验性的，按“现状”提供，不附带任何明示或默示的担保。
- 解锁 Bootloader 和安装第三方系统都有风险，可能丢失全部数据、平板无法启动、失去保修，或带来其他损失。请自己判断能否接受，并在安装前备份。
- 作者和贡献者不对因安装或使用本项目产生的任何损失承担责任，也不提供售后支持。
- 本项目与 Apple、小米、Qualcomm 都没有关联，也没有得到它们的认可。macOS 是 Apple Inc. 的商标。使用 Apple 的软件须遵守它的许可协议，是否符合由你自己确认。

</details>
