#!/bin/sh
# Builds the Windows download, as Toy Commander's and Punch-Out's:
#   tools/player-kit/package.sh <version> <out.zip> [CMake arguments...]
#
# Cross-compiles on Linux with llvm-mingw, then lays out:
#   MarioKartDD--QilinRecomp/Play Double Dash.exe, README.txt, LICENSES/
#   MarioKartDD--QilinRecomp/kit/  qilin.exe, qilin-disc.exe, qilin-dsp.exe,
#                                  lib/libmkdd_kit.a, lib/mkdd_manifest.o, lib/icon.o,
#                                  include/, plan.tsv, build-flags.txt, game.txt,
#                                  files.txt, VERSION, toolchain/ (llvm-mingw, trimmed)
#                                  arcade/ (optional Dolphin launcher)
# Nothing in it is made from the game: the player's PC takes main.dol from
# their own disc image, lifts it (the game's code, and the sound processor's
# microcode in it) and compiles that code with the bundled compiler (Play
# Double Dash.exe, the launcher: tools/player-kit/launcher, which reads
# kit/game.txt).
#
# Environment:
#   LLVM_MINGW_CROSS    the Linux-hosted llvm-mingw release, unpacked
#   LLVM_MINGW_WINDOWS  the x86_64 Windows-hosted release of the same version, unpacked
#   BUILD_DIR           where to build (default build-player-kit)
#   CMAKE_EXTRA         more cmake arguments (e.g. -DFETCHCONTENT_SOURCE_DIR_IMGUI=...)
set -eu
unset CDPATH  # (set, a relative cd can go to a folder of that name elsewhere and prints it: $(cd ... && pwd) would hold it twice)
if [ "$#" -lt 2 ] || [ -z "$1" ] || [ -z "$2" ]; then
    echo "Usage: package.sh <version> <out.zip> [CMake arguments...]" >&2
    exit 2
fi
version=$1
out_dir=$(cd "$(dirname "$2")" && pwd -P) || exit 2
out=$out_dir/$(basename "$2")
shift 2
[ ! -d "$out" ] || { echo "Archive output path must be a file: $out" >&2; exit 2; }
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
. "$here/games.sh"
. "$here/licenses.sh"
build=${BUILD_DIR:-$root/build-player-kit}
stage=$(mktemp -d)
trap 'rm -rf "$stage"; if [ -n "${archive_stage:-}" ]; then rm -rf "$archive_stage"; fi' EXIT
pkg="$stage/$PACKAGE"

LLVM_MINGW_CROSS=$(cd "${LLVM_MINGW_CROSS:?set LLVM_MINGW_CROSS to the unpacked Linux-hosted llvm-mingw}" && pwd -P) || exit 2
export LLVM_MINGW_CROSS
cross_compiler="$LLVM_MINGW_CROSS/bin/x86_64-w64-mingw32-clang"
cross_resource=$("$cross_compiler" -print-resource-dir) ||
    { echo "package.sh: could not query the cross Clang resource directory" >&2; exit 1; }
cross_banner=$("$cross_compiler" --version) ||
    { echo "package.sh: could not query the cross Clang version" >&2; exit 1; }
cross_resource=${cross_resource%/}
cross_version=${cross_resource##*/}
"$here/trim-toolchain.sh" "${LLVM_MINGW_WINDOWS:?set LLVM_MINGW_WINDOWS to the unpacked Windows-hosted llvm-mingw}" "$pkg/kit/toolchain"
bundled_resource="$pkg/kit/toolchain/lib/clang/$cross_version/lib/windows/libclang_rt.builtins-x86_64.a"
if [ -z "$cross_version" ] || [ ! -s "$bundled_resource" ]; then
    echo "package.sh: the Windows compiler bundle does not match the cross Clang resource version ($cross_version)" >&2
    exit 1
fi

# CMake keeps the old compilers and binutils in an existing build directory.
# Reset them before configuring when the installation or compiler version changes.
cross_identity=$(printf '%s\n%s\n' "$LLVM_MINGW_CROSS" "$cross_banner" | sha256sum)
cross_identity=${cross_identity%% *}
if [ -f "$build/CMakeCache.txt" ] &&
   [ "$(sed -n 's/^QILIN_WINDOWS_CROSS_ID:INTERNAL=//p' "$build/CMakeCache.txt")" != "$cross_identity" ]; then
    set -- --fresh "$@"
fi
# shellcheck disable=SC2086
bash "$here/try-again.sh" cmake -S "$root" -B "$build" -G Ninja -DCMAKE_TOOLCHAIN_FILE="$here/mingw-cross.cmake" \
      -DQILIN_WINDOWS_CROSS_ID:INTERNAL="$cross_identity" \
      -DCMAKE_BUILD_TYPE=Release -DQILIN_PLAYER_KIT=ON -DQILIN_WERROR=ON ${CMAKE_EXTRA:-} "$@"
cmake --build "$build" --target qilin qilin_disc_tool qilin-dsp qilin_launcher mkdd_kit mkdd_kit_link_check --parallel
cmake --install "$build" --component "$game" --prefix "$pkg"
python3 "$here/check-kit-includes.py" "$pkg/kit/include"
python3 "$here/keep-used-toolchain.py" "$pkg/kit" "$LLVM_MINGW_CROSS"
cmake --install "$build" --component mkdd_arcade --prefix "$pkg"
cp "$build/qilin_launcher.exe" "$pkg/Play $TITLE.exe"
cp "$root/recomplauncher.json" "$pkg/recomplauncher.json"
# What the launcher needs to know about the game (games.sh), and the
# compiler: the bundled llvm-mingw.
GAME_TXT_CRLF=1 write_game_txt "$pkg/kit/game.txt" "$EXE" "toolchain/bin/x86_64-w64-mingw32-clang++.exe"
fill "$here/README.txt.in" | sed 's/$/\r/' > "$pkg/README.txt"
printf '%s\n' "$version" > "$pkg/kit/VERSION"
# What the steps and the build use: fail here, not on a player's PC.
for f in "Play $TITLE.exe" recomplauncher.json kit/qilin.exe kit/qilin-disc.exe kit/qilin-dsp.exe \
         kit/lib/libmkdd_kit.a kit/lib/mkdd_manifest.o kit/lib/icon.o kit/build-flags.txt kit/plan.tsv \
         kit/plans/GM4E01/plan.tsv kit/plans/GM4P01/plan.tsv kit/sound/dsp_core.hpp kit/include/qilin/rt/lifted.hpp \
         "kit/arcade/Play Mario Kart Arcade GP.bat" kit/arcade/tools/play-arcade.ps1; do
    [ -f "$pkg/$f" ] && [ -s "$pkg/$f" ] ||
        { echo "package.sh: missing or empty kit file: $f" >&2; exit 1; }
done

# Every licence of what's included, by component: the project's and its
# libraries' (licenses.sh), and llvm-mingw's.
lic="$pkg/LICENSES"
crlf=1 project_licenses "$lic"
mkdir -p "$lic/llvm-mingw"
mv "$pkg/kit/toolchain/licenses/"* "$lic/llvm-mingw/"
rmdir "$pkg/kit/toolchain/licenses"

# Every file the release holds (itself too): the launcher removes anything
# else from kit\ and LICENSES\, which an older version unpacked over this
# one left behind (tools/player-kit/launcher/tidy.hpp).
# Build the manifest only after a complete file scan.
(cd "$pkg" && find . -type f) > "$stage/files.raw"
printf '%s\n' './kit/files.txt' >> "$stage/files.raw"
LC_ALL=C sort -u "$stage/files.raw" > "$stage/files.sorted"
sed -e 's|^\./||' -e 's/$/\r/' "$stage/files.sorted" > "$pkg/kit/files.txt"

# Create beside the destination so a failed pack leaves its previous archive intact.
archive_stage=$(mktemp -d "$out_dir/.qilin-package.XXXXXXXX")
(cd "$stage" && zip -q -r -9 "$archive_stage/package.zip" "$PACKAGE")
mv -fT "$archive_stage/package.zip" "$out"
echo "Packaged $out ($(du -h "$out" | cut -f1))"
