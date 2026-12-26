#!/usr/bin/env sh
# Compile the code with Windows-only paths (thread start-up, memory
# reservation) and the tests that use it for Windows, with MinGW-w64, on a
# Linux machine: catches windows.h trouble (min/max macros, redefinitions)
# without a Windows box. Needs x86_64-w64-mingw32-g++-posix (Debian/Ubuntu:
# apt install mingw-w64). MinGW's GCC may be older than the GCC 14 the tools
# need, so this compiles the runtime and game code directly, not through CMake.
# The executables run under Wine where Wine works (they print "all passed").
#
# With a game build's fetched headers (SDL3, Vulkan, volk under
# build-game/_deps; or pass the folder as the second argument), it also
# checks that every hand-written game and host file compiles for Windows.
set -eu
unset CDPATH  # (set, a relative cd can go to a folder of that name elsewhere and prints it: $(cd ... && pwd) would hold it twice)
if [ "$#" -gt 2 ]; then
    echo "Usage: windows_compile.sh [output directory] [game dependency directory]" >&2
    exit 2
fi
out=${1:-}
deps=${2:-}
explicit_deps=$deps
imgui=${IMGUI_DIR:-}
cxx=${QILIN_WINDOWS_CXX:-x86_64-w64-mingw32-g++-posix}
case $out in ''|/*) ;; *) out=$PWD/$out ;; esac
case $deps in ''|/*) ;; *) deps=$PWD/$deps ;; esac
case $imgui in ''|/*) ;; *) imgui=$PWD/$imgui ;; esac
case $cxx in /*) ;; */*) cxx=$PWD/$cxx ;; esac
cd "$(dirname "$0")/../.."
if ! command -v "$cxx" >/dev/null 2>&1; then
    echo "Windows compile check: compiler not found: $cxx" >&2
    exit 2
fi
out=${out:-build-windows-check}
deps=${deps:-build-game/_deps}
check_game=no
if [ -n "$explicit_deps" ] || [ -n "$imgui" ] || [ -d "$deps/sdl3-src" ]; then
    imgui=${imgui:-$deps/imgui-src}
    for header in "$deps/sdl3-src/include/SDL3/SDL.h" "$deps/vulkanheaders-src/include/vulkan/vulkan.h" \
                  "$deps/volk-src/volk.h" "$imgui/imgui.h" "$imgui/backends/imgui_impl_sdl3.h" \
                  "$deps/qilin_post/smaa/AreaTex.h" "$deps/qilin_post/fsr1/ffx_fsr1.h"; do
        if [ ! -f "$header" ] || [ ! -s "$header" ]; then
            echo "Windows compile check: missing or empty game dependency $header" >&2
            exit 2
        fi
    done
    check_game=yes
fi
mkdir -p "$out"
for name in threads_test.exe settings_test.exe; do
    if [ -L "$out/$name" ] || { [ -e "$out/$name" ] && [ ! -f "$out/$name" ]; }; then
        echo "Windows compile check: output must be a regular file: $out/$name" >&2
        exit 2
    fi
done
stage=$(mktemp -d "$out/.qilin-windows-check.XXXXXXXX")
trap 'rm -rf -- "$stage"' EXIT
set -- -std=c++23 -Wall -Wextra -Wpedantic -Wshadow -Werror -Iruntime/include -Ihost/include -Imkdd/src -Irecomp/src
"$cxx" "$@" -O2 -static -o "$stage/threads_test.exe" mkdd/tests/threads_test.cpp mkdd/src/threads.cpp mkdd/src/fiber.cpp mkdd/src/os.cpp mkdd/src/restart.cpp mkdd/src/priority.cpp runtime/src/*.cpp
"$cxx" "$@" -O2 -static -o "$stage/settings_test.exe" mkdd/tests/settings_test.cpp mkdd/src/settings.cpp mkdd/src/lan.cpp runtime/src/*.cpp -lws2_32
for name in threads_test.exe settings_test.exe; do
    if [ ! -f "$stage/$name" ] || [ ! -s "$stage/$name" ]; then
        echo "Windows compile check: compiler did not produce $name" >&2
        exit 1
    fi
done

if [ "$check_game" = yes ]; then
    set -- "$@" -fsyntax-only -Wno-missing-field-initializers -DVK_NO_PROTOTYPES -DIMGUI_IMPL_VULKAN_NO_PROTOTYPES -Idisc/include \
           -isystem "$imgui" -isystem "$imgui/backends" -isystem "$deps/qilin_post" -I"$deps/sdl3-src/include" \
           -I"$deps/vulkanheaders-src/include" -I"$deps/volk-src" -I"$(dirname "$deps")/generated"
    for f in host/src/*.cpp mkdd/src/*.cpp mkdd/src/fsr3/*.cpp; do
        "$cxx" "$@" "$f"
    done
    echo "Every game and host source compiles for Windows: ok"
else
    echo "(no $deps: skipped the game and host sources)"
fi

for name in threads_test.exe settings_test.exe; do
    if [ "$(uname -s)" = Darwin ]; then
        # BSD mv has no -T. Replace the exact path without treating it as a directory.
        python3 -c 'import os, sys; os.replace(sys.argv[1], sys.argv[2])' "$stage/$name" "$out/$name"
    else
        mv -fT -- "$stage/$name" "$out/$name"
    fi
done
echo "Windows build of the runtime, thread model and settings: ok ($out)"
