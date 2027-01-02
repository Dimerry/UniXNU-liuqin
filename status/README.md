# 菜单栏状态软件 MiPadTools

MiPadTools 在菜单栏显示 CPU、内存、网速和功耗，点开是详细面板。它就是 [ErhaiStatus](https://github.com/yzddmr6/ErhaiStatus)（作者 yzddmr6，BSD-2-Clause-Patent）加上下面这些改动，名字和图标由机主定；作者和原项目地址在“关于”里。这里不带它的源码：

- `profile.json5`：设备配置，说明各项读数从哪个驱动读。本 fork 在 `controls` 中加入自动旋转（`Locked`）、自动亮度（`AutoBrightnessOff`）和刷新率（`RefreshHz`：60/120/144）三个开关，读写 `org.liuqin.rotated`，由 `liuqin-rotated` 读取。
- `0001-battery-class.patch`：改一行，按所有电池服务共有的类 `IOPMPowerSource` 找电池；平板的电池服务不叫 `AppleSmartBattery`。
- `0002-power-draw.patch`：菜单栏和电源卡不用展开就写明“功耗”（整机用电）；插着电源时另外写明“输入”（充电器送进来的）。原来插电时只显示输入。用电池时菜单栏也默认显示功耗。
- `0003-gpu-card.patch`：面板第二行分成左右两张卡，左边 GPU（占用率、曲线、频率、温度），右边网络，和处理器、内存卡一样高；处理器卡的温度放到右边，不再被截断；标题行不显示作者名。设备配置多了一项 `gpu_load`；数据源 `sysctl` 多了 `match`：带一个分组的正则表达式，从文字类的 sysctl 里取数。
- `0004-mipadtools.patch`：名字、标识（`org.unixnu.mipadtools`）和设备配置所在的文件夹。
- `0005-close.patch`：面板右上角加关闭按钮；手指或鼠标点到面板外面（桌面、别的窗口）时面板收起。AppKit 不把落在别的程序里的手指告诉普通的弹出面板，所以和触屏键盘一样用 `+[NSEvent addBackgroundTouchMonitorWithHandler:]`（不公开的接口，系统里没有它时只听鼠标）。它不报落在本程序窗口上的手指，所以点面板自己不会关：27.3 的 BackBoardHIDTouchEventProcessor 跳过收到触摸的那个进程（读代码得知）。2026-12-29 在平板上试过（0.2.3）：关闭按钮和点外面收起都正常。
- `0006-update-mark.patch`：有新版本时，菜单栏图标最前面多一个绿色的更新标记，没有新版本时和原来一样。软件自己去查：登录或唤醒一分钟后查一次，之后每天一次，没查到就每 15 分钟再试。原来只在点开面板时才查。还没有在平板上试过。
- `0007-no-scroll-reverse.patch`：去掉“鼠标反向”和“触控板反向”两个开关，连同只有它们才用的滚动事件监听和辅助功能权限。反向只在软件运行时由它自己做，没有改系统设置，所以以前打开过的人，换到新版本后滚动方向就恢复成系统的；要改方向，用“系统设置”里鼠标、触控板的“自然滚动”。
- `0008-liuqin-power-telemetry.patch`：电源读数带上有效性标记（电量、电压/电流、温度、外接电源、充电状态、整机/输入/电芯功率），无有效读数时显示“不可用”而不是凭旧值或 0 估算；面板另外显示适配器能力，菜单栏和电源卡只显示有效的功耗/输入。
- `0008-never-collapse.patch`：菜单栏放不下时，读数不再被收进“«”。macOS 27 把放不下的图标收到“«”后面，而读数是一整个很宽的图标，一收就全部看不见（[#30](https://github.com/fangjiejiee/xiaomi-pad-6pro-2-macos/issues/30) 很可能就是这样；各项读数的开关本来就默认打开）。现在给它加上 AppKit 自己的“不许收起”标记（`behavior` 的第 6 位，不公开；不认识它的系统照旧）。地方不够时，改由别的图标收进“«”。这是读 27.3 的 AppKit 和 MenuBarAgent 的代码得知的，还没有在平板上试过。
- `0009-keep-in-bar-switch.patch`：面板里“保持唤醒”旁边加一个“菜单栏常驻”开关，默认打开。打开时就是 0008 的做法，读数一直留在菜单栏；关掉时去掉那个标记，由 macOS 决定，放不下就收进“«”。点了马上生效，选择存在偏好设置里，重启后还在；“恢复默认”会把它打开。还没有在平板上试过。
- `0010-compact.patch`：菜单栏的读数默认排成紧凑的两行：处理器在上、内存在下，网速上下行两排，功耗用小字，各项之间也靠得更近，预计比原来窄三分之一左右。四项都打开时，原来的一行会把系统的电池图标挤掉（[#30](https://github.com/fangjiejiee/xiaomi-pad-6pro-2-macos/issues/30)）；软件没有可靠的办法知道菜单栏满没满，所以直接少占地方。面板的“自定义”里可以关掉“紧凑排成两行”，回到原来的样子；打开时“网速样式”固定为双排。还没有编译，也没有在平板上试过。
- `0010-pen-battery.patch`：展开面板后，电源卡多一行“触控笔”：吸在平板侧边时显示电量和“充电中”“已充满”或“未在充电”，取下来以后显示最近一次的电量（“上次 80%”）。开机后笔还没有吸上去过时没有这一行。设备配置多了 `pen_percent` 和 `pen_state`。还没有在平板上试过。
- `0011-pen-buttons.patch`：“更多”菜单多一项“触控笔侧键…”，打开一个小窗口，给上、下两个侧键各选三种动作（靠近屏幕短按、靠近屏幕按住、离开屏幕短按），马上生效，可以恢复默认。软件只保存选择并告诉驱动（`LiuqinStatus` 的 `pen-buttons`），动作由 `package/LiuqinPenActions.h` 做。还没有在平板上试过。
- `0012-remember-switches.patch`：“保持唤醒”的选择现在存进偏好设置，软件或平板重启后自动恢复；原来每次都要重新打开。“恢复默认”会把它关掉。别的选项本来就会保存；控件放在哪里的选择和“恢复默认”现在也立刻写进磁盘，马上重启也不会丢。还没有编译，也没有在平板上试过。
- `0013-refresh-held.patch`：展开“硬件与系统”后，屏幕没有按系统设置里选的 144 Hz 走时，多一行“刷新率”写明原因：“笔取下时用 120，吸回恢复 144”，或“144 没能保持，已退回 120”。平时没有这一行。设备配置多了 `refresh_held`。还没有在平板上试过。
- `0014-pen-tile.patch`：面板里“自动旋转”那一排开关多一个“触控笔侧键”按钮，点了打开 0011 的窗口，不用再去“更多”菜单找；窗口里写明怎么滚动。还没有在平板上试过。
- `AppIcon.svg`、`AppIcon.icns`：图标。其中的苹果和 mi 标分别是 Apple 和小米的商标。
- `org.unixnu.mipadtools.plist`：登录后打开它的启动项。

平板侧的读数由 `package/LiuqinStatus.cpp`（各簇和显卡频率、温度、过热时的限频、重启到 Fastboot、重启进更新页）和 `package/ShengBattery.cpp`（`PowerTelemetryData`：输入、电芯、整机功率）发布。没有人看面板时它们不产生任何工作。

更新：装好的版本号在 `/Library/Application Support/xiaomi-pad-6pro-2-macos/VERSION`，由安装包带来；新版本只看本仓库的 Release（标签是版本号，正文是更新说明），不看 ErhaiStatus 自己的。点“重启并更新”后，内核在电源芯片里留一次性的标记，开机选择页看到它就直接打开更新页。

在 Mac 上构建（取固定提交，打补丁，跑它自己的测试）：

```sh
scripts/build-status-app.sh <输出目录>
```

它随启动镜像上平板：构建镜像时用 `LIUQIN_STATUS_APP` 指出做好的 `MiPadTools.app`（`scripts/build-mac.sh boot` 会自己做这一步），内核每次开机把它写进“应用程序”，设备配置写进 `/Library/Application Support/MiPadTools/`，登录后由启动项打开。菜单里选“退出”后，到下次登录前不会再打开；从“应用程序”里删掉它，下次开机又会出现。
