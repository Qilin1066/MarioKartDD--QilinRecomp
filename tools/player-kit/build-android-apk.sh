#!/bin/bash
# Builds the Android APK that recompiles the player's own disc on the phone:
# the game's runtime and the recompilers cross-built for Android (ARM64), zig's
# compiler for ARM64 Linux to compile the generated code there, and the app
# (tools/player-kit/android, its on-device builder) that runs them
# (DeviceBuild.java).
#
#   build-android-apk.sh <version> <output folder>
#
# Writes <PACKAGE>-<version>-android.apk (ARM64, release, signed when
# QILIN_KEYSTORE is set) and <PACKAGE>-<version>-android-selftest.apk (x86_64,
# debug: CI's emulator check, LauncherActivity's qilin.selftest extra, which
# runs without ARM translation; under it zig's static compiler doesn't start)
# to the output folder.
#
# Environment:
#   ANDROID_HOME   the Android SDK, with build-tools 35.0.0 and platform 35
#   ANDROID_NDK    NDK r29 (29.0.14206865), the one the runtime is built with
#   DEVICE_ZIG     zig 0.17.1's executable for aarch64 Linux, in its whole release
#                  (checked by package-android.py)
#   DEVICE_ZIG_X86_64  the same for x86_64 Linux, for the self-test APK
#   QILIN_KEYSTORE, QILIN_KEYSTORE_PASSWORD, QILIN_KEY_ALIAS, QILIN_KEY_PASSWORD
#                  the release key (app/build.gradle); unset, the release APK is unsigned
set -euo pipefail
unset CDPATH  # (set, a relative cd can go to a folder of that name elsewhere and prints it: $(cd ... && pwd) would hold it twice)
[ $# = 2 ] || { echo "usage: $0 <version> <output folder>" >&2; exit 2; }
version=$1; out=$(mkdir -p "$2" && cd "$2" && pwd)
root=$(cd "$(dirname "$0")/../.." && pwd)
here=$root/tools/player-kit
builds=${QILIN_ANDROID_BUILD:-$root/build-android}

# This project's part: the archive of the runtime and the programs the APK carries
# (qilin-disc takes main.dol from the disc, qilin and qilin-dsp recompile it).
kit_targets="mkdd_android_kit qilin qilin_disc_tool qilin-dsp"

. "$here/games.sh"
. "$here/licenses.sh"
case $version in
    *[!0-9.]*|"") code=1 ;;  # a development build
    *) IFS=. read -r major minor patch <<< "$version"
       code=$(( major * 1000000 + minor * 1000 + ${patch:-0} )) ;;
esac

stage=$(mktemp -d)
trap 'rm -rf "$stage"' EXIT

# The Android project for one ABI, built with gradle's tasks: build_apk <abi> <zig> <tasks...>
build_apk() {
    abi=$1; zig=$2; shift 2
    build=$builds/$abi
    cmake -S "$root" -B "$build" -G Ninja -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_TOOLCHAIN_FILE="$ANDROID_NDK/build/cmake/android.toolchain.cmake" \
        -DANDROID_ABI="$abi" -DANDROID_PLATFORM=android-33 -DANDROID_STL=c++_static \
        -DQILIN_PLAYER_KIT=ON -DQILIN_WERROR=ON
    # shellcheck disable=SC2086
    cmake --build "$build" --target $kit_targets --parallel "$(nproc)"
    licences=$stage/licences-$abi
    rm -rf "$licences"
    project_licenses "$licences"
    cp "$ANDROID_NDK/NOTICE.toolchain" "$licences/libc++-NOTICE.txt"
    cp "$stage/Gradle-LICENSE.txt" "$licences/"
    python3 "$here/package-android.py" "$build" --sdl "$build/_deps/sdl3-src" --licenses "$licences" \
        --ndk "$ANDROID_NDK" --device-zig "$zig" --abi "$abi" --output "$stage/kit-$abi.zip"
    rm -rf "$stage/project-$abi"
    mkdir "$stage/project-$abi"
    unzip -q "$stage/kit-$abi.zip" -d "$stage/project-$abi"
    project=$(find "$stage/project-$abi" -mindepth 1 -maxdepth 1 -type d)
    if [ "$abi" = x86_64 ]; then  # the self-test APK: its tracer, for a program the system call filter stops
        "$ANDROID_NDK/toolchains/llvm/prebuilt/linux-x86_64/bin/x86_64-linux-android33-clang" -O2 -Wall -Werror \
            "$here/android/selftest-trace.c" -o "$project/device-builder/jniLibs/x86_64/libqilin_trace.so"
    fi
    chmod +x "$project/gradlew"
    (cd "$project" && ./gradlew --no-daemon --max-workers 2 -PqilinDeviceBuilder=device-builder \
        -PqilinVersion="$version" -PqilinVersionCode="$code" -PqilinNdk="$ANDROID_NDK" -PqilinAbi="$abi" "$@")
    apks=$project/app/build/outputs/apk
}

curl -sSfL --retry 3 --retry-all-errors -o "$stage/Gradle-LICENSE.txt" https://raw.githubusercontent.com/gradle/gradle/v8.12.0/LICENSE
build_apk arm64-v8a "$DEVICE_ZIG" assembleRelease
release=$apks/release/app-release.apk
[ -f "$release" ] || release=$apks/release/app-release-unsigned.apk
cp "$release" "$out/$PACKAGE-$version-android.apk"
build_apk x86_64 "$DEVICE_ZIG_X86_64" assembleDebug
cp "$apks/debug/app-debug.apk" "$out/$PACKAGE-$version-android-selftest.apk"
"$ANDROID_HOME/build-tools/35.0.0/zipalign" -c -P 16 4 "$out/$PACKAGE-$version-android.apk"
if [ -n "${QILIN_KEYSTORE:-}" ]; then
    "$ANDROID_HOME/build-tools/35.0.0/apksigner" verify --print-certs "$out/$PACKAGE-$version-android.apk"
fi
ls -l "$out"
