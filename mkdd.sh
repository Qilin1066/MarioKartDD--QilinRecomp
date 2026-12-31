#!/bin/sh
# Builds Mario Kart: Double Dash!! from your own disc and starts it: Linux (the Raspberry
# Pi 4 included) and macOS. The Windows counterparts are "Play Double Dash.bat"
# and "Update Double Dash.bat".
#
#   ./mkdd.sh                    start the game; build it first if it isn't built
#   ./mkdd.sh update             get the latest code (git pull), rebuild what changed, start
#   ./mkdd.sh build              build (or rebuild what changed) without starting
#   ./mkdd.sh --disc <path>      use this disc (remembered for next time)
#
# The disc is your own copy of the game (USA, GM4E01; the European GM4P01 is
# taken too, experimental): an image (.iso, .gcm, .ciso, .gcz,
# .rvz, .wia or .tgc), also in an archive or in parts, or a folder extracted from one (the one with sys/ and
# files/). The build is optimised for this machine's own
# CPU (QILIN_NATIVE) and runs as many compiles at once as the memory allows
# (about 1.5 GB each: a 4 GB Pi 4 runs two), so the first build takes 10 to
# 20 minutes on a desktop and about an hour on a Pi 4.
set -eu
unset CDPATH  # (set, a relative cd can go to a folder of that name elsewhere and prints it: $(cd ... && pwd) would hold it twice)
root=$(cd "$(dirname "$0")" && pwd -P)
build="$root/build-game"
disc_file="$build/disc-folder.txt"
mode=play
disc=""
while [ $# -gt 0 ]; do
    case "$1" in
        update) mode=update ;;
        build) mode=build ;;
        play) mode=play ;;
        --disc) [ $# -ge 2 ] && [ -n "$2" ] || { echo "--disc needs the disc image or the extracted disc's folder" >&2; exit 2; }; disc=$2; shift ;;
        -h|--help) sed -n '2,16p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
        *) echo "unknown argument: $1 (see ./mkdd.sh --help)" >&2; exit 2 ;;
    esac
    shift
done
stop() { printf '\nStopped: %s\n' "$1" >&2; exit 1; }

find_built_program() {
    if [ -f "$build/CMakeCache.txt" ]; then
        if grep -Eq '^CMAKE_CONFIGURATION_TYPES:[^=]+=.+' "$build/CMakeCache.txt"; then
            set -- "$build/Release/$1"
        else
            set -- "$build/$1"
        fi
    else
        set -- "$build/Release/$1" "$build/$1"
    fi
    for program do
        if [ -f "$program" ] && [ -x "$program" ]; then
            printf '%s\n' "$program"
            return
        fi
    done
    return 1
}

# The disc: given, or the one used last.
last_disc=""
if [ -f "$disc_file" ]; then
    last_disc=$(cat "$disc_file") || last_disc=""
    # Older Windows source builds saved UTF-8 with a BOM and a CRLF terminator.
    last_disc=${last_disc#"$(printf '\357\273\277')"}
    last_disc=${last_disc%"$(printf '\r')"}
    case "$last_disc" in ""|/*) ;; *) last_disc=$root/$last_disc ;; esac
fi
remembered=""
if [ -z "$disc" ] && [ -n "$last_disc" ]; then disc=$last_disc; remembered=yes; fi
[ -n "$disc" ] || stop "which disc? Run ./mkdd.sh --disc <your disc image (.iso, .gcm, .ciso, .gcz, .rvz, .wia, .tgc, also in an archive or in parts), or an extracted disc's folder>"
case "$disc" in /*) ;; *) disc=$PWD/$disc ;; esac
if [ -d "$disc" ]; then
    disc=$(cd "$disc" && pwd -P) || stop "couldn't resolve the extracted disc folder"
    case "${disc##*/}" in
        [sS][yY][sS])
            for marker in "$disc"/[mM][aA][iI][nN].[dD][oO][lL]; do
                if [ -f "$marker" ]; then disc=${disc%/*}; break; fi
            done ;;
    esac
elif [ -f "$disc" ]; then
    disc_dir=$(cd "$(dirname "$disc")" && pwd -P) || stop "couldn't resolve the disc image's folder"
    leaf=${disc##*/}
    disc=$disc_dir/$leaf
    case "${disc_dir##*/}" in
        [sS][yY][sS])
            case "$leaf" in
                [mM][aA][iI][nN].[dD][oO][lL]|[bB][oO][oO][tT].[bB][iI][nN]|[fF][sS][tT].[bB][iI][nN]|[bB][iI]2.[bB][iI][nN]|[aA][pP][pP][lL][oO][aA][dD][eE][rR].[iI][mM][gG])
                    disc=${disc_dir%/*} ;;
            esac ;;
    esac
elif [ -n "$remembered" ]; then
    stop "the disc used last isn't there any more ($disc): moved, renamed, or on a drive that isn't plugged in? Plug it in, or choose it again with ./mkdd.sh --disc <path>"
else
    stop "the disc isn't there: $disc"
fi

if [ "$mode" = play ] && [ "$last_disc" = "$disc" ] && exe=$(find_built_program mkdd); then
    exec "$exe" "$disc"
fi

if [ "$mode" = update ]; then
    command -v git >/dev/null || stop "git isn't installed"
    git -C "$root" pull --ff-only || stop "git pull failed (local changes?)"
fi

# Tools: CMake 3.25+, and GCC 14+ or Clang 19+.
command -v cmake >/dev/null || stop "CMake isn't installed (Debian, Ubuntu, Raspberry Pi OS: sudo apt install cmake)"
if [ -z "${CXX:-}" ]; then
    for c in g++-14 g++-15 clang++-19 clang++-20 clang++ g++; do
        command -v "$c" >/dev/null && { CXX=$c; break; }
    done
fi
[ -n "${CXX:-}" ] || stop "no C++ compiler: sudo apt install g++-14 (GCC 14 or newer, or Clang 19 or newer)"
# Too old a compiler stops CMake only after it has kept that compiler in build-game's cache, where
# installing a newer one doesn't reach it: said here, before that.
cxx_major=$("$CXX" -dumpversion 2>/dev/null | cut -d. -f1) || cxx_major=""
case "$cxx_major" in
    ''|*[!0-9]*) ;;  # (unknown: let CMake judge it)
    *)
        hint="install one (Debian, Ubuntu, Raspberry Pi OS: sudo apt install g++-14, or clang-19), or name it: CXX=g++-14 ./mkdd.sh"
        if "$CXX" --version 2>/dev/null | grep -q "Apple clang"; then
            need=16; what="Apple Clang"; hint="update Xcode, or its Command Line Tools (Software Update)"
        elif "$CXX" --version 2>/dev/null | grep -q clang; then need=19; what=Clang
        else need=14; what=GCC; fi
        [ "$cxx_major" -ge "$need" ] || stop "$CXX is $what $cxx_major, and the game needs $what $need or newer (C++23): $hint"
        ;;
esac
if [ -z "${CC:-}" ]; then
case "$CXX" in
    *clang++*) CC=$(echo "$CXX" | sed 's/clang++/clang/') ;;
    *) CC=$(echo "$CXX" | sed 's/g++/gcc/') ;;
esac
fi
export CC CXX

# SDL3 is built in, from source: on Linux it needs the window system's and the
# sound system's headers.
if [ "$(uname -s)" = Linux ] && command -v dpkg >/dev/null; then
    missing=""
    for p in libx11-dev libxext-dev libwayland-dev libxkbcommon-dev libegl-dev libasound2-dev libpulse-dev libudev-dev libdbus-1-dev; do
        dpkg -s "$p" >/dev/null 2>&1 || missing="$missing $p"
    done
    [ -z "$missing" ] || stop "SDL3 needs these to build:$missing. Install them with: sudo apt install$missing"
    # (SDL3 is built without a word when these aren't there.)
    dpkg -s libusb-1.0-0-dev >/dev/null 2>&1 ||
        echo "Without libusb, Switch 2 controllers and GameCube adapters aren't read by USB. To have them: sudo apt install libusb-1.0-0-dev, then ./mkdd.sh build"
fi

# Parallel compiles: one per core, at most one per 1.5 GB of memory.
jobs=$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 2)
case "$jobs" in ""|*[!0-9]*) jobs=2 ;; esac
[ "$jobs" -gt 0 ] || jobs=2
if [ -r /proc/meminfo ]; then
    mem_kb=$(awk '/^MemAvailable:/ {available=$2} /^MemTotal:/ {total=$2} END {print available ? available : total}' /proc/meminfo)
    # Containers can see the host's RAM but only use their cgroup allowance.
    if [ -r /sys/fs/cgroup/memory.max ]; then
        limit=$(cat /sys/fs/cgroup/memory.max)
        used=$(cat /sys/fs/cgroup/memory.current 2>/dev/null || echo 0)
        case "$limit" in
            max|*[!0-9]*|"") ;;
            *) left=$(((limit - used) / 1024)); [ "$left" -ge 0 ] || left=0
               [ "$mem_kb" -le "$left" ] || mem_kb=$left ;;
        esac
    fi
elif [ "$(uname -s)" = Darwin ]; then
    # macOS has no /proc: its physical memory, in bytes (an 8 GB Mac with 8 cores would
    # otherwise run 8 compiles of up to 1.5 GB each and swap for the whole build).
    bytes=$(sysctl -n hw.memsize 2>/dev/null || true)
    case "$bytes" in ""|*[!0-9]*) ;; *) mem_kb=$((bytes / 1024)) ;; esac
fi
if [ -n "${mem_kb:-}" ]; then
    by_mem=$((mem_kb / 1500000))
    [ "$by_mem" -ge 1 ] || by_mem=1
    [ "$jobs" -le "$by_mem" ] || jobs=$by_mem
fi

mkdir -p "$build"
echo "Building Mario Kart: Double Dash!! with $CXX, $jobs at a time (the first build lifts the whole game to C++)."
# The disc is read where it lies (docs/disc.md): qilin-disc, built first, says what it is and
# copies its main.dol out for the build. The copy is replaced only when it differs, so the
# game's code is lifted again only for a different disc.
cmake -S "$root" -B "$build" -DCMAKE_BUILD_TYPE=Release -DQILIN_NATIVE=ON -DQILIN_GAME_DOL= >/dev/null ||
    stop "CMake couldn't configure the build (its messages are above)"
cmake --build "$build" --config Release --target qilin qilin_disc_tool --parallel "$jobs" >/dev/null ||
    stop "the disc tools didn't build"
qilin=$(find_built_program qilin) || stop "qilin wasn't found after the build"
disc_tool=$(find_built_program qilin-disc) || stop "qilin-disc wasn't found after the build"
# The packaged launcher uses this same check for disc format, version and game code.
if ! identity=$("$qilin" identify "$disc" --json); then
    [ -z "$identity" ] || printf '%s\n' "$identity" >&2
    stop "the selected input isn't a supported disc"
fi
case "$identity" in *'"checked": false'*) printf '%s\n' "$identity" ;; esac
dol_stage=""
selection_stage=""
cleanup_staging() {
    if [ -n "$dol_stage" ]; then rm -f "$dol_stage"; fi
    if [ -n "$selection_stage" ]; then rm -f "$selection_stage"; fi
}
trap cleanup_staging 0
trap 'exit 130' INT
trap 'exit 143' TERM
dol_stage=$(mktemp "$build/.main.dol.XXXXXX") || stop "couldn't stage the extracted main.dol"
"$disc_tool" dol "$disc" "$dol_stage" >/dev/null && [ -s "$dol_stage" ] || stop "the disc's main.dol couldn't be copied out"
[ ! -d "$build/main.dol" ] || stop "$build/main.dol is a directory"
if [ -f "$build/main.dol" ] && cmp -s "$build/main.dol" "$dol_stage"; then rm -f "$dol_stage"
else mv -f "$dol_stage" "$build/main.dol"; fi
dol_stage=""
# An older build folder kept the USA plan in its cache (QILIN_GAME_PLAN, once data/GM4E01/plan.tsv): cleared, so
# the lift takes main.dol's own build's plan (--plans data), the European release's too.
stale_plan=""
grep -q '^QILIN_GAME_PLAN:FILEPATH=.*data/GM4E01/plan\.tsv$' "$build/CMakeCache.txt" 2>/dev/null && stale_plan="-DQILIN_GAME_PLAN="
cmake -S "$root" -B "$build" -DCMAKE_BUILD_TYPE=Release -DQILIN_NATIVE=ON -DQILIN_GAME_DOL="$build/main.dol" $stale_plan >/dev/null ||
    stop "CMake couldn't configure the build (its messages are above)"
cmake --build "$build" --config Release --target mkdd --parallel "$jobs" || stop "the build failed (its messages are above)"
exe=$(find_built_program mkdd) || stop "mkdd wasn't found after the build"
# Remember only a successfully built disc. A failed change of disc must not
# make the fast path launch the old executable against the new disc next time.
selection_stage=$(mktemp "$build/.disc-folder.XXXXXX") || stop "couldn't stage the disc selection"
printf '%s' "$disc" > "$selection_stage"
[ ! -d "$disc_file" ] || stop "$disc_file is a directory"
mv -f "$selection_stage" "$disc_file"
selection_stage=""
[ "$mode" = build ] && { echo "Built: $exe"; exit 0; }
exec "$exe" "$disc"
