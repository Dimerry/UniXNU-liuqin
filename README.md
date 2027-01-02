<div align="center">

# 小米平板 6 Pro 运行原生 macOS

小米平板 6 Pro（`liuqin`，骁龙 8+ Gen 1）直接运行 macOS 27：支持高刷新率、前后双摄像头、自动旋转与自动亮度、小米灵感触控笔 2 代、触控 ID、弹出式屏幕键盘、键盘保护套和快充，可以登录 Apple 账户。

不是虚拟机、远程桌面或模拟器：macOS 内核直接运行在平板上。

[![最新版本](https://img.shields.io/github/v/release/Dimerry/UniXNU-liuqin?label=%E6%9C%80%E6%96%B0%E7%89%88%E6%9C%AC)](https://github.com/Dimerry/UniXNU-liuqin/releases/latest) ![macOS](https://img.shields.io/badge/macOS-27.3_beta-lightgrey) ![设备](https://img.shields.io/badge/liuqin-12_GB-orange) [![许可](https://img.shields.io/badge/license-BSD--2--Clause--Patent-blue)](LICENSE)

[移植阶段](#移植阶段) · [本 fork 与来源](#本-fork-与来源) · [支持的机型](#支持的机型) · [安装与更新](#安装与更新) · [注意](#注意) · [鸣谢](#鸣谢)

</div>

> **当前版本：`0.5.29`**，下载：[Release 0.5.29](https://github.com/Dimerry/UniXNU-liuqin/releases/tag/0.5.29)（包含 **12 GB / 8 GB / 16 GB** 配置，兼容华星屏与天马屏）。

## 移植阶段

1. **底层 bring-up（已完成）**：打通启动、显示、触控、存储、USB、电源、音频、Wi‑Fi、蓝牙和睡眠唤醒。
2. **功能补全和测试（当前，`0.5.29`）**：合入上游 `0.5.26`，补齐相机调优、安装器双渠道更新等，并做真机验证和回归测试。
3. **性能优化**：继续优化 GPU/合成器、CPU 调度温控、内存、I/O、外接显示器和续航。
4. **稳定版发布**：完成长期稳定性、多配置兼容和安装更新流程验证后发布。

## 本 fork 与来源

- **上游主线**：[fangjiejiee/xiaomi-pad-6pro-2-macos](https://github.com/fangjiejiee/xiaomi-pad-6pro-2-macos)（当前 `0.5.26`）。
- **本 fork**：[Dimerry/UniXNU-liuqin](https://github.com/Dimerry/UniXNU-liuqin)（当前 `0.5.29`）。
- **0.4.4 社区功能基座**：本 fork 早期的 120 Hz/MiPadTools 开关、双摄 Virtual UVC、SLPI 四向自动旋转与连续自动亮度、小米灵感触控笔 2 代及磁吸充电 HUD、麦克风降噪、GPU/TurnipMetal 与 Core Image 调优，同步自 [paigugaijiao/xiaomi-pad-6pro-2-macos](https://github.com/paigugaijiao/xiaomi-pad-6pro-2-macos) 的 `custom-full-v1`（0.4.4 社区功能融合版）。感谢原作者的整理、移植与实机调优。

本 fork 在上游 `0.5.26` 和上述社区基座之上保留或新增：

- **系统与性能**：合入上游 USB 3.0、60/120/144 Hz 内屏速率、硬件视频编解码、外接显示器 GPU 复制、合成器优化、天气修复和 16 GB 支持。
- **相机**：前置 IMX596 + 后置 S5KJN1，纯内核 Virtual UVC 1.1，后置默认正向无镜像；加入相机调优（CDAF 自动对焦、ISP AE/AWB/LSC）和 Liuqin Camera 调参 App；4:3 预览、竖屏上下布局、录像 16:9 居中裁切与计时器、无方向元数据的 PNG 照片；默认饱和度 1.50、曝光补偿 -0.50 EV。
- **传感器与输入**：SLPI 自动旋转与连续自动亮度；小米灵感触控笔 2 代（悬停、压感、倾斜、侧键与配对、电量与磁吸检测、144 Hz 笔离机时退回 120 Hz），采用上游 `LiuqinPen` 栈。
- **触控 ID**：FPC1264 指纹录入与锁屏解锁（AKS BioUnlock）。
- **8 GB 低位内存**：8 GB + 128 GB 天马屏已实机验证；安装包同时包含 12 GB / 8 GB / 16 GB 配置。
- **音频与状态栏**：麦克风降噪；MiPadTools 菜单栏状态与 60/120 Hz、自动旋转/亮度开关。
- **安装器与更新**：保存本次安装器启动中已连接过的 Wi‑Fi 密码并预填密码页（仅本次启动有效，不写入磁盘，重启后清除）；连上 Wi‑Fi 后提示填写 HTTP 代理（仅本次启动有效，不写入磁盘，重启后失效，留空不启用）；同时检查本 fork 与上游发布渠道；无更新渠道显示“暂无更新”占位；选择上游时提示上游不含本 fork 功能、切回需手动刷 `installer.img`；更新大小以 MB 显示。

**注意**：上游 `fangjiejiee` 不带本 fork 的功能和修复。如果选择了上游版本，之后再更新回本 fork 需要用电脑下载本仓库的 `installer.img`，在 fastboot 下执行 `fastboot boot installer.img` 手动刷入。

逐项支持状态、已知问题和上游说明请见 [上游 README](https://github.com/fangjiejiee/xiaomi-pad-6pro-2-macos#支持状态)；本 fork 的真机记录在 [reports/ram-starts.md](reports/ram-starts.md) 和 [reports/installer-runs.md](reports/installer-runs.md)。

## 支持的机型

| 内存 | 存储 | 屏幕 | 状态 |
| --- | --- | --- | --- |
| 12 GB | 256 GB | 华星屏 | ✅ `0.5.29` 包含；沿用 0.4.11 / 0.4.12 验证基础 |
| 12 GB | 其他容量 | 华星屏 | 🟡 社区适配，安装包包含 |
| 12 GB | 不限 | 天马屏 | 🟡 社区适配，安装包内置天马屏触控固件 |
| 8 GB | 不限 | 天马屏 / 华星屏 | ✅ 安装包包含；8 GB + 128 GB 天马屏已实机验证，其他配置为社区适配 |
| 16 GB | 不限 | 不限 | 🟡 社区适配，尚未有人实机验证；安装包包含，内存表参考 [#40](https://github.com/fangjiejiee/xiaomi-pad-6pro-2-macos/issues/40) |
| 其他内存 / 屏幕 | | | ❌ 安装程序会提示并停止 |

安装程序会自动检测机型；社区适配配置可能功能异常或无法进入系统，安装前请备份并准备小米官方线刷包。0.1.7 及更早的安装包没有机型检测，仅适合 12 GB 华星屏。

## 安装与更新

- **安装**：平板进入 fastboot，连接电脑后执行 `fastboot boot installer.img`（只在内存中运行，不要直接刷分区），之后按平板界面操作。需要 Wi‑Fi 下载约 14 GB 系统文件；先备份数据。账户、密码、双系统、恢复安卓和详细排错见 [docs/INSTALL.md](docs/INSTALL.md)，也可以让 AI 助手按 [docs/AGENT-INSTALL.md](docs/AGENT-INSTALL.md) 引导。
- **更新**：在 MiPadTools 或开机选择页的“安装与更新”里检查更新。更新会同时检查本 fork 与上游两个渠道；选择上游版本前请阅读上面的注意。
- **HTTP 代理**：安装器连上 Wi‑Fi 后会先询问 HTTP 代理，没有代理留空点“确定”即可。
- **Apple 系统更新**：macOS 自带的在线软件更新装不上，请在系统设置里关闭自动更新。
- **自行构建**：见 [docs/BUILD.md](docs/BUILD.md) 和 [docs/SEED-READBACK.md](docs/SEED-READBACK.md)。

## 注意

- 8 GB 低位内存为实验功能，仅在一台 8 GB + 128 GB 天马屏单系统上验证过临时启动；多系统、Android、拔线冷启动、内存压力和长期稳定性尚未完整验证，可能导致崩溃或数据损坏。
- 16 GB 为社区适配，只在电脑上检查过，尚未在真机上安装。
- 触控 ID 已验证录入、匹配和锁屏指纹解锁，其他指纹验证场景未逐一测试；触屏在部分场景仍可能失灵或长按无法保持。
- 锁屏指纹偶发“无反应”：若唤醒后看到 TouchID 提示但按指纹没有任何响应，可能是睡眠/唤醒时遗留认证会话或指纹服务未及时就绪（日志可见 `PM notification timeout (biometrickitd)` 或 `sheng-fpc ... ensure_ready` 失败）。先输入一次密码解锁，通常可立即恢复；若仍异常请重启。
- 扬声器没有保护，请勿长时间大音量播放。
- 相机调参依赖 `kern.liuqin_cam_*` sysctl；Virtual UVC 相机通过系统相机应用（如 Photo Booth）使用。

## 鸣谢

感谢 [UniXNU](https://github.com/UniXNU/UniXNU)、[UniXNU-sheng](https://github.com/UniXNU/UniXNU-sheng)、[uefi-sheng](https://github.com/UniXNU/uefi-sheng)、[fangjiejiee/xiaomi-pad-6pro-2-macos](https://github.com/fangjiejiee/xiaomi-pad-6pro-2-macos)、[paigugaijiao/xiaomi-pad-6pro-2-macos](https://github.com/paigugaijiao/xiaomi-pad-6pro-2-macos)、[yzddmr6/onepluspad-2pro-macos](https://github.com/yzddmr6/onepluspad-2pro-macos)、[yzddmr6/xiaomipad-6pro-mainline](https://github.com/yzddmr6/xiaomipad-6pro-mainline)、[jcs66/UniXNU-liuqin-ipados27](https://github.com/jcs66/UniXNU-liuqin-ipados27)、[1696108518/UniXNU-liuqin-ipados27](https://github.com/1696108518/UniXNU-liuqin-ipados27)、[UniXNU/QcomCamera](https://github.com/UniXNU/QcomCamera)、[LOBO2874/xnu-liuqin-camera](https://github.com/LOBO2874/xnu-liuqin-camera)、[minsaiwaka/liuqin-camera-macos](https://github.com/minsaiwaka/liuqin-camera-macos)、[LOBO2874/xnu-liuqin-mic](https://github.com/LOBO2874/xnu-liuqin-mic)、[QPRS-6/iPadOS18-liuqin](https://github.com/QPRS-6/iPadOS18-liuqin)，以及所有贡献社区适配、测试和代码的作者。

完整的上游鸣谢、组件来源和许可说明见 [上游 README](https://github.com/fangjiejiee/xiaomi-pad-6pro-2-macos#鸣谢) 以及各目录下的来源说明；漏记时欢迎提 Issue 补充。

## 许可与免责声明

项目主体采用 BSD-2-Clause-Patent（见 [LICENSE](LICENSE)）；`drivers/`、`firmware/`、`hal/`、`userland/` 等保留各自许可。本项目是实验性项目，按现状提供，解锁 Bootloader 和安装第三方系统有数据丢失、无法启动等风险，请自行评估并备份；与 Apple、小米、Qualcomm 无关联。
