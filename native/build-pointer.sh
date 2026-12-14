#!/bin/bash
set -eu
cd "$(dirname "$0")"
bundle=${MONITOR_POINTER_BUNDLE:-"$HOME/Applications/Extended Monitor Pointer.app"}
mkdir -p "$bundle/Contents/MacOS"
clang -fobjc-arc -Wall -O2 -mmacosx-version-min=13.0 -framework AppKit -framework CoreGraphics \
  -framework ServiceManagement pointer.m -o "$bundle/Contents/MacOS/MonitorPointer"
cat >"$bundle/Contents/Info.plist" <<'PLIST'
<?xml version="1.0" encoding="UTF-8"?>
<plist version="1.0"><dict>
<key>CFBundleIdentifier</key><string>local.omarchy.ExtendedMonitorPointer</string>
<key>CFBundleExecutable</key><string>MonitorPointer</string>
<key>CFBundleName</key><string>Extended Monitor Pointer</string>
<key>CFBundlePackageType</key><string>APPL</string>
<key>CFBundleVersion</key><string>2</string>
<key>CFBundleShortVersionString</key><string>0.1.0</string>
<key>LSMinimumSystemVersion</key><string>13.0</string>
<key>LSUIElement</key><true/>
</dict></plist>
PLIST
codesign -s - -f "$bundle"
codesign --verify --strict "$bundle"
