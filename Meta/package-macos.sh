#!/usr/bin/env bash

# Packages a built Ladybird for macOS as a compressed archive and a disk image, each holding the signed app bundle.
#
# Usage: package-macos.sh BUILD_DIRECTORY OUTPUT_DIRECTORY
# BUILD_DIRECTORY is a configured and built build of macOS, preferably of the Distribution preset.
#
# The app is signed ad hoc, unless LADYBIRD_CODESIGN_IDENTITY names an identity in the keychain to sign it with, such as
# "Developer ID Application: Name (TEAMID)". Only an app signed with a Developer ID and notarized by Apple opens on
# other Macs without a warning; see Documentation/BuildInstructionsLadybird.md.

set -euo pipefail

if [ "$#" -ne 2 ]; then
    echo "Usage: $0 BUILD_DIRECTORY OUTPUT_DIRECTORY" >&2
    exit 1
fi

if [ "$(uname -s)" != Darwin ]; then
    echo "$0 packages macOS builds, and must run on macOS." >&2
    exit 1
fi

build_directory=$(realpath "$1")
mkdir -p "$2"
output_directory=$(realpath "$2")

if [ ! -f "$build_directory/CPackConfig.cmake" ]; then
    echo "$build_directory is not a configured build directory." >&2
    exit 1
fi

work_directory=$(mktemp -d)
trap 'rm -rf "$work_directory"' EXIT

# CPack signs the app once it has stripped it, through Meta/CMake/cpack_sign_macos_bundle.cmake.
(cd "$build_directory" && cpack -G TXZ -B "$work_directory/cpack" -D CPACK_COMPONENTS_ALL=ladybird_Runtime \
    -D CPACK_ARCHIVE_COMPRESSION_LEVEL=9 -D CPACK_COMPONENT_INCLUDE_TOPLEVEL_DIRECTORY=ON)

archives=("$work_directory"/cpack/*.tar.xz)
if [ "${#archives[@]}" -ne 1 ] || [ ! -f "${archives[0]}" ]; then
    echo "CPack did not produce exactly one archive." >&2
    exit 1
fi
name=$(basename "${archives[0]}" .tar.xz)

# The disk image holds the app next to a link to /Applications, so that it installs by dragging the one onto the other.
mkdir "$work_directory/unpacked" "$work_directory/image"
tar -xf "${archives[0]}" -C "$work_directory/unpacked"
app=$(find "$work_directory/unpacked" -maxdepth 3 -name "Unofficial Ladybird with Extensions.app" -type d)
if [ -z "$app" ]; then
    echo "The archive holds no Unofficial Ladybird with Extensions.app." >&2
    exit 1
fi
codesign --verify --deep --strict "$app"
ditto "$app" "$work_directory/image/Unofficial Ladybird with Extensions.app"
ln -s /Applications "$work_directory/image/Applications"

hdiutil create -quiet -volname "Unofficial Ladybird with Extensions" -srcfolder "$work_directory/image" -fs HFS+ -format ULMO -ov \
    "$output_directory/$name.dmg"
if [ -n "${LADYBIRD_CODESIGN_IDENTITY:-}" ]; then
    codesign --force --sign "$LADYBIRD_CODESIGN_IDENTITY" --timestamp "$output_directory/$name.dmg"
fi
cp "${archives[0]}" "$output_directory/$name.tar.xz"

echo "$output_directory/$name.dmg"
echo "$output_directory/$name.tar.xz"
