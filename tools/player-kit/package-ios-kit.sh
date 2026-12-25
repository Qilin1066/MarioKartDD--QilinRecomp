#!/bin/sh
# Builds the iOS kit (iPadOS and iOS), which the macOS download carries in
# its app as Contents/Resources/ios-kit (package-macos.sh), as Toy
# Commander's:
#   tools/player-kit/package-ios-kit.sh <version> <out folder> [device|simulator] [CMake arguments...]
#
# On a Mac with Xcode 16 or newer (the iOS SDK), arm64, iOS 16 and later:
#   <out>/lib/libmkdd_ios_kit.a   everything but the lifted code, MoltenVK too
#        include/                 the headers the lifted code includes: the
#                                 runtime's (qilin/rt) and dsp_core.hpp (the
#                                 DSP microcode's, qilin-dsp's output)
#        build-flags.txt          sdk, cxxflags ($kit: the ios-kit folder)
#        xcode/                   QilinGame.xcodeproj, Info.plist, Game.xcconfig,
#                                 QilinGame.xcconfig, app.c, Assets.xcassets
#        README-ios.txt, VERSION
# `simulator` builds the same for the iOS Simulator (CI's check only; the
# download carries the device's). Nothing in it is made from the game.
#
# Environment:
#   MOLTENVK_IOS_LIB        device: MoltenVK's release, MoltenVK-ios.tar's
#                           static MoltenVK.xcframework/ios-arm64/libMoltenVK.a
#   MOLTENVK_SIMULATOR_LIB  simulator: MoltenVK-all.tar's
#                           MoltenVK.xcframework/ios-arm64_x86_64-simulator/libMoltenVK.a
#   BUILD_DIR               where to build (default build-ios-kit-<device|simulator>)
#   CMAKE_EXTRA             more cmake arguments (e.g. -DFETCHCONTENT_SOURCE_DIR_IMGUI=...)
set -eu
unset CDPATH  # (set, a relative cd can go to a folder of that name elsewhere and prints it: $(cd ... && pwd) would hold it twice)
if [ "$#" -lt 2 ] || [ -z "$1" ] || [ -z "$2" ]; then
    echo "Usage: package-ios-kit.sh <version> <out folder> [device|simulator] [CMake arguments...]" >&2
    exit 2
fi
version=$1
destination_arg=$2
destination_parent=$(dirname "$destination_arg")
destination_name=$(basename "$destination_arg")
case "$destination_name" in .|..|/) echo "Choose a named output directory" >&2; exit 2 ;; esac
mkdir -p "$destination_parent"
destination=$(cd "$destination_parent" && pwd -P)/$destination_name
if [ -L "$destination" ] || { [ -e "$destination" ] && [ ! -d "$destination" ]; }; then
    echo "Kit output must be a directory: $destination" >&2
    exit 2
fi
if [ -d "$destination" ] && { [ ! -f "$destination/README-ios.txt" ] || [ ! -f "$destination/build-flags.txt" ] || [ ! -f "$destination/VERSION" ]; }; then
    for entry in "$destination"/* "$destination"/.[!.]* "$destination"/..?*; do
        if [ -e "$entry" ] || [ -L "$entry" ]; then
            echo "Kit output already contains other files: $destination" >&2
            exit 2
        fi
    done
fi
shift 2
sdk=device
if [ "$#" -gt 0 ]; then
    case $1 in
        device|simulator) sdk=$1; shift ;;
        '') shift ;;
        -*) ;;
        *) echo "package-ios-kit: device or simulator, not $1" >&2; exit 2 ;;
    esac
fi
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
. "$here/games.sh"
. "$here/smoke-flags.sh"
. "$here/ios-kit-layout.sh"
fail() { echo "package-ios-kit.sh: $*" >&2; exit 1; }
# The app's program: the Windows game's name without .exe or spaces
# ("DoubleDash"); its name under the icon is the title ("Double Dash").
EXE=$(printf '%s' "${EXE%.exe}" | tr -d ' ')
case "$sdk" in
device) sysroot=iphoneos; moltenvk=${MOLTENVK_IOS_LIB:?set MOLTENVK_IOS_LIB to MoltenVK-ios.tar static ios-arm64/libMoltenVK.a} ;;
simulator) sysroot=iphonesimulator; moltenvk=${MOLTENVK_SIMULATOR_LIB:?set MOLTENVK_SIMULATOR_LIB to MoltenVK-all.tar static ios-arm64_x86_64-simulator/libMoltenVK.a} ;;
esac
[ -f "$moltenvk" ] || { echo "package-ios-kit: no $moltenvk" >&2; exit 1; }
moltenvk_dir=$(cd "$(dirname "$moltenvk")" && pwd -P) || exit 1
moltenvk=$moltenvk_dir/$(basename "$moltenvk")
moltenvk_archs=$(lipo -archs "$moltenvk") ||
    { echo "package-ios-kit: could not inspect MoltenVK: $moltenvk" >&2; exit 1; }
case " $moltenvk_archs " in
    *" arm64 "*) ;;
    *) echo "package-ios-kit: MoltenVK has no arm64 slice: $moltenvk" >&2; exit 1 ;;
esac
build=${BUILD_DIR:-$root/build-ios-kit-$sdk}
inside_output=$(python3 - "$build" "$destination" <<'PY'
from pathlib import Path
import sys

build, destination = (Path(path).resolve() for path in sys.argv[1:])
print("yes" if destination == build or destination in build.parents else "no")
PY
)
if [ "$inside_output" = yes ]; then
    echo "package-ios-kit: the build directory is inside the kit output: $build" >&2
    exit 2
fi
mkdir -p "$build"
build=$(cd "$build" && pwd -P)
stage=
thinning=
published=no
cleanup() {
    if [ -n "$thinning" ]; then rm -rf "$thinning"; fi
    if [ -n "$stage" ] && [ "$published" = no ] && [ -d "$stage/previous" ]; then
        if [ -e "$destination" ] || [ -L "$destination" ] || ! mv "$stage/previous" "$destination"; then
            echo "Previous kit preserved at $stage/previous" >&2
            return
        fi
    fi
    if [ -n "$stage" ]; then rm -rf "$stage"; fi
}
trap cleanup EXIT

# The Simulator's library holds x86_64 too: the kit is arm64 only.
if [ "$moltenvk_archs" != arm64 ]; then
    thinning=$(mktemp -d "$build/.qilin-moltenvk.XXXXXXXX")
    lipo "$moltenvk" -thin arm64 -output "$thinning/libMoltenVK.a"
    thinned_archs=$(lipo -archs "$thinning/libMoltenVK.a")
    [ "$thinned_archs" = arm64 ] || { echo "package-ios-kit: MoltenVK thinning did not produce arm64" >&2; exit 1; }
    moltenvk="$build/libMoltenVK-$sysroot-arm64.a"
    [ ! -d "$moltenvk" ] || { echo "package-ios-kit: expected a file at $moltenvk" >&2; exit 1; }
    mv -f "$thinning/libMoltenVK.a" "$moltenvk"
fi

# When BUILD_DIR is shared, start over before CMake can reuse settings from the other SDK.
if [ -f "$build/CMakeCache.txt" ] &&
   [ "$(sed -n 's/^QILIN_IOS_KIT_SDK:INTERNAL=//p' "$build/CMakeCache.txt")" != "$sysroot" ]; then
    set -- --fresh "$@"
fi
# shellcheck disable=SC2086
bash "$here/try-again.sh" cmake -S "$root" -B "$build" -DCMAKE_BUILD_TYPE=Release -DCMAKE_SYSTEM_NAME=iOS "-DCMAKE_OSX_SYSROOT=$sysroot" \
      "-DQILIN_IOS_KIT_SDK:INTERNAL=$sysroot" \
      -DCMAKE_OSX_ARCHITECTURES=arm64 "-DCMAKE_OSX_DEPLOYMENT_TARGET=$IOS_MINIMUM" "-DQILIN_MOLTENVK_STATIC=$moltenvk" \
      -DQILIN_PLAYER_KIT=ON -DQILIN_WERROR=ON ${CMAKE_EXTRA:-} "$@"
# (A number for --parallel: without one, Unix Makefiles, CMake's own choice here, start every compiler at once.)
cmake --build "$build" --target mkdd_ios_kit --parallel "$(sysctl -n hw.ncpu)"
archive="$build/ios-kit/lib/lib${game}_ios_kit.a"
flags="$build/ios-kit/build-flags.txt"
[ -s "$archive" ] || { echo "package-ios-kit: no runtime archive at $archive" >&2; exit 1; }
[ -s "$flags" ] || fail "No runtime build flags at $flags"

# Put the kit together beside its destination before touching the previous copy.
stage=$(mktemp -d "$(dirname "$destination")/.qilin-ios-kit.XXXXXXXX")
out="$stage/kit"
mkdir -p "$out/lib" "$out/include/qilin/rt" "$out/xcode"
cp "$archive" "$out/lib/"
cp "$flags" "$out/"
# What the lifted code includes, as the desktop kit's include/ (CMakeLists.txt's install).
cp "$root"/runtime/include/qilin/rt/*.hpp "$out/include/qilin/rt/"
cp "$root/mkdd/src/dsp_core.hpp" "$out/include/"
cp -R "$here/ios/QilinGame.xcodeproj" "$here/ios/Assets.xcassets" "$here/ios/Info.plist" "$here/ios/QilinGame.xcconfig" \
      "$here/ios/app.c" "$out/xcode/"
python3 "$here/ios/make_ios_icon.py" "$out/xcode/Assets.xcassets/AppIcon.appiconset/AppIcon.png"

# The bundle's version: the release's X.Y.Z (an untagged build's describe
# text starts with the last tag's).
short=$(printf '%s\n' "$version" | sed -n 's/^\([0-9][0-9]*\.[0-9][0-9]*\.[0-9][0-9]*\).*/\1/p')
[ -n "$short" ] || short=0.0.0
cat > "$out/xcode/Game.xcconfig" <<EOF
// $TITLE's defaults (tools/player-kit/package-ios-kit.sh): xcodebuild's
// command line sets PRODUCT_BUNDLE_IDENTIFIER, DEVELOPMENT_TEAM,
// QILIN_LIFTED_LIB, QILIN_KIT_LIB and QILIN_IOS_KIT (README-ios.txt).
#include "QilinGame.xcconfig"

QILIN_GAME = $game
QILIN_DISPLAY_NAME = $TITLE
PRODUCT_NAME = $EXE
PRODUCT_BUNDLE_IDENTIFIER = io.github.qilin1066.$game-qilinrecomp
MARKETING_VERSION = $short
CURRENT_PROJECT_VERSION = $short
EOF
fill "$here/ios/README-ios.txt.in" > "$out/README-ios.txt"
printf '%s\n' "$version" > "$out/VERSION"
ios_kit_layout "$out" "$sysroot"
if [ -d "$destination" ]; then mv "$destination" "$stage/previous"; fi
mv "$out" "$destination"
published=yes
echo "Packaged the $sdk iOS kit in $destination ($(du -sh "$destination" | cut -f1))"
