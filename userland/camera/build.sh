#!/bin/bash
set -euo pipefail
DIR="$(cd "$(dirname "$0")" && pwd)"
OUT="${1:-$DIR/build/LiuqinCamera.app}"
mkdir -p "$OUT/Contents/MacOS"
cat > "$OUT/Contents/Info.plist" << 'PLIST'
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
  <key>CFBundleExecutable</key><string>LiuqinCamera</string>
  <key>CFBundleIdentifier</key><string>org.liuqin.camera</string>
  <key>CFBundleName</key><string>LiuqinCamera</string>
  <key>CFBundlePackageType</key><string>APPL</string>
  <key>CFBundleShortVersionString</key><string>1.0</string>
  <key>LSMinimumSystemVersion</key><string>14.0</string>
</dict>
</plist>
PLIST
clang -fobjc-arc -framework Cocoa -O2 -Wall -Wextra \
  "$DIR/main.m" -o "$OUT/Contents/MacOS/LiuqinCamera"
echo "Built $OUT"
