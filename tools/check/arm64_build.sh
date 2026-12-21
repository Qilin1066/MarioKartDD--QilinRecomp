#!/usr/bin/env sh
# Cross-builds everything for 64-bit ARM Linux (the Raspberry Pi 4's
# Cortex-A72) on an x86-64 Linux machine, the code lifted from the disc
# included when a main.dol is given, and runs the unit tests under qemu:
#
#   tools/check/arm64_build.sh [<extracted disc>/sys/main.dol] [build folder]
#
# Needs g++-14-aarch64-linux-gnu and qemu-user (Debian/Ubuntu:
# apt install g++-14-aarch64-linux-gnu qemu-user). The lifter itself runs
# under qemu too. SDL3 is built without a window system or sound here (the
# cross sysroot has none of their headers): the result is for checking, not
# for playing; on a Pi, build natively (./mkdd.sh).
set -eu
unset CDPATH  # (set, a relative cd can go to a folder of that name elsewhere and prints it: $(cd ... && pwd) would hold it twice)
dol=${1:-}
out=${2:-}
imgui=${IMGUI_DIR:-}
case $dol in ''|/*) ;; *) dol=$PWD/$dol ;; esac
case $out in ''|/*) ;; *) out=$PWD/$out ;; esac
case $imgui in ''|/*) ;; *) imgui=$PWD/$imgui ;; esac
cd -P "$(dirname "$0")/../.."
out=${out:-build-arm64}
if [ -n "$dol" ] && [ ! -f "$dol" ]; then
    echo "ARM64 build: the supplied DOL is missing or is not a file: $dol" >&2
    exit 2
fi
for tool in cmake ninja ctest aarch64-linux-gnu-gcc-14 aarch64-linux-gnu-g++-14 qemu-aarch64; do
    if ! command -v "$tool" >/dev/null; then
        echo "ARM64 build: required program not found: $tool" >&2
        exit 2
    fi
done
toolchain=$PWD/tools/pi/aarch64-cross.cmake
deps=build-game/_deps  # sources CMake fetched for another build, when there are some
set -- -S . -B "$out" -G Ninja "-DCMAKE_TOOLCHAIN_FILE=$toolchain" -DCMAKE_BUILD_TYPE=Release -DQILIN_WERROR=ON \
       "-DQILIN_GAME_DOL:FILEPATH=$dol" \
       -DSDL_UNIX_CONSOLE_BUILD=ON -DSDL_WAYLAND=OFF -DSDL_X11=OFF -DSDL_KMSDRM=OFF -DSDL_PIPEWIRE=OFF -DSDL_PULSEAUDIO=OFF \
       -DSDL_ALSA=OFF -DSDL_JACK=OFF -DSDL_SNDIO=OFF -DSDL_LIBUDEV=OFF -DSDL_DBUS=OFF -DSDL_IBUS=OFF
[ ! -d "$deps/sdl3-src" ] || set -- "$@" "-DFETCHCONTENT_SOURCE_DIR_SDL3=$PWD/$deps/sdl3-src"
[ ! -d "$deps/vulkanheaders-src" ] || set -- "$@" "-DFETCHCONTENT_SOURCE_DIR_VULKANHEADERS=$PWD/$deps/vulkanheaders-src"
[ ! -d "$deps/volk-src" ] || set -- "$@" "-DFETCHCONTENT_SOURCE_DIR_VOLK=$PWD/$deps/volk-src"
[ -z "$imgui" ] || set -- "$@" "-DFETCHCONTENT_SOURCE_DIR_IMGUI=$imgui"
# Merely passing CMAKE_TOOLCHAIN_FILE on an existing native cache does not select the cross compiler.
if [ -f "$out/CMakeCache.txt" ] &&
   [ "$(sed -n 's/^QILIN_ARM64_CHECK_TOOLCHAIN:INTERNAL=//p' "$out/CMakeCache.txt")" != "$toolchain" ]; then
    set -- --fresh "$@"
fi
cmake "$@"
cmake --build "$out" --parallel
# The tests that need no GPU, window or disc, under qemu (not the restart
# test: it runs itself again, as an ARM program, which only works with qemu
# registered with the kernel's binfmt_misc).
ctest --test-dir "$out" --output-on-failure --no-tests=error -R "qilin_tests|qilin_frame_times_test|mkdd_threads_test|mkdd_settings_test" \
      -E mkdd_threads_test_restart
echo "ARM64 (Cortex-A72) build: ok ($out)"
