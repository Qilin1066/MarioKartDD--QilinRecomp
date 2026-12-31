#!/bin/sh
# Checks a built Linux download as a player would get it, without a disc
# and without starting the launcher's window or the game, as Toy Commander's and
# Punch-Out's:
#   tools/player-kit/smoke-linux.sh <download.tar.gz> [oldest glibc, default 2.35] [expected kit version]
#
# Unpacks it into an empty folder, then: the layout and kit/files.txt (both
# ways); the bundled zig runs, and with build-flags.txt as the launcher
# reads it ($kit, the native line) compiles, links and runs a small C++23
# program; the kit's library links into a game program with empty function
# tables (tools/player-kit/link_check.cpp, and mkdd/src/dsp_no_ucode.cpp for
# the DSP microcode's, as the launcher links the lifted code), which started
# without a disc stops at once with its usage; the recompiler starts and
# answers identify's contract, and the disc and DSP tools start; and the
# launcher, the tools and that program need nothing newer than the given
# glibc, and no C++ or SDL library from the system.
# QILIN_ARM64_BASELINE_TEST=1 also runs what was compiled under QEMU's Cortex-A53
# (without SVE/LSE), so an ARM build runner's extensions cannot hide a bad CPU
# target in the player's compile or link.
set -eu
unset CDPATH  # (set, a relative cd can go to a folder of that name elsewhere and prints it: $(cd ... && pwd) would hold it twice)
if [ "$#" -lt 1 ] || [ "$#" -gt 3 ] || [ -z "$1" ] || { [ "$#" -eq 3 ] && [ -z "$3" ]; }; then
    echo "Usage: smoke-linux.sh <download.tar.gz> [oldest glibc] [expected kit version]" >&2
    exit 2
fi
tarball_dir=$(cd -- "$(dirname -- "$1")" && pwd -P) || exit 2
tarball=$tarball_dir/$(basename -- "$1")
floor=${2:-2.35}
case $floor in
    *[!0-9.]*)
        echo "Invalid glibc version: $floor" >&2
        exit 2
        ;;
esac
if ! printf '%s\n' "$floor" | LC_ALL=C grep -Eq '^[0-9]+(\.[0-9]+)+$'; then
    echo "Invalid glibc version: $floor" >&2
    exit 2
fi
expected_version=${3:-}
here=$(cd "$(dirname "$0")" && pwd)
. "$here/smoke-flags.sh"
scratch=$(mktemp -d)
trap 'rm -rf "$scratch"' EXIT
fail() { echo "smoke test: $*" >&2; exit 1; }

mkdir "$scratch/unpacked"
tar -xzf "$tarball" -C "$scratch/unpacked"
top=
for entry in "$scratch"/unpacked/* "$scratch"/unpacked/.[!.]* "$scratch"/unpacked/..?*; do
    [ -e "$entry" ] || [ -L "$entry" ] || continue
    [ -z "$top" ] && [ -d "$entry" ] && [ ! -L "$entry" ] || fail "the download should hold one folder"
    top=$entry
done
[ -n "$top" ] || fail "the download should hold one folder"
kit="$top/kit"
title=$(smoke_flag_value title "$kit/game.txt" || true)
exe=$(smoke_flag_value exe "$kit/game.txt" || true)
[ -n "$title" ] && [ -n "$exe" ] || fail "kit/game.txt has no title or exe"
case $exe in *.exe) fail "game.txt's exe is $exe: no .exe on Linux" ;; esac
grep -qx 'compiler=toolchain/zig/zig' "$kit/game.txt" && grep -qx 'compiler_args=c++' "$kit/game.txt" || fail "game.txt doesn't name zig as the compiler"
grep -qx 'input=either' "$kit/game.txt" || fail "game.txt doesn't accept both images and folders"
grep -qx 'input_extensions=iso;gcm;ciso;gcz;rvz;wia;tgc;zip;7z;gz;xz;zst;bz2;001;part1;z01' "$kit/game.txt" || fail "game.txt's input_extensions aren't the disc images'"
for f in "Play $title" README.txt recomplauncher.json kit/qilin kit/qilin-disc kit/qilin-dsp kit/sound/dsp_core.hpp kit/plan.tsv kit/plans/GM4E01/plan.tsv kit/plans/GM4P01/plan.tsv kit/build-flags.txt kit/files.txt kit/VERSION kit/icon.png kit/toolchain/zig/zig \
         kit/include/qilin/rt/lifted.hpp; do
    [ -f "$top/$f" ] && [ -s "$top/$f" ] || fail "missing or empty: $f"
done
if [ -n "$expected_version" ]; then
    actual_version=$(cat "$kit/VERSION")
    [ "$actual_version" = "$expected_version" ] || fail "kit VERSION is $actual_version, expected $expected_version"
fi
for f in "Play $title" kit/qilin kit/qilin-disc kit/qilin-dsp kit/toolchain/zig/zig; do [ -x "$top/$f" ] || fail "$f isn't executable"; done
zig_link=$(find "$kit/toolchain/zig" -type l -print -quit) || fail "could not inspect the bundled Zig toolchain"
[ -z "$zig_link" ] || fail "the bundled Zig toolchain is not self-contained: $zig_link"
ls "$kit"/lib/lib*_kit.a > /dev/null || fail "no kit/lib/lib<game>_kit.a"
# The lift takes main.dol's own build's plan (GM4E01's or GM4P01's) from kit/plans.
grep -q '^step\.2=.*--plans {kit}/plans ' "$kit/game.txt" || fail "game.txt's step.2 doesn't take its plan from kit/plans (--plans)"
[ -n "$(ls "$top/LICENSES")" ] || fail "LICENSES is empty"
for f in zig/LICENSE zig/lib/libcxx/LICENSE.TXT SDL3/LICENSE.txt "Dear ImGui/LICENSE.txt" volk/LICENSE.md mkdd-decomp/LICENSE.txt SMAA/LICENSE.txt FidelityFX-FSR/license.txt FidelityFX-SDK/LICENSE.txt; do
    [ -s "$top/LICENSES/$f" ] || fail "no LICENSES/$f"
done
head -c 8 "$kit/icon.png" | od -An -tx1 | tr -d ' \n' | grep -q '^89504e470d0a1a0a$' || fail "kit/icon.png isn't a PNG"
# files.txt names every file, and only those.
(cd "$top" && find . -type f) > "$scratch/present.raw" || fail "scanning the kit for files.txt failed"
LC_ALL=C sort "$scratch/present.raw" > "$scratch/present.sorted"
sed 's|^\./||' "$scratch/present.sorted" > "$scratch/present.txt"
LC_ALL=C sort "$kit/files.txt" > "$scratch/listed.txt"
cmp -s "$scratch/present.txt" "$scratch/listed.txt" || { diff "$scratch/listed.txt" "$scratch/present.txt" | head -20; fail "kit/files.txt doesn't match the files"; }
echo "layout: ok ($(wc -l < "$kit/files.txt") files)"

# zig, with a cache of its own, as on a player's computer the first time.
export ZIG_GLOBAL_CACHE_DIR="$scratch/zig-cache" ZIG_LOCAL_CACHE_DIR="$scratch/zig-cache"
zig="$kit/toolchain/zig/zig"
zig_version=$("$zig" c++ --version) || fail "the bundled Zig compiler version check failed"
[ -n "$zig_version" ] || fail "the bundled Zig compiler reported no version"
printf '%s\n' "$zig_version" | sed -n '1p'

# build-flags.txt as the launcher reads it (build.cpp): `name = value`, $kit the kit.
flags_file="$kit/build-flags.txt"
flag() { smoke_flag_value "$1" "$flags_file" || true; }
default_game=$(smoke_flag_value game "$kit/game.txt" || true)
compile_cc() (
    compile_flags=$1
    shift
    smoke_build "$kit" "$default_game" "$compile_flags" '' "$zig" c++ "$@"
)
link_cc() (
    link_game=$1
    shift
    smoke_build "$kit" "${link_game:-$default_game}" "$ldflags" "$libs" "$zig" c++ "$@"
)

cxxflags=$(flag cxxflags)
native=$(flag native)
ldflags=$(flag ldflags)
libs=$(flag libs)
[ -n "$cxxflags" ] && [ -n "$libs" ] || fail "build-flags.txt has no cxxflags or libs"
[ -n "$native" ] || fail "build-flags.txt has no native line"
# The target named, for compiling and linking: not this system's own, whatever it is (CMakeLists.txt).
for f in "$cxxflags" "$ldflags"; do
    case $f in *"-target $(uname -m)-linux-gnu.$floor "*) ;; *) fail "build-flags.txt doesn't name the target (glibc $floor): $f" ;; esac
done
echo "native: $native"

cat > "$scratch/hello.cpp" <<'EOF'
#include <atomic>
#include <cstdio>
#include <expected>
#include <string>
#include <thread>
#include <vector>
static std::expected<int, std::string> half(int n) {
    if (n % 2) return std::unexpected(std::string("odd"));
    return n / 2;
}
int main() {
#if defined(__aarch64__) && defined(__ARM_FEATURE_SVE)
    // The instructions the compiler was told of, used even where this small test's loops would not
    // be vectorised: no ARM64 player may get them (MetropolisStreetRacer--QilinRecomp#4).
    asm volatile("cntb x9" ::: "x9");
#endif
    std::vector<std::thread> pool;
    std::atomic<int> sum{0};
    for (int i = 0; i < 4; ++i) pool.emplace_back([&sum, i] { sum += i; });
    for (auto& t : pool) t.join();
    try { throw std::string("caught"); } catch (const std::string& what) { if (what != "caught") return 1; }
    const auto h = half(84);
    std::printf("hello %d %s\n", h ? *h + sum.load() : -1, half(3) ? "?" : half(3).error().c_str());
    return 0;
}
EOF
cd "$scratch"
# shellcheck disable=SC2086
compile_cc "$cxxflags $native" -c hello.cpp -o hello.o
# shellcheck disable=SC2086
link_cc '' -o hello hello.o
hello=$(./hello) || fail "the compiled sample exited with status $?"
[ "$hello" = "hello 48 odd" ] || fail "the compiled program said: $hello"
echo "compile, link and run: ok"

# The kit's library with empty function tables (and the DSP's empty program
# table, as gen/dsp_ucode.cpp would fill it): the launcher's link. Started
# with no disc, the stand-in game stops at once with its usage (exit 2,
# mkdd/src/main.cpp), having loaded everything it links.
# shellcheck disable=SC2086
compile_cc "$cxxflags $native" -c "$here/link_check.cpp" -o link_check.o
# shellcheck disable=SC2086
compile_cc "$cxxflags $native" -c "$here/../../mkdd/src/dsp_no_ucode.cpp" -o dsp_no_ucode.o
# shellcheck disable=SC2086
link_cc '' -o "$exe" link_check.o dsp_no_ucode.o
set +e
"./$exe" > run.txt 2>&1
code=$?
set -e
[ "$code" -eq 2 ] && grep -q '^usage: ' run.txt || { cat run.txt; fail "the stand-in game ended with $code, not its usage"; }
# SDL3 is built without a word when libusb's headers aren't there, and then reads no Switch 2 controller.
grep -aq 'libusb-1\.0\.so' "$exe" || fail "SDL3 in $exe was built without libusb (Switch 2 controllers)"
echo "kit link: ok ($(du -h "$exe" | cut -f1))"

if [ "${QILIN_ARM64_BASELINE_TEST:-0}" = 1 ]; then
    command -v qemu-aarch64 >/dev/null || fail "ARM64 baseline check needs qemu-aarch64"
    # A negative control proves that the emulator really rejects the extension
    # implicated in MetropolisStreetRacer--QilinRecomp#4; merely running on a
    # modern ARM build runner cannot.
    cat > sve-control.cpp <<'EOF'
int main() { asm volatile("cntb x9" ::: "x9"); return 0; }
EOF
    # shellcheck disable=SC2086
    compile_cc "$cxxflags" -mcpu=cortex_x3 -c sve-control.cpp -o sve-control.o
    # shellcheck disable=SC2086
    link_cc '' -o sve-control sve-control.o
    set +e
    (ulimit -c 0; qemu-aarch64 -cpu cortex-a53 ./sve-control) > sve-control.txt 2>&1
    code=$?
    set -e
    [ "$code" -eq 132 ] || { cat sve-control.txt; fail "SVE negative control ended with $code instead of SIGILL (132)"; }
    echo "baseline ARM64 negative control: unsupported SVE is rejected"
    [ "$(qemu-aarch64 -cpu cortex-a53 ./hello)" = "hello 48 odd" ] || fail "compiled C++ program does not run on baseline ARM64"
    for program in "$exe"; do
        set +e
        qemu-aarch64 -cpu cortex-a53 "./$program" > baseline-run.txt 2>&1
        code=$?
        set -e
        [ "$code" -eq 2 ] && grep -q '^usage: ' baseline-run.txt || { cat baseline-run.txt; fail "baseline ARM64: the stand-in $program ended with $code, not its usage"; }
    done
    echo "baseline ARM64: what was compiled and linked runs without SVE/LSE"
fi

# The launcher starts, inside a frontend's AppImage too, and says what it can do (no window).
"$top/Play $title" --help | grep -q -e '--setup' || fail "the launcher doesn't start"
APPDIR=/tmp/.mount_smoke LD_LIBRARY_PATH=/tmp/.mount_smoke/usr/lib "$top/Play $title" --help | grep -q -e '--setup' ||
    fail "the launcher doesn't start from an AppImage"
echo "launcher: starts"

# The recompiler starts and answers the launcher's identify contract: JSON
# on standard output, exit 2 for what isn't a disc image (a two-byte file,
# an empty folder). The disc tool and the DSP's lifter start (their usage,
# exit 2).
"$kit/qilin" --version
for tool in qilin-disc qilin-dsp; do
    set +e
    "$kit/$tool" > tool.txt 2>&1
    code=$?
    set -e
    [ "$code" -eq 2 ] && grep -q 'usage' tool.txt || { cat tool.txt; fail "$tool ended with $code, not its usage"; }
done
printf '\011\000' > standin.bin
mkdir "empty folder"
for input in standin.bin "empty folder"; do
    set +e
    "$kit/qilin" identify "$input" --json > identify.json 2> identify.log
    code=$?
    set -e
    python3 "$here/check-identify.py" "$code" identify.json ||
        { cat identify.json identify.log; fail "qilin identify did not report an unreadable disc for $input"; }
done
echo "recompiler: ok"

# The packaged executables must match this Linux architecture, the oldest
# supported glibc and the system library set.
arch=$(uname -m)
case $arch in
    x86_64) expected_machine='Advanced Micro Devices X86-64' ;;
    aarch64) expected_machine=AArch64 ;;
    *) fail "unsupported Linux architecture: $arch" ;;
esac
for f in "$top/Play $title" "$kit/qilin" "$kit/qilin-disc" "$kit/qilin-dsp" "$scratch/$exe"; do
    header=$(LC_ALL=C readelf -hW "$f") || fail "can't read the ELF header from $f"
    machine=$(printf '%s\n' "$header" | sed -n 's/^[[:space:]]*Machine:[[:space:]]*//p')
    [ "$machine" = "$expected_machine" ] ||
        fail "$(basename "$f") has ELF machine ${machine:-unknown}, expected $expected_machine"
    versions=$(LC_ALL=C readelf -VW "$f") || fail "can't read ELF version requirements from $f"
    # The version-needs section includes loader ABIs without dynamic symbols.
    # glibc first supported DT_RELR in 2.36.
    minimums=$(printf '%s\n' "$versions" | LC_ALL=C awk '
        /^Version .* section / { needs = /^Version needs section / }
        needs && $2 == "Name:" && $3 ~ /^GLIBC_/ {
            if ($3 == "GLIBC_ABI_DT_RELR") print "2.36"
            else if ($3 ~ /^GLIBC_[0-9]+(\.[0-9]+)+$/) print substr($3, 7)
            else { print "Unrecognized glibc requirement " $3 > "/dev/stderr"; unknown = 1 }
        }
        END { if (unknown) exit 1 }
    ') || fail "could not determine the required glibc version for $f"
    newest=$(printf '%s\n' "$minimums" | LC_ALL=C sort -uV | tail -1)
    [ "$(printf '%s\n%s\n' "$newest" "$floor" | LC_ALL=C sort -V | tail -1)" = "$floor" ] || fail "$(basename "$f") needs glibc $newest (newer than $floor)"
    dynamic=$(LC_ALL=C readelf -d "$f") || fail "can't read dynamic section from $f"
    needed=$(printf '%s\n' "$dynamic" | sed -n 's/.*(NEEDED).*\[\(.*\)\]/\1/p' | tr '\n' ' ')
    for n in $needed; do
        case $n in
        libc.so.*|libm.so.*|libdl.so.*|libpthread.so.*|librt.so.*|ld-linux*.so.*) ;;
        *) fail "$(basename "$f") needs $n from the system" ;;
        esac
    done
    echo "$(basename "$f"): newest glibc requirement ${newest:-none}, system libraries: ${needed:-none}"
done
echo "smoke test: passed"
