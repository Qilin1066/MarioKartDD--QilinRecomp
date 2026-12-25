#!/bin/sh
# Checks the macOS download as a player's Mac would see it (CI's smoke test,
# on Apple silicon and on Intel), as Toy Commander's and Punch-Out's:
#   tools/player-kit/check-macos.sh <download.dmg> [portable.zip]
# Mounts the disk image; checks the app's layout (the iOS kit's too), that
# its programs and libraries are universal, its signature and files.txt
# (which lists the iOS kit's files too); and builds a program
# as the launcher builds the game, with the kit's build-flags.txt and Apple's
# /usr/bin/clang++ (tools/player-kit/link_check.cpp and
# mkdd/src/dsp_no_ucode.cpp, the lifted code's stand-ins, linked with the
# kit's library), then runs it.
set -eu
unset CDPATH  # (set, a relative cd can go to a folder of that name elsewhere and prints it: $(cd ... && pwd) would hold it twice)
if [ "$#" -lt 1 ] || [ "$#" -gt 2 ] || [ -z "$1" ]; then
    echo "Usage: check-macos.sh <download.dmg> [portable.zip]" >&2
    exit 2
fi
dmg=$1
zip=${2:-}
here=$(cd "$(dirname "$0")" && pwd)
. "$here/games.sh"
. "$here/smoke-flags.sh"
EXE=${EXE%.exe}
fail() { echo "check-macos: $*" >&2; exit 1; }
[ "$#" -eq 1 ] || [ -f "$zip" ] || fail "Portable ZIP is missing: $zip"

# Whether version $1 is newer than $2 (dotted numbers, 14.5 < 14.10 < 15).
version_newer() {
    LC_ALL=C awk -v a="$1" -v b="$2" 'BEGIN {
        split(a, x, "."); split(b, y, ".")
        for (i = 1; i <= 3; i++) if (x[i] + 0 != y[i] + 0) exit !(x[i] + 0 > y[i] + 0)
        exit 1
    }'
}
# The newest minimum OS any part of a Mach-O program, library or archive is built for: every
# processor's slice and every object in an archive (LC_BUILD_VERSION's minos, or an older
# file's LC_VERSION_MIN_*). Fails if none says.
newest_minimum() {
    slices=$(lipo -archs "$1") || return 1
    : > "$scratch/load-commands.txt"
    for slice in $slices; do otool -arch "$slice" -l "$1" >> "$scratch/load-commands.txt" || return 1; done
    LC_ALL=C awk '
        function newer(a, b,   x, y, i) {
            split(a, x, "."); split(b, y, ".")
            for (i = 1; i <= 3; i++) if (x[i] + 0 != y[i] + 0) return (x[i] + 0 > y[i] + 0)
            return 0
        }
        $1 == "cmd" { cmd = $2 }
        (cmd == "LC_BUILD_VERSION" && $1 == "minos") || (cmd ~ /^LC_VERSION_MIN_/ && $1 == "version") {
            seen = 1
            if (best == "" || newer($2, best)) best = $2
        }
        END { if (!seen) exit 1; print best }' < "$scratch/load-commands.txt"
}

mnt=$(mktemp -d)
scratch=
attached=false
cleanup() {
    if $attached; then hdiutil detach "$mnt" -force >/dev/null 2>&1 || true; fi
    rmdir "$mnt" 2>/dev/null || true
    if [ -n "$scratch" ]; then rm -rf "$scratch"; fi
}
trap cleanup EXIT
scratch=$(mktemp -d)
hdiutil attach -nobrowse -readonly -noautoopen -mountpoint "$mnt" "$dmg" >/dev/null
attached=true
app="$mnt/$TITLE.app"
contents="$app/Contents"
kit="$contents/Resources/kit"
ios_kit="$contents/Resources/ios-kit"

# The layout.
for f in "$mnt/README.txt" "$mnt/recomplauncher.json" "$contents/Info.plist" "$contents/MacOS/Play $TITLE" "$contents/Frameworks/libMoltenVK.dylib" \
         "$contents/Resources/AppIcon.icns" "$kit/qilin" "$kit/qilin-disc" "$kit/qilin-dsp" "$kit/lib/libmkdd_kit.a" \
         "$kit/include/qilin/rt/system.hpp" "$kit/include/dsp_core.hpp" \
         "$kit/plan.tsv" "$kit/plans/GM4E01/plan.tsv" "$kit/plans/GM4P01/plan.tsv" "$kit/build-flags.txt" "$kit/game.txt" "$kit/files.txt" "$kit/VERSION" \
         "$contents/Resources/LICENSES/$PACKAGE/LICENSE.txt" "$contents/Resources/LICENSES/SDL3/LICENSE.txt" \
         "$contents/Resources/LICENSES/mkdd-decomp/LICENSE.txt" "$contents/Resources/LICENSES/SMAA/LICENSE.txt" \
         "$contents/Resources/LICENSES/FidelityFX-FSR/license.txt" "$contents/Resources/LICENSES/FidelityFX-SDK/LICENSE.txt" \
         "$contents/Resources/LICENSES/MoltenVK/LICENSE.txt" "$contents/Resources/LICENSES/MoltenVK/SPIRV-Cross-LICENSE.txt" \
         "$contents/Resources/LICENSES/MoltenVK/cereal-LICENSE.txt" \
         "$ios_kit/lib/lib${game}_ios_kit.a" "$ios_kit/include/qilin/rt/system.hpp" "$ios_kit/include/dsp_core.hpp" \
         "$ios_kit/build-flags.txt" "$ios_kit/README-ios.txt" "$ios_kit/VERSION" \
         "$ios_kit/xcode/QilinGame.xcodeproj/project.pbxproj" "$ios_kit/xcode/Info.plist" \
         "$ios_kit/xcode/Game.xcconfig" "$ios_kit/xcode/Assets.xcassets/AppIcon.appiconset/AppIcon.png"; do
    [ -f "$f" ] && [ -s "$f" ] || fail "missing or empty: ${f#"$mnt/"}"
done
# The iOS kit: arm64 devices (tools/player-kit/check-ios-kit.sh builds an app from it in CI).
[ "$(lipo -archs "$ios_kit/lib/lib${game}_ios_kit.a")" = arm64 ] || fail "the iOS kit's archive isn't arm64 only"
grep -qx 'sdk = iphoneos' "$ios_kit/build-flags.txt" || fail "the iOS kit isn't the device's"
cmp -s "$ios_kit/VERSION" "$kit/VERSION" || fail "the iOS kit is from another version"
[ -L "$mnt/Applications" ] && [ "$(readlink "$mnt/Applications")" = /Applications ] || fail "no link to /Applications"
[ -x "$contents/MacOS/Play $TITLE" ] && [ -x "$kit/qilin" ] && [ -x "$kit/qilin-disc" ] && [ -x "$kit/qilin-dsp" ] || fail "the launcher or a tool isn't executable"
plutil -lint "$contents/Info.plist" >/dev/null
[ "$(/usr/libexec/PlistBuddy -c 'Print :CFBundleExecutable' "$contents/Info.plist")" = "Play $TITLE" ] || fail "CFBundleExecutable"
grep -qx "game=$game" "$kit/game.txt" || fail "game.txt: game"
grep -qx "exe=$EXE" "$kit/game.txt" || fail "game.txt: exe"
grep -qx "input=either" "$kit/game.txt" || fail "game.txt: input"
grep -qx "compiler=/usr/bin/clang++" "$kit/game.txt" || fail "game.txt: compiler"
if grep -q '^compiler_args' "$kit/game.txt"; then fail "game.txt has compiler_args"; fi

# Universal: Apple silicon and Intel.
for f in "$contents/MacOS/Play $TITLE" "$kit/qilin" "$kit/qilin-disc" "$kit/qilin-dsp" "$kit/lib/libmkdd_kit.a" "$contents/Frameworks/libMoltenVK.dylib"; do
    archs=$(lipo -archs "$f")
    echo "$(basename "$f"): $archs"
    case " $archs " in *" arm64 "*) ;; *) fail "$f has no arm64";; esac
    case " $archs " in *" x86_64 "*) ;; *) fail "$f has no x86_64";; esac
done
lipo -info "$kit/lib/libmkdd_kit.a"

# Built for the oldest macOS the download is for (games.sh's MACOS_MINIMUM, which the README
# names): a part built for the packaging Mac's own, newer macOS (no deployment target) starts
# there and nowhere older. The app says the same minimum to Finder.
[ "$(/usr/libexec/PlistBuddy -c 'Print :LSMinimumSystemVersion' "$contents/Info.plist")" = "$MACOS_MINIMUM" ] ||
    fail "Info.plist's LSMinimumSystemVersion isn't $MACOS_MINIMUM"
for f in "$contents/MacOS/Play $TITLE" "$kit/qilin" "$kit/qilin-disc" "$kit/qilin-dsp" "$kit/lib/libmkdd_kit.a" \
         "$contents/Frameworks/libMoltenVK.dylib"; do
    minimum=$(newest_minimum "$f") || fail "can't tell which macOS $(basename "$f") is built for"
    echo "$(basename "$f"): macOS $minimum or newer"
    if version_newer "$minimum" "$MACOS_MINIMUM"; then fail "$(basename "$f") needs macOS $minimum, newer than $MACOS_MINIMUM"; fi
done
minimum=$(newest_minimum "$ios_kit/lib/libmkdd_ios_kit.a") || fail "can't tell which iOS the iOS kit is built for"
echo "libmkdd_ios_kit.a: iOS $minimum or newer"
if version_newer "$minimum" "$IOS_MINIMUM"; then fail "the iOS kit needs iOS $minimum, newer than $IOS_MINIMUM"; fi

# Signed (ad hoc), every file sealed as it was packaged.
codesign --verify --deep --strict --verbose=2 "$app"
signature=$(codesign -dv "$app" 2>&1) || { printf '%s\n' "$signature" >&2; fail "reading the app signature failed"; }
printf '%s\n' "$signature" | grep -q 'Signature=adhoc' || fail "the app isn't signed ad hoc"

if [ -n "$zip" ]; then
    portable="$scratch/portable"
    ditto -x -k "$zip" "$portable"
    portable_app="$portable/$TITLE.app"
    [ -d "$portable_app" ] || fail "the portable ZIP has no $TITLE.app"
    [ ! -e "$portable/Applications" ] && [ ! -L "$portable/Applications" ] ||
        fail "the portable ZIP has an Applications entry"
    codesign --verify --deep --strict --verbose=2 "$portable_app"
    diff -qr "$app" "$portable_app" || fail "the portable app and the disk image disagree"
    for file in README.txt recomplauncher.json; do
        cmp -s "$mnt/$file" "$portable/$file" || fail "the portable ZIP and the disk image disagree on $file"
    done
fi

# The packager lists the whole app before codesign generates CodeResources.
(cd "$app" && find . -type f ! -path './Contents/_CodeSignature/CodeResources') > "$scratch/found.raw" ||
    fail "scanning the app for files.txt failed"
sed 's|^\./||' "$scratch/found.raw" > "$scratch/found.paths"
LC_ALL=C sort "$scratch/found.paths" > "$scratch/found.txt"
diff "$kit/files.txt" "$scratch/found.txt" || fail "files.txt and the app disagree"

"$kit/qilin" --version
# The launcher's identify contract on something that isn't a disc image:
# JSON on standard output, exit 2.
mkdir "$scratch/not a disc"
set +e
"$kit/qilin" identify "$scratch/not a disc" --json > "$scratch/identify.json"
code=$?
set -e
cat "$scratch/identify.json"
python3 "$here/check-identify.py" "$code" "$scratch/identify.json" ||
    fail "qilin identify did not report an unreadable disc"

# The game's build, as the launcher does it (build.cpp): from work/, the
# flags with $kit for the kit's folder, this Mac's own `<name>.<arch>`.
# The compiler follows this process architecture, including under Rosetta.
arch=$(uname -m)
case $arch in arm64|x86_64) ;; *) fail "unsupported macOS architecture: $arch" ;; esac
flags_file="$kit/build-flags.txt"
flags() {
    smoke_flag_value "$1" "$flags_file" || true
    smoke_flag_value "$1.$arch" "$flags_file" || true
}
native_flags=$(smoke_flag_value "native.$arch" "$flags_file") ||
    native_flags=$(smoke_flag_value native "$flags_file") ||
    native_flags=-march=native
compile_flags="$(flags cxxflags) $native_flags"
link_flags=$(flags ldflags)
link_libs=$(flags libs)
# Arguments one by one, $kit made the kit's path after splitting (paths have spaces).
[ -n "$(flags cxxflags)" ] || fail "build-flags.txt has no cxxflags"
cp "$here/link_check.cpp" "$scratch/stand_in.cpp"
cp "$here/../../mkdd/src/dsp_no_ucode.cpp" "$scratch/dsp_stand_in.cpp"
echo "> /usr/bin/clang++ $compile_flags -c stand_in.cpp"
(cd "$scratch" && smoke_build "$kit" "$game" "$compile_flags" '' /usr/bin/clang++ '' -c stand_in.cpp -o stand_in.o && smoke_build "$kit" "$game" "$compile_flags" '' /usr/bin/clang++ '' -c dsp_stand_in.cpp -o dsp_stand_in.o)
(cd "$scratch" && smoke_build "$kit" "$game" "$link_flags" "$link_libs" /usr/bin/clang++ '' -o "$EXE" stand_in.o dsp_stand_in.o)
file "$scratch/$EXE"
game_arch=$(lipo -archs "$scratch/$EXE") || fail "reading the linked game's architectures failed"
[ "$game_arch" = "$arch" ] || fail "the game isn't built for $arch only"
otool -L "$scratch/$EXE"
# Started with no disc it stops at once with its usage (exit 2,
# mkdd/src/main.cpp), having loaded every library it links.
set +e
(cd "$scratch" && "./$EXE") > "$scratch/run.txt" 2>&1
code=$?
set -e
cat "$scratch/run.txt"
[ "$code" = 2 ] && grep -q '^usage: ' "$scratch/run.txt" || fail "the stand-in game ended with $code, not its usage"
echo "check-macos: $dmg is good for $arch"
