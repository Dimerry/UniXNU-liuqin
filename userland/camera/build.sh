#!/bin/bash
# Build and ad-hoc sign LiuqinCamera.app into OUTPUT/Applications for the Data addon.
# Usage: build.sh OUTPUT   (LIUQIN_VERSION, LIUQIN_CAMERA_TARGET and UNIXNU_PAGE_SIZE are optional)
set -euo pipefail
DIR="$(cd "$(dirname "$0")" && pwd)"
OUT="${1:-$DIR/build}"
APP="$OUT/Applications/LiuqinCamera.app"
TARGET="${LIUQIN_CAMERA_TARGET:-arm64e-apple-macos27.0}"
PAGE_SIZE="${UNIXNU_PAGE_SIZE:-16384}"
VERSION="${LIUQIN_VERSION:-1.0}"
SDK="$(xcrun --sdk macosx --show-sdk-path)"

rm -rf "$APP"
mkdir -p "$APP/Contents/MacOS"
cat > "$APP/Contents/Info.plist" <<PLIST
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
  <key>CFBundleDevelopmentRegion</key><string>en</string>
  <key>CFBundleDisplayName</key><string>Liuqin Camera</string>
  <key>CFBundleExecutable</key><string>LiuqinCamera</string>
  <key>CFBundleIdentifier</key><string>org.liuqin.camera</string>
  <key>CFBundleInfoDictionaryVersion</key><string>6.0</string>
  <key>CFBundleName</key><string>LiuqinCamera</string>
  <key>CFBundlePackageType</key><string>APPL</string>
  <key>CFBundleShortVersionString</key><string>$VERSION</string>
  <key>CFBundleVersion</key><string>$VERSION</string>
  <key>LSMinimumSystemVersion</key><string>27.0</string>
  <key>NSHighResolutionCapable</key><true/>
</dict>
</plist>
PLIST

xcrun --sdk macosx clang -target "$TARGET" -isysroot "$SDK" -O3 -Wall -Wextra -Werror \
  -fobjc-arc -fblocks \
  "$DIR/main.m" -o "$APP/Contents/MacOS/LiuqinCamera" \
  -framework Cocoa -framework Foundation

chmod 755 "$APP/Contents/MacOS/LiuqinCamera"
codesign --force --sign - --pagesize "$PAGE_SIZE" --identifier org.liuqin.camera "$APP"
codesign --verify --strict "$APP"
echo "Built $APP"
