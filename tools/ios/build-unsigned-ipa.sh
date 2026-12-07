#!/bin/bash
# Build from source on macOS. A fresh bundle keeps local signing products out of the release.
set -euo pipefail
cd "$(dirname "$0")/../.."
xcrun --sdk iphoneos --show-sdk-path >/dev/null
workspace=$(cd .. && pwd -P)
out="$workspace/build/iphoneos"
mkdir -p "$out"
work=$(mktemp -d "$out/release.XXXXXX")
trap 'rm -rf "$work"' EXIT
# Keep compiler file references relative to the workspace on the build machine.
export ZERO_AR_DATE=1 SOURCE_DATE_EPOCH="${SOURCE_DATE_EPOCH:-315532800}"
export CFLAGS="-ffile-prefix-map=\"$workspace\"=. -ffile-prefix-map=\"$work\"=./device-build"
export CXXFLAGS="$CFLAGS" OBJCFLAGS="$CFLAGS"
KHDAYS_IOS_BUILD_DIR="$work" bash tools/ios/mac/build.sh iphoneos
app="$work/game-ninja/khdays-native.app"
# Apple linkers can add an ad hoc signature even when Xcode signing is disabled.
if codesign --display "$app/khdays-native" 2>/dev/null; then
    codesign --remove-signature "$app/khdays-native"
fi
python3 tools/ios/unsigned_ipa.py "$app" "$out/khdays-unsigned.ipa" "$@"
