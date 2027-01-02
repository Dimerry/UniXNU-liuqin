> 这是给开发者看的。想装到平板上请看[安装说明](INSTALL.md)，不需要构建任何东西。

[在 Mac 上构建](#在-mac-上构建) · [做安装包](#做安装包) · [开发时从 Mac 启动](#开发时从-mac-启动) · [板级配置](#板级配置) · [仓库结构](#仓库结构) · [手动流程](#手动流程)

# 在 Mac 上构建

需要 Apple 芯片的 Mac、完整的 Xcode（只有命令行工具不够）和约 120 GB 可用空间。所有东西都放在一个文件夹里，下面用 `~/mipad`。先选好 Xcode（`xcode-select -p` 应显示 Xcode 里的路径，不是 `/Library/Developer/CommandLineTools`），然后：

```sh
mkdir -p ~/mipad && cd ~/mipad
git clone https://github.com/fangjiejiee/xiaomi-pad-6pro-2-macos source
cd source
```

一步一步运行，每一步最后都会显示 `STEP … DONE`；没有显示就是没成功，不要往下做。中断了可以重跑同一步。

| 命令 | 做什么 |
| --- | --- |
| `scripts/build-mac.sh tools` | 把编译工具装进 `~/mipad/tools`，不动系统里的东西，约 2 GB |
| `scripts/build-mac.sh sources` | 取 UniXNU 和 uefi-sheng 的固定版本 |
| `scripts/build-mac.sh images` | 从 Apple 下载 macOS 27.3（26C5035r）的系统文件并解密，约 14 GB |
| `scripts/build-mac.sh driver` | 编译显卡驱动 |
| `scripts/build-mac.sh system` | 做系统镜像 `first-start/userdata-root.simg` 和它的校验表，约 17 GB |
| `scripts/build-mac.sh pack 0.1.5` | 做安装包里和 macOS 有关的部分 `pack/0.1.5`（默认 8 GB + 128 GB 天马屏） |
| `LIUQIN_RAM_GB=12 scripts/build-mac.sh pack 0.1.5` | 可选，在上一步之后：把 12 GB 内存的版本加进同一个 `pack/0.1.5`，见[别的机型](#别的机型) |
| `scripts/build-mac.sh account` | 只有从 Mac 启动才要：平板的账户，默认 `admin` / `admin`，想自己定就用 `account custom` |
| `scripts/build-mac.sh boot 名字` | 只有从 Mac 启动才要：启动镜像 `first-start/boot-名字.img` |

`pack`（第一次）和 `account` 会问**这台 Mac** 的管理员密码，请在“终端”里自己运行。

`first-start/`、`seed-backup/` 和 `pack/base/` 含有 Apple 的文件和账户，不要发给别人，也不要上传。

# 做安装包

`installer.img` 分两步做。第一步在 Mac 上，就是上面的 `pack`。它的结果里没有 Apple 的系统和内核：系统由平板自己从 Apple 下载，启动部分只存了和 Apple 内核的差别。它里面有编译好的 XNU 内核扩展、驱动和一个空的数据卷模板。

第二步在 Linux 上（x86-64 或 arm64），把它和安装环境放到一起。需要 Python 3.11 以上和 `fontTools`、`gcc-aarch64-linux-gnu`、`clang`、`lld`、`llvm`、`device-tree-compiler`、`zstd`、`dpkg`：

```sh
python3 scripts/build-installer.py --pack pack/0.1.5 --edk2 UniXNU/out/feeds/mu_basecore-8f10084c installer.img
```

**开发时不用第二步。** 有一份以前做好的 `installer.img` 时，在做 `pack` 的那台 Mac 上就能拼出新的，不下载、不编译，镜像也不用离开 Mac：

```sh
python3 scripts/build-installer.py --pack pack/0.1.5 --linux-of 以前的/installer.img installer.img
fastboot boot installer.img
```

Linux、触屏界面和选择页取自以前的镜像，安装程序自己的 Python 文件取自本仓库。触屏界面、选择页或 `installer/inputs.toml` 改过以后它会停下，那时要按下面的办法重新做一次（以前的镜像是 0.1.9 或更早的，里面没有记录，只会提醒）。

在 Linux 上从头做时，它下载 `installer/inputs.toml` 里固定的文件并核对 SHA-256：Linux 内核、设备树和固件来自 [小米平板 6 Pro 的 Ubuntu 项目](https://github.com/yzddmr6/xiaomipad-6pro-mainline)的 `installer.img`，Python、OpenSSL 和 Wi‑Fi 工具来自 Ubuntu，界面用 LVGL。得到 `installer.img` 和 `installer.json`，两个文件一起放进 Release，平板上的“检查更新”找的就是它们。Release 的标签就是版本号，正文写更新了什么：MiPadTools 按标签判断有没有新版本，把正文当更新说明显示。`--changes "一两句话"` 写进 `installer.json`，显示在更新页上。

### 版本号

三个数字，`大版本.推送版本.刷写测试版本`：

| 数字 | 什么时候变 |
| --- | --- |
| 第一个，大版本 | 只在项目作者说的时候 |
| 第二个，推送版本 | 推送并发布以后，下一轮开发加一，第三个数字回到 0 |
| 第三个，刷写测试版本 | 每做一个刷到平板上试的镜像加一 |

决定发布时，不另外编号：Release 的标签就是通过测试的那个镜像的版本号。比如 0.1.x 这一轮发布以后，开发从 0.2.0 开始，试 0.2.1、0.2.2……，其中哪个决定发布，就发布哪个。测试版不上传。

三个数字逐个按大小比较，0.1.20 比 0.1.9 新，0.2.0 比 0.1.20 新；平板上的“检查更新”（`installer/tablet/setup.py` 的 `number_of`）和 MiPadTools（`ErhaiVersion.h`）都是这样比的，所以版本号只能是三个数字，不带字母。

各部分在哪里：

| 路径 | 内容 |
| --- | --- |
| `firmware/StartStage/` | 开机选择页。它是启动分区里最先运行的代码，决定进 macOS、安卓还是安装程序 |
| `installer/tablet/` | 平板上的安装程序：分区表、从 Apple 下载和解密、核对、数据卷、启动镜像、Wi‑Fi |
| `installer/tablet/model.py` | 检测内存、存储和屏幕，判断安装包里有没有这台平板的版本，哪些算社区适配 |
| `installer/tablet/seedcfg.py` | 把选好的账户、语言和地区写进新的数据卷；选默认的就原样用安装包里的 |
| `installer/ui/` | 触屏界面 |
| `installer/apfs.ko` | 安装程序的 Linux 用来挂载数据卷的内核模块，来源和重新编译的办法见[下面](#重新编译-apfsko) |
| `installer/init`、`installer/inputs.toml` | 安装环境的第一个程序、外部文件的版本和校验值 |
| `scripts/start_image.py` | 把选择页、macOS、安卓和安装程序放进一个启动镜像，也能从里面取回安卓的镜像 |

数据卷模板（Mac 上的 `pack/seed`）现在带着简体中文、中国大陆和上海时区。沿用以前的模板也能装，只是选默认设置时也要在平板上现写一次；把 `pack/seed` 移走，再做一次 `pack` 就有了。更新不用模板，已经装好的平板不受影响。

### 重新编译 apfs.ko

仓库里的 `installer/apfs.ko` 是 [@Dimerry](https://github.com/Dimerry) 编译的 [linux-apfs-rw](https://github.com/linux-apfs/linux-apfs-rw)（GPL-2.0）提交 `03187127`，加上 `installer/patches/linux-apfs-rw-empty-free-queue.patch`。它只能装进安装程序现在的内核 `6.17.0-rc1-liuqin-next20261112b-gc25f056e0c20`，换内核就要重新编译。用同一版 GCC（Ubuntu 15.2.0-16ubuntu1）从源码再编译过一次，代码、数据和重定位都一样，不同的只有版本字符串和一个源文件路径。

内核源码是 [yzddmr6/linux-sm8450-liuqin](https://github.com/yzddmr6/linux-sm8450-liuqin) 的 `c25f056e0c20`，配置藏在内核自己里面（`scripts/extract-ikconfig`）：

```sh
export ARCH=arm64 CROSS_COMPILE=aarch64-linux-gnu-
cp 安装程序内核的配置 linux/.config
make -C linux olddefconfig modules_prepare
git -C linux-apfs-rw apply "$PWD"/installer/patches/linux-apfs-rw-empty-free-queue.patch
(cd linux-apfs-rw && ./genver.sh)
make -C linux M=$PWD/linux-apfs-rw KBUILD_MODPOST_WARN=1 modules
aarch64-linux-gnu-strip --strip-debug linux-apfs-rw/apfs.ko
```

检查，改了上面任何一样都要跑：

| 命令 | 查什么 |
| --- | --- |
| `scripts/check-installer.py --core UniXNU --seed pack/0.1.5/seed` | 各种内存、存储和屏幕的检测与拒绝，两种内存的版本放在一个安装包里；分区表（含损坏的和不认识的）、断线续传、文件损坏、每一种大小的数据卷；用内核自己的代码读结果 |
| `scripts/check-start-stage.py`、`scripts/check-start-menu.py`、`scripts/check-start-touch.py` | 选择页在 QEMU 里用按键和触摸启动三种系统，按键和手指的各种顺序，触摸芯片的模型收到完整固件并报出手指的位置 |
| `scripts/check-cpu-levels.py`、`scripts/check-gpu-levels.py`、`scripts/check-heat-limit.py` | 处理器、三级缓存、显卡的升降频规则和过热限频。前两个在寄存器和负载的模型上跑真正的调频代码；电压是假设的，省多少电要在平板上量（`scripts/compare-sched.sh`） |
| `scripts/check-gpu-llcc.py` | 系统缓存给显卡和处理器各分一块的步骤，在寄存器模型上跑。默认不开：启动参数 `gpu-llcc=1` 只开显卡那块，`2` 只开处理器那块，`3` 两块都开；有没有生效看 `kern.unixnu_disp_diag` 里的 `[gpu llcc]` 一行 |
| `scripts/check-video.py` | 硬件编解码：时钟和内存映射在寄存器模型上运行；QcomIris 自己的全部测试按这颗芯片的设置再跑一遍，包括 2880×1800 的编码。第一次会下载固定版本的源码 |
| `scripts/check-copy-wait.py` | 内屏上由处理器复制的画面（分辨率和屏幕不同时）：显卡画完才复制，最多等 0.25 秒，不影响显卡自己的复制 |
| `scripts/check-als.py` | 自动亮度控制器的光线曲线、平滑、提交与重试、阈值和重新启用时的贴合 |
| `scripts/check-panel-rate.py` | 内屏的刷新率：在模型上量出 60、90、120、144 Hz（量的时候被打断也不会认错），显示没有供电时不碰寄存器；切到 144 Hz 和各种出错时退回 120 Hz（接口、链路和时钟的模型）；在系统设置里换刷新率时驱动做什么 |
| `scripts/check-sheng-dp-host.py`、`scripts/check-sheng-dp-pipe-host.py` | 外接显示器：EDID、时序、链路参数和各处接线；显示控制器的寄存器模型拒绝 SM8475 没有的地址，并确认不碰内屏在用的部分 |
| `scripts/check-installer-vm.py installer.img …` | 整个 `installer.img` 在一台虚拟平板里：别的内存和屏幕会被拒绝或标成社区适配（`--memory 8 --panel tm` 换一台虚拟平板走完全部步骤）；点触屏安装、中途断电、继续、从选择页进安装程序、联网更新、恢复安卓；`install-single look-single restore-single` 是 0 GB 的单系统。约 8 分钟 |

# 开发时从 Mac 启动

改内核或驱动时，不必每次写启动分区：`fastboot boot first-start/boot-名字.img` 只在内存里运行。它要求平板上已经有一份系统。两种情况：

- 用安装程序装好的平板：数据卷和安装时的账户文件对应，另做的启动镜像认不出原来的数据。**不能直接混用**，要先[读回平板上的数据种子](SEED-READBACK.md)，用它来构建。
- 全部从 Mac 装：`fastboot flash userdata first-start/userdata-root.simg` 把系统写进 `userdata`（清空平板），用加了 `data-reset=1` 的镜像启动**一次**，之后用不加它的。`seed-backup/` 一直留着，换一份就等于重装。

启动日志经 USB 传到 Mac：

```sh
tools/env/bin/python3 source/scripts/liuqin-usb-log.py --output start.log --seconds 600
```

日志里有附近的网络名和蓝牙设备，公开之前请先删掉。

# 板级配置

本仓库是 [UniXNU](https://github.com/UniXNU/UniXNU) 的一个设备仓库（Format 2），从 [Dimerry/UniXNU-liuqin](https://github.com/Dimerry/UniXNU-liuqin) `9b65699` 开始；默认构建为 8 GB + 128 GB 天马屏，12 GB + 256 GB 华星屏和 16 GB 仍作为变体保留。系统是 macOS 27.3 测试版（`26C5035r`，arm64e）。各项功能的状态在[首页](../README.md#支持状态)，逐次启动的记录在 [reports/ram-starts.md](../reports/ram-starts.md)，每一部分的依据和限制在 `porting.toml`。

## 别的机型

三样东西不同，办法也不同：

| 不同在 | 怎么处理 |
| --- | --- |
| 屏幕（华星、天马） | 触摸固件不一样，用错会左右颠倒。安装包里两份都有，安装程序按检测到的屏幕写进开机选择页、安装环境的设备树和内核参数（`touch-fw=`）。不用另外构建 |
| 存储 | 安装程序按实际容量划分区、选数据卷的大小。不用另外构建 |
| 内存（12 GB、8 GB、16 GB） | 引导固件的内存表和内核的内存窗口是编译进去的，所以每种内存要构建一次，放进同一个安装包 |

默认先构建 8 GB；带 12 GB、16 GB 版本的安装包，再各加一次：

```sh
scripts/build-mac.sh pack 0.1.5
LIUQIN_RAM_GB=12 scripts/build-mac.sh pack 0.1.5
LIUQIN_RAM_GB=16 scripts/build-mac.sh pack 0.1.5
```

后两条把 12 GB、16 GB 版本作为和 8 GB 版本的差别存进 `pack/0.1.5/memory-12/` 和 `memory-16/`，安装包每种大约多几 MB。只做第一条也可以，别的内存的平板会看到“没有适合这台平板的版本”。支持哪些机型写在 `installer.json` 的 `models` 里，平板检查更新时先看它再下载。

`boot` 和 `system` 默认构建 8 GB + 128 GB 天马屏镜像；`scripts/package.sh` 的 `--ram 8gb` 是同一件事。它在 `build/liuqin-device-8gb` 生成一个临时设备目录，合并 `variants/8gb.toml`（`touch-fw=1`、128 GB `userdata`、`data_gib=80`、4 GiB owned window）和 `variants/8gb/MemoryMapLib.c`，仓库里基础的 `board.toml` 仍是 12 GB 参考配置。`LIUQIN_RAM_GB=12` 选择 12 GB 参考配置。对应的检查默认也是 8 GB：`python3 scripts/check-low-memory.py`，或 `LIUQIN_RAM_GB=12 python3 scripts/check-low-memory.py`。

8 GB 的内存表来自 [#6](https://github.com/fangjiejiee/xiaomi-pad-6pro-2-macos/pull/6)，跟着一台 8 GB 平板的 Bootloader 给出的内存节点走；[#10](https://github.com/fangjiejiee/xiaomi-pad-6pro-2-macos/pull/10) 的另一份没有采用。天马屏在安装时换固件的做法来自 [#8](https://github.com/fangjiejiee/xiaomi-pad-6pro-2-macos/pull/8)。这些都没有在项目自己的平板上试过。

8 GB 各种屏幕和存储容量共用一份内存表。在原有 8 MiB 预留之外，再保留 `[0x837C00000, 0x83AF00000)` 和 `[0x83B500000, 0x83D300000)`，少交给系统 81 MiB。一台 8 GB + 128 GB 华星屏平板在第一段的 `0x839700000` 发生异常，见[社区实测](../reports/ram-starts.md#8-gb-华星屏社区实测)。两段都要留：[#20](https://github.com/fangjiejiee/xiaomi-pad-6pro-2-macos/pull/20) 里读出的同一台平板的内存节点缺 `[0x839700000, 0x839D00000)` 和 `[0x83BB00000, 0x840000000)`，后一处从第二段中间开始。一台 8 GB + 128 GB 天马屏平板（HyperOS 3.0.7）的内存节点和它完全一样。Bootloader 不报的位置每个系统版本不同，所以从 `0x837400000` 到 `0x840000000` 整段都不用。`scripts/check-liuqin.py` 检查这完整 140 MiB 保留区。12 GB 的内存表不变。

**本地实验布局（基于 PR #20）：** 低于 4 GiB 的五段原始合计 1,055 MiB，其中 `0xF4000000` 起 64 MiB 留给外接显示器的两块缓冲区，实际交给系统的为 991 MiB；涉及原 PIL、OEM VM 和 MTE 预留。仅在上述一台 8 GB + 128 GB 华星屏平板上验证过启动。尚未排除固件或 DMA 占用，冲突可能造成崩溃或数据损坏；不要据此推断天马屏或其他容量也安全。`LIUQIN_RAM_GB=8 python3 scripts/check-low-memory.py` 检查原始描述符边界、扣除板级预留后的范围和驱动源码中的固定地址；`LIUQIN_RAM_GB=12` 应为 1,065 MiB。静态检查无法判定运行时内存归属。

16 GB 的内存表（`variants/16gb/MemoryMapLib.c`）按一台 16 GB + 512 GB 华星屏平板的 `/proc/iomem` 写成（[#40](https://github.com/fangjiejiee/xiaomi-pad-6pro-2-macos/issues/40)），没有在平板上试过。低位和 12 GB 的一样；高位到 `0xB80000000`，共 14 GiB。这台平板的安卓没有把 `[0x835300000, 0x835900000)` 和 `[0x837700000, 0x840000000)` 列成内存。Bootloader 不报的位置每个系统版本不同，所以从 `0x834000000` 到 `0x840000000` 整段都不用，共 192 MiB。和 12 GB 的区别只有内存，所以 `LIUQIN_RAM_GB=16` 只用来做安装包：`boot` 和 `system` 会按 256 GB 的存储去做。

## 默认配置

主要的值在 `board.toml`：

| 项目 | 值 | 来源 |
| --- | --- | --- |
| UniXNU 核心、uefi-sheng | 固定 `733ec93`、`f8cd578` | 核心之后的 `main` 与 `patches/unixnu/0004` 冲突 |
| 内存布局 | `owned_memory_size = 0x180000000`，高位 `0x800000000` 起归内核；低位 2 GiB 里空闲的部分经 `owned_memory_outside_reserved` 排除后也交给系统；其中 `0xF4000000` 起的 64 MiB 留给外接显示器的两块缓冲区（`package/ShengExternalDisplay.cpp`）；8 GB 的内存表本来就不用这一段，驱动先逐 MiB 写读一遍，确认是内存才用。系统看到 10.98 GiB | 本机 `/proc/iomem`；[1696108518/UniXNU-liuqin-ipados27](https://github.com/1696108518/UniXNU-liuqin-ipados27) 的 12 GB 真机 |
| 从 Mac 装时的 `userdata` | `first_lba = 2758144`、`last_lba = 61731834`、`lba_bytes = 4096`（256 GB 机型） | 本机只读实测（`sda35`，241,556,238,336 字节）。用 `installer.img` 装时，分区由平板上的安装程序按实际容量划 |
| Data 卷 | `data_gib = 200`（从 Mac 装）；安装包里按分区大小选，24 到 480 GiB | |
| 触摸固件 | `touch-fw=0`，华星屏 | 本机面板 `mdss_dsi_m81_42_02_0b`；天马屏（`m81_36_02_0a`）要用 `touch-fw=1`，安装程序会换 |
| 页大小 | CPU 16 KiB，显卡 4 KiB；`liuqin_macos_4k_defconfig` 是 4 KiB 的备用配置，没有在平板上试过 | |
| 存储、USB、触摸驱动的芯片参数 | SM8475 / 1800×2880 | 官方驱动写的是平板 6S Pro（SM8550）的值。存储、USB 取自 [jcs66/UniXNU-liuqin-ipados27](https://github.com/jcs66/UniXNU-liuqin-ipados27)（同型号真机）；`scripts/check-liuqin.py` 会拦截改回去的情况 |
| 显卡驱动 | `gpu_backend = "m2v"` 是退路；镜像里另带 TurnipMetal，启动参数 `gpu-turnip=1` 时用它。`scripts/build-mac.sh` 编译过显卡驱动就会加上这个参数，第 21 次启动起一直在用 | 移植自 [yzddmr6/onepluspad-2pro-macos](https://github.com/yzddmr6/onepluspad-2pro-macos) |
| 画面 | 每帧由显卡转 90 度后显示（`dpu-scanout=0`、`fb-gpu=1`）。启动时量出屏幕真实的刷新率（启动程序留下的，应为 120 Hz），系统设置里可选 60 Hz 和这个值；时序寄存器和原厂 120 Hz 完全一致时还能选 144 Hz，这时才真正改屏幕的时序。`vsync=120` 是第一次用的值，`panel-144=0` 去掉 144 | 原厂设备树 `m81_42_02_0b`、`m81_36_02_0a`：默认 120 Hz；144 Hz 的时序取自原厂驱动，见 `package/LiuqinPanelRate.h` |
| 设备编号 | `unique_chip_id = "required"`。安装程序按每台平板自己的序列号算出一个；从 Mac 启动时 `build-mac.sh boot` 第一次随机生成，存在 `seed-backup/chip-id`，以后一直用它 | 不要提交，也不要用公开的默认值 `00000001`：用它的机器硬件 UUID 都一样 |
| 启动镜像 | 头部 v4，不超过 192 MiB（启动分区的大小） | |
| 内核参数 | 总长不能超过 1000 字节；新行为尽量写成代码里的默认值（`package/BootWatchdogPolicy.c`） | |

# 仓库结构

| 路径 | 内容 |
| --- | --- |
| `board.toml`、`feeds.toml`、`unixnu.lock` | 板级配置、SoC 源、依赖的固定版本 |
| `configs/` | `liuqin_macos_defconfig`（默认）、`liuqin_macos_4k_defconfig`、Wi-Fi 的配置 |
| `dts/`、`soc/sm8475/` | 设备树；SM8475 的公共配置和 XNU 补丁 |
| `drivers/` | 驱动源码：`ShengUfs`、`ShengNovatekTouch`、`ShengHidInput`、`QcomDwc3`、`QcaBluetooth`、`SoftwareAES` 来自官方；`LiuqinAdreno` 启动显卡，`LiuqinGpu` 是 TurnipMetal 的内核部分，`LiuqinWifi` 是 QCA6490 和 ath11k 的接口，`QcomXnuUsbDebug` 是 USB 日志串口，`IONetworkingFamily` 是 Apple 公开的头文件 |
| `package/` | 编进内核的板级代码：启动日志、存储、电池、温度、睡眠、键盘保护套、音频、Wi-Fi 接口、开机画面等 |
| `userland/` | 平板上运行的程序：TurnipMetal 显卡驱动（`metal/`）、屏幕键盘（`osk/`）、触控笔配对（`pen/`） |
| `status/` | 菜单栏软件 MiPadTools：对 ErhaiStatus 的补丁、图标、设备配置和登录启动项 |
| `firmware/` | 开机选择页（`StartStage/`）、`uefi-sheng` 的覆盖文件、触摸固件、蓝牙固件清单 |
| `installer/` | 平板上的安装程序，见[做安装包](#做安装包) |
| `hal/` | macOS 音频服务插件 |
| `patches/` | 对 UniXNU 核心（`unixnu/`）、XNU 内核（`xnu/`、`xnu-12377/`）、显示（`gopframebuffer/`）、备用显卡驱动（`adrenometal/`）和引导（`darwinboot/`）的补丁 |
| `scripts/` | `build-mac.sh` 从零构建，`package.sh` 做启动镜像，`build-installer.py` 做安装包，`check-*.py` 是各部分的检查，其余由它们调用 |
| `reports/` | 每次启动的记录、和一加平板项目的对照；另有三份上游早期 iPadOS 的历史记录 |
| `docs/` | 安装说明、给 AI 助手的规则、本页和图片 |
| `porting.toml` | 13 个部分的实现、依据、限制和证据。改了哪一部分的代码就要更新它 |
| `.github/workflows/` | `porting-record.yml` 每次推送检查 `porting.toml`；`macos-lab.yml` 手动在 GitHub 的 macOS 机器上构建（收费），还没有运行过 |

# 手动流程

平时用 `scripts/build-mac.sh` 就够了。要单独跑某一步，在 UniXNU 的检出目录里按顺序执行，`UNIXNU_DEVICE` 指向本仓库，`UNIXNU_UEFI` 指向 `uefi-sheng`。需要 Python 3.13；其他工具由 `scripts/build-mac.sh tools` 装好。

```sh
export UNIXNU_DEVICE=/path/to/source UNIXNU_UEFI=/path/to/uefi-sheng
export UNIXNU_IPSW_BUILD=26C5035r UNIXNU_XNU_TARGET=macosx

./unixnu defconfig liuqin_macos_defconfig -D "$UNIXNU_DEVICE" --os macos-27
./unixnu fetch -D "$UNIXNU_DEVICE"
./unixnu status --json -D "$UNIXNU_DEVICE"
./unixnu build kernel -D "$UNIXNU_DEVICE"
python3 "$UNIXNU_DEVICE/scripts/prepare-macos-install.py" --page-size 16k
./unixnu build package -D "$UNIXNU_DEVICE"
./unixnu build firmware -D "$UNIXNU_DEVICE" --uefi "$UNIXNU_UEFI"
python3 "$UNIXNU_DEVICE/scripts/build-userdata-macos.py" --page-size 16k
./unixnu build payload -D "$UNIXNU_DEVICE" --uefi "$UNIXNU_UEFI" --unique-chip-id "$ID" --data-ramdisk "$SEED"
./unixnu bootimg -D "$UNIXNU_DEVICE" --uefi "$UNIXNU_UEFI"
```

- 第一步之前要给 UniXNU 打上 `patches/` 里 `unixnu/`、`adrenometal/`、`gopframebuffer/`、`applekeystorestate/`、`armdtplatform/`、`darwinboot/` 的补丁。`scripts/package.sh` 会自己打，已经打过的跳过；改了一个打过的补丁，要先把旧的撤掉。
- `prepare-macos-install.py` 给三个系统镜像算出完整的块哈希表，和 `scripts/policies/macos-27.3-26C5035r/` 里的签名策略核对；`build-userdata-macos.py` 把系统和哈希表做成一个镜像。平板读每一块时都按它校验，没有跳过校验的路径。
- 没有选用的上游模块（指纹、面板电源等）由 `scripts/gen-liuqin-weak-defaults.py` 在构建时补上空的默认实现。
- 数据卷模板、设备编号和所有构建产物都只留在本机，不提交。

# 许可与来源

项目主体采用 BSD-2-Clause-Patent（见 [LICENSE](../LICENSE)）。`drivers/`、`firmware/`、`hal/`、`userland/` 里的组件保留各自的许可和来源说明；上游版本见 `unixnu.lock` 和 `feeds.toml`，参考过的项目见[首页的鸣谢](../README.md#鸣谢)。
