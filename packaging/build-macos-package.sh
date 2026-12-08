#!/bin/bash
set -euo pipefail

if [[ $# != 2 ]]; then
    echo "Usage: $0 PATH_TO_PLUGIN PATH_TO_OUTPUT_PKG" >&2
    exit 64
fi
root=$(cd "$(dirname "$0")/.." && pwd)
plugin=$1
output=$2
[[ -d "$plugin" && $(basename "$plugin") == concertami-stream.plugin ]]
if [[ "${TEST_UNSIGNED:-0}" == 1 ]]; then
    [[ "$output" == *-UNSIGNED.pkg ]]
else
    : "${MAC_APPLICATION_IDENTITY:?Developer ID Application identity is required}"
    : "${MAC_INSTALLER_IDENTITY:?Developer ID Installer identity is required}"
    : "${MAC_NOTARY_PROFILE:?notarytool keychain profile is required}"
fi

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
mkdir "$work/payload"
ditto "$plugin" "$work/payload/concertami-stream.plugin"
staged="$work/payload/concertami-stream.plugin"
binary="$staged/Contents/MacOS/concertami-stream"
[[ $(lipo -archs "$binary") == arm64 ]]
version=$(/usr/libexec/PlistBuddy -c 'Print CFBundleShortVersionString' "$staged/Contents/Info.plist")

if [[ "${TEST_UNSIGNED:-0}" != 1 ]]; then
    codesign --force --timestamp --options runtime --sign "$MAC_APPLICATION_IDENTITY" "$staged"
    codesign --verify --strict --verbose=2 "$staged"
fi
pkgbuild --root "$work/payload" --ownership preserve --identifier com.concertami.obs-stream \
    --version "$version" --install-location '/Library/Application Support/obs-studio/plugins' \
    "$work/concertami-stream-component.pkg"
if [[ "${TEST_UNSIGNED:-0}" == 1 ]]; then
    productbuild --distribution "$root/packaging/macos-distribution.xml" --package-path "$work" "$output"
else
    productbuild --distribution "$root/packaging/macos-distribution.xml" --package-path "$work" \
        --sign "$MAC_INSTALLER_IDENTITY" "$work/release.pkg"
    xcrun notarytool submit "$work/release.pkg" --keychain-profile "$MAC_NOTARY_PROFILE" --wait
    xcrun stapler staple "$work/release.pkg"
    xcrun stapler validate "$work/release.pkg"
    pkgutil --check-signature "$work/release.pkg"
    spctl --assess --type install "$work/release.pkg"
    mv "$work/release.pkg" "$output"
fi
