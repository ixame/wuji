#!/bin/bash
# Builds WujiCheck.ipa (unsigned, arm64, iOS 27.0) next to this script.
set -euo pipefail
cd "$(dirname "$0")"
rm -rf build && mkdir -p build/Payload/WujiCheck.app
APP=build/Payload/WujiCheck.app
xcrun --sdk iphoneos swiftc -module-name WujiCheck -target arm64-apple-ios27.0 -O -parse-as-library -o "$APP/WujiCheck" main.swift 2>/dev/null || \
xcrun --sdk iphoneos swiftc -module-name WujiCheck -target arm64-apple-ios27.0 -O -o "$APP/WujiCheck" main.swift
cat > "$APP/Info.plist" <<PL
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict>
<key>CFBundleIdentifier</key><string>org.wuji.check</string>
<key>CFBundleName</key><string>WujiCheck</string>
<key>CFBundleDisplayName</key><string>WujiCheck</string>
<key>CFBundleExecutable</key><string>WujiCheck</string>
<key>CFBundlePackageType</key><string>APPL</string>
<key>CFBundleShortVersionString</key><string>1.0</string>
<key>CFBundleVersion</key><string>1</string>
<key>CFBundleInfoDictionaryVersion</key><string>6.0</string>
<key>CFBundleSupportedPlatforms</key><array><string>iPhoneOS</string></array>
<key>MinimumOSVersion</key><string>27.0</string>
<key>UIDeviceFamily</key><array><integer>1</integer><integer>2</integer></array>
<key>UIRequiredDeviceCapabilities</key><array><string>arm64</string></array>
<key>UILaunchScreen</key><dict/>
<key>UIApplicationSceneManifest</key><dict><key>UIApplicationSupportsMultipleScenes</key><false/><key>UISceneConfigurations</key><dict><key>UIWindowSceneSessionRoleApplication</key><array><dict><key>UISceneConfigurationName</key><string>Default</string><key>UISceneDelegateClassName</key><string>WujiCheck.SceneDelegate</string></dict></array></dict></dict>
<key>UISupportedInterfaceOrientations~ipad</key><array><string>UIInterfaceOrientationPortrait</string><string>UIInterfaceOrientationLandscapeLeft</string><string>UIInterfaceOrientationLandscapeRight</string><string>UIInterfaceOrientationPortraitUpsideDown</string></array>
<key>DTPlatformName</key><string>iphoneos</string>
<key>DTSDKName</key><string>iphoneos27.2</string>
</dict></plist>
PL
printf 'APPL????' > "$APP/PkgInfo"
(cd build && rm -f ../WujiCheck.ipa && zip -qr ../WujiCheck.ipa Payload)
ls -la WujiCheck.ipa; file "$APP/WujiCheck"; codesign -dv "$APP/WujiCheck" 2>&1 | head -2 || true
