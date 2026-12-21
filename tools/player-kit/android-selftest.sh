#!/bin/bash
# Runs the APK's on-device toolchain check (DeviceBuild.selfTest) on the
# connected device or emulator and fails unless it passes; on a failure, shows
# what the system logged and how the bundled compiler runs by hand.
#   android-selftest.sh <the -android-selftest.apk>
set -euo pipefail
if [[ $# -ne 1 || ! -f $1 ]]; then
    echo "Usage: android-selftest.sh <the -android-selftest.apk>" >&2
    exit 2
fi
adb install -r "$1"
pkg=io.github.qilin1066.mkdd.device
activity=$(adb shell cmd package resolve-activity --brief -c android.intent.category.LAUNCHER "$pkg" | tr -d '\r' | tail -1)
if [[ $activity != "$pkg/"* ]]; then
    echo "Couldn't find the launcher activity for $pkg ($activity)" >&2
    exit 1
fi
echo "Self-test of $pkg ($activity)"
run="$(date +%s)-$$-$RANDOM-$RANDOM"
launch=$(adb shell am start -S -W -n "$activity" --ez qilin.selftest true --es qilin.selftest.run "$run" 2>&1) || {
    printf '%s\n' "$launch" >&2
    echo "Couldn't start the self-test activity" >&2
    exit 1
}
printf '%s\n' "$launch"
if ! grep -Fxq 'Status: ok' <<< "${launch//$'\r'/}"; then
    echo "The self-test activity did not report a successful launch" >&2
    exit 1
fi
log=
for ((attempt = 0; attempt <= 360; ++attempt)); do
    log=$(adb shell run-as "$pkg" cat files/device-build.log 2>/dev/null | tr -d '\r' || true)
    if grep -Fxq "SELFTEST OK $run" <<< "$log" || grep -Fq "SELFTEST FAILED $run:" <<< "$log"; then
        break
    fi
    if ((attempt < 360)); then sleep 10; fi
done
echo "$log"
grep -Fxq "SELFTEST OK $run" <<< "$log" && exit 0

echo "::group::Diagnostics"
apk_path=$(adb shell pm path "$pkg" | tr -d '\r' | sed -n 's/^package://p' | sed -n '1p' || true)
lib=
if [[ -n $apk_path ]]; then
    apk_dir=$(dirname "$apk_path")
    lib=$(adb shell ls -d "$apk_dir"/lib/* | tr -d '\r' | sed -n '1p' || true)
fi
adb shell getprop ro.product.cpu.abilist || true
adb shell getprop ro.dalvik.vm.native.bridge || true
if [[ -n $lib ]]; then
    adb shell run-as "$pkg" ls -l "$lib" || true
    for args in "version" "clang --version" "clang -### -c -x c++ /dev/null -o /dev/null"; do
        echo "--- zig $args"
        adb shell run-as "$pkg" sh -c "'cd files && HOME=\$PWD ZIG_GLOBAL_CACHE_DIR=\$PWD/zig-cache $lib/libqilin_clang.so $args; echo exit \$?'" 2>&1 | tail -25 || true
    done
else
    echo "Couldn't locate the APK's native tools for diagnostics"
fi
echo "--- kernel: seccomp (the system call Android's app filter refused)"
adb root > /dev/null 2>&1 && sleep 5 && adb wait-for-device && adb shell dmesg | grep -aiE "type=1326|seccomp|audit.*syscall" | tail -20 || echo "(no root)"
echo "--- logcat"
adb logcat -d | grep -aiE "seccomp|SIGSYS|disallowed|syscall|F DEBUG|F libc|type=1326" | tail -60 || true
echo "::endgroup::"
exit 1
