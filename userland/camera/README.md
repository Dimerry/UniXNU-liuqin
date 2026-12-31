<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
[English](README.en.md)

# Liuqin Camera 客户端

LiuqinCamera.app 提供实时预览、点击对焦、拍照、录像和白平衡/曝光/色彩调节；`liuqin-camera` CLI 支持 `--probe`、`--rear PNG`、`--frames N` 和 `--lens 0..1023`。后摄 S5KJN1（4080×3060 RAW10 GRBG）配 GT9764 自动对焦马达，需要启动参数 `cam=1`。

界面左侧为 4:3 预览，右侧为白平衡/红绿、曝光、对比度、饱和度、白阶/黑阶、翻转、快门和录像控件，支持全屏。参数可保存到 `/Users/Shared/LiuqinCamera/tuning.conf`，供 App、CLI 和 CoreMediaIO 扩展共享；录像为 1920×1080 H.264，保存到 `~/Pictures`。

```sh
python3 userland/camera/build.py OUTPUT
```

脚本用 `xcrun` 交叉编译 arm64e 并 ad-hoc 签名，输出 `OUTPUT/Applications/LiuqinCamera.app` 和 `OUTPUT/bin/liuqin-camera`；`scripts/build-wifi-userspace.py` 会把它装入 Data addon 并加入 TrustCache。
