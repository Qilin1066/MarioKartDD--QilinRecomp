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
[ $# = 2 ] && [ -n "$1" ] && [ -n "$2" ] || { echo "usage: $0 <version> <output folder>" >&2; exit 2; }
version=$1
case $version in
    */*|*\\*) echo "APK version must be a single filename component: $version" >&2; exit 2 ;;
esac
root=$(cd "$(dirname "$0")/../.." && pwd)
here=$root/tools/player-kit
builds=${QILIN_ANDROID_BUILD:-$root/build-android}

# This project's part: the archive of the runtime and the programs the APK carries
# (qilin-disc takes main.dol from the disc, qilin and qilin-dsp recompile it).
# The link check pulls in the archive and verifies the runtime on each ABI.
kit_targets=(mkdd_android_link_check qilin qilin_disc_tool qilin-dsp)

. "$here/games.sh"
. "$here/licenses.sh"
numeric_version=$version
if [[ $version =~ ^([0-9]+\.[0-9]+\.[0-9]+)-[0-9]+-g[0-9a-fA-F]+$ ]]; then
    numeric_version=${BASH_REMATCH[1]}
elif [[ $version =~ ^[0-9]{7,}$ ]]; then
    # With no tag, Git can return a hexadecimal commit ID containing only digits.
    numeric_version=development
fi
case $numeric_version in
    *[!0-9.]*) code=1 ;;  # a development build
    *)
        if ! [[ $numeric_version =~ ^0*([0-9]{1,4})(\.0*([0-9]{1,3}))?(\.0*([0-9]{1,3}))?$ ]]; then
            echo "APK version does not fit Android's release version code: $version" >&2
            exit 2
        fi
        code=$(( 10#${BASH_REMATCH[1]} * 1000000 + 10#${BASH_REMATCH[3]:-0} * 1000 + 10#${BASH_REMATCH[5]:-0} ))
        if [ "$code" -eq 0 ]; then code=1; fi
        if [ "$code" -gt 2100000000 ]; then
            echo "APK version does not fit Android's release version code: $version" >&2
            exit 2
        fi
        ;;
esac

# Gradle runs in each staged project, so resolve the caller's tool and key paths first.
ANDROID_NDK=$(cd -- "${ANDROID_NDK:?set ANDROID_NDK to the installed Android NDK}" && pwd -P)
ANDROID_HOME=$(cd -- "${ANDROID_HOME:?set ANDROID_HOME to the installed Android SDK}" && pwd -P)
ANDROID_SDK_ROOT=$ANDROID_HOME
export ANDROID_HOME ANDROID_SDK_ROOT ANDROID_NDK
if [ -n "${QILIN_KEYSTORE:-}" ]; then
    case $QILIN_KEYSTORE in
        /*) ;;
        *) QILIN_KEYSTORE=$PWD/$QILIN_KEYSTORE ;;
    esac
    if [ ! -f "$QILIN_KEYSTORE" ] || [ ! -r "$QILIN_KEYSTORE" ]; then
        echo "Missing or unreadable APK signing key: $QILIN_KEYSTORE" >&2
        exit 2
    fi
    export QILIN_KEYSTORE
fi

ndk_toolchain="$ANDROID_NDK/build/cmake/android.toolchain.cmake"
apk_tools="$ANDROID_HOME/build-tools/35.0.0"
tracer_compiler="$ANDROID_NDK/toolchains/llvm/prebuilt/linux-x86_64/bin/x86_64-linux-android33-clang"
for required in "$ndk_toolchain" "$ANDROID_NDK/NOTICE.toolchain" \
                "${DEVICE_ZIG:?set DEVICE_ZIG to the ARM64 Linux Zig executable}" \
                "${DEVICE_ZIG_X86_64:?set DEVICE_ZIG_X86_64 to the x86_64 Linux Zig executable}"; do
    if [ ! -f "$required" ] || [ ! -s "$required" ]; then
        echo "Missing or empty APK build input: $required" >&2
        exit 2
    fi
done
for required in "$apk_tools/zipalign" "$apk_tools/apksigner" "$tracer_compiler"; do
    if [ ! -f "$required" ] || [ ! -x "$required" ]; then
        echo "Missing or non-executable APK build tool: $required" >&2
        exit 2
    fi
done

out=$(mkdir -p -- "$2" && cd -- "$2" && pwd)
release_name=$PACKAGE-$version-android.apk
selftest_name=$PACKAGE-$version-android-selftest.apk
for apk_name in "$release_name" "$selftest_name"; do
    if [ -d "$out/$apk_name" ]; then
        echo "APK destination is a directory: $out/$apk_name" >&2
        exit 2
    fi
done

stage=$(mktemp -d)
publish=
cleanup() {
    rm -rf -- "$stage"
    if [ -n "$publish" ]; then
        if [ -e "$publish/previous.apk" ] || [ -L "$publish/previous.apk" ]; then
            echo "Previous release APK preserved at $publish/previous.apk" >&2
        else
            rm -rf -- "$publish"
        fi
    fi
}
trap cleanup EXIT

# Gradle, once more (twice at most, a minute apart) where a server refused or didn't answer it: Maven
# Central's 429 ended a release's APK. Any other failure is the build's own, and ends it at once.
run_gradle() {
    local try log=$stage/gradle-output.txt
    for try in 1 2 3; do
        if ./gradlew "$@" 2>&1 | tee "$log"; then return 0; fi
        [ "$try" -lt 3 ] || return 1
        grep -Eiq 'status code (429|5[0-9][0-9])|Too Many Requests|timed out|Connection (reset|refused)|Could not (GET|HEAD)|HTTP response code: 5' "$log" || return 1
        echo "A download failed: trying Gradle again in 60 s" >&2
        sleep 60
    done
}

# The Android project for one ABI, built with gradle's tasks: build_apk <abi> <zig> <tasks...>
build_apk() {
    local abi=$1 zig=$2 build licences project
    local -a projects
    shift 2
    build=$builds/$abi
    bash "$here/try-again.sh" cmake -S "$root" -B "$build" -G Ninja -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_TOOLCHAIN_FILE="$ndk_toolchain" \
        -DANDROID_ABI="$abi" -DANDROID_PLATFORM=android-33 -DANDROID_STL=c++_static \
        -DQILIN_PLAYER_KIT=ON -DQILIN_WERROR=ON
    cmake --build "$build" --target "${kit_targets[@]}" --parallel "$(nproc)"
    python3 "$here/check-android-libs.py" --ndk "$ANDROID_NDK" --abi "$abi" "$build/libmkdd_android_link_check.so"
    licences=$stage/licences-$abi
    rm -rf "$licences"
    project_licenses "$licences"
    cp "$ANDROID_NDK/NOTICE.toolchain" "$licences/libc++-NOTICE.txt"
    cp "$stage/Gradle-LICENSE.txt" "$licences/"
    python3 "$here/package-android.py" "$build" --licenses "$licences" \
        --ndk "$ANDROID_NDK" --device-zig "$zig" --abi "$abi" --output "$stage/kit-$abi.zip"
    rm -rf "$stage/project-$abi"
    mkdir "$stage/project-$abi"
    unzip -q "$stage/kit-$abi.zip" -d "$stage/project-$abi"
    projects=("$stage/project-$abi"/*/)
    if [ "${#projects[@]}" -ne 1 ] || [ ! -f "${projects[0]}/gradlew" ]; then
        echo "Packaged Android kit for $abi must contain one Gradle project" >&2
        return 1
    fi
    project=${projects[0]%/}
    if [ "$abi" = x86_64 ]; then  # the self-test APK: its tracer, for a program the system call filter stops
        "$tracer_compiler" -O2 -Wall -Werror \
            "$here/android/selftest-trace.c" -o "$project/device-builder/jniLibs/x86_64/libqilin_trace.so"
    fi
    chmod +x "$project/gradlew"
    (cd "$project" && run_gradle --no-daemon --max-workers 2 -PqilinDeviceBuilder=device-builder \
        -PqilinVersion="$version" -PqilinVersionCode="$code" -PqilinNdk="$ANDROID_NDK" -PqilinAbi="$abi" "$@")
    apks=$project/app/build/outputs/apk
}

bash "$here/fetch-pinned.sh" https://raw.githubusercontent.com/gradle/gradle/v8.12.0/LICENSE "$stage/Gradle-LICENSE.txt" \
  9536d88ea948603d18e232a13f5958d67807cd80828036b082bff171d2cf0703
build_apk arm64-v8a "$DEVICE_ZIG" assembleRelease
release=$apks/release/app-release.apk
[ -f "$release" ] || release=$apks/release/app-release-unsigned.apk
build_apk x86_64 "$DEVICE_ZIG_X86_64" assembleDebug
selftest=$apks/debug/app-debug.apk
for apk_file in "$release" "$selftest"; do
    if [ ! -s "$apk_file" ]; then
        echo "Missing or empty APK: $apk_file" >&2
        exit 1
    fi
    "$apk_tools/zipalign" -c -P 16 4 "$apk_file"
done
"$apk_tools/apksigner" verify "$selftest"
if [ -n "${QILIN_KEYSTORE:-}" ]; then
    "$apk_tools/apksigner" verify --print-certs "$release"
fi
publish=$(mktemp -d "$out/.apk-stage.XXXXXXXX")
cp -- "$release" "$publish/$release_name"
cp -- "$selftest" "$publish/$selftest_name"
python3 "$here/publish-pair.py" "$publish/$release_name" "$out/$release_name" \
    "$publish/$selftest_name" "$out/$selftest_name" "$publish/previous.apk"
ls -l "$out"
