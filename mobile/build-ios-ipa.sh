#!/usr/bin/env bash
set -euo pipefail

if [[ "$(uname -s)" != Darwin ]]; then
    printf '%s\n' 'Build the iOS IPA on a Mac with Xcode 26 or newer.' >&2
    exit 1
fi

cd -- "$(dirname -- "${BASH_SOURCE[0]}")"

npm ci
npx cap sync ios

build_dir="$(mktemp -d "${TMPDIR:-/tmp}/gabay-ios.XXXXXX")"
trap 'rm -rf -- "$build_dir"' EXIT

xcodebuild \
    -project ios/App/App.xcodeproj \
    -scheme App \
    -configuration Release \
    -sdk iphoneos \
    -destination 'generic/platform=iOS' \
    -derivedDataPath "$build_dir/DerivedData" \
    CODE_SIGNING_ALLOWED=NO \
    build

app_bundle="$build_dir/DerivedData/Build/Products/Release-iphoneos/App.app"
if [[ ! -x "$app_bundle/App" || ! -f "$app_bundle/Info.plist" ]]; then
    printf '%s\n' "Xcode did not produce the expected iOS device app at $app_bundle." >&2
    exit 1
fi

# Preserve the Live Activity extension for device signing in sideloading.
test -x "$app_bundle/PlugIns/GabayRide.appex/GabayRide"
mkdir "$build_dir/Payload"
ditto "$app_bundle" "$build_dir/Payload/App.app"
ditto -c -k --keepParent "$build_dir/Payload" "$build_dir/Gabay.ipa"

output_dir="$PWD/ios/App/output"
mkdir -p "$output_dir"
mv -f "$build_dir/Gabay.ipa" "$output_dir/Gabay.ipa"
printf 'IPA for sideloading: %s\n' "$output_dir/Gabay.ipa"
