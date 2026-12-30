<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
[English](README.en.md)

# Liuqin Camera 客户端

AppKit 窗口提供实时帧预览和保存 PNG 到 `~/Pictures`。CLI 支持 `--probe`、`--rear PNG`、`--frames N`；`--frames` 取 N 帧后保存最后一帧。目前只启用后摄 S5KJN1（4080×3060 RAW10，GRBG），没有镜头马达和自动对焦。

客户端依赖 Sm8475CameraUserClient ABI 2。取景采用相机提交帧的速度，不用界面定时器制造重复帧；软件 ISP 逐帧解包整幅 12.5 MP RAW 并降采样到 1280×960 预览，预览帧率受 CPU 处理速度限制。

`--probe` 会启动后摄取一帧，不是只读寄存器探查。内核驱动需要启动参数 `cam=1` 才会发布 `Sm8475Camera` 服务。

```sh
python3 userland/camera/build.py OUTPUT
```

脚本用 `xcrun` 交叉编译 arm64e，输出 `OUTPUT/Applications/LiuqinCamera.app` 与 `OUTPUT/bin/liuqin-camera`，以 ad-hoc 方式签名并带 `org.unixnu.camera.client` entitlement。标准 `desktop` / `bundle` 构建由 `scripts/build-wifi-userspace.py` 调用本脚本，把二者装入 Data addon 并自动把 CodeDirectory 哈希并入启动 TrustCache；无需开发者证书。
App 采用左右分栏的深色界面：左侧 1024×768 实时预览（4:3），右侧 256×768 参数栏（左右 4:1）。参数从上到下为曝光补偿、对比度、饱和度、白阶、黑阶，中文标签在左、滑条居中、数值在右；改动立即作用到预览。默认基准为 saturation 2.17、exposure 0.00 EV、contrast 1.16、black 0、white 255（`Sm8475CameraABI.h` 中定义）。

右侧栏底部中央是圆形快门（中心实心圆 + 细外环），右上角小红点开始/停止录像：录像为 `1920×1080`、H.264 High Profile、20 Mbps、16:9 中央裁切，保存 `.mov` 到 `~/Pictures`；录像时预览顶部居中显示带闪烁红点的计时器。主快门保存 PNG 到 `~/Pictures`。右下角软盘按钮悬停/点击显示说明，点击把当前参数写入 `/Users/Shared/LiuqinCamera/tuning.conf`，作为摄像头默认参数对所有调用摄像头的 App 生效（CLI/CoreMediaIO 扩展在启动取流时读取同一文件，`LiuqinTuningStore.h`）；其左侧是 Reset 按钮，恢复内置默认参数。相机被其他 App 占用时预览区域显示等待提示并自动重试。对比度使用柔和肩部，饱和度后做保持色相/亮度的色域压缩，亮部高饱和区域不再硬裁切。App 图标位于 `Resources/AppIcon.icns` 与 `Resources/Assets.car`，构建时写入 `CFBundleIconFile`/`CFBundleIconName`。
