#!/bin/sh
# trim-toolchain.sh <llvm-mingw for Windows, unpacked> <destination>
# Copies what compiling and linking x86_64 Windows programs needs from an
# llvm-mingw release (about 700 MB) to <destination> (about 300 MB): the
# clang driver and its libraries, lld, the C/C++ headers, the x86_64 runtime
# libraries, and the licences. Other targets, debuggers, tools and docs stay out.
set -eu
unset CDPATH
if [ "$#" -ne 2 ] || [ -z "$1" ] || [ -z "$2" ]; then
    echo "Usage: trim-toolchain.sh <llvm-mingw folder> <destination>" >&2
    exit 2
fi
src=$(cd -- "$1" && pwd -P) || exit 2
resource=
builtins=libclang_rt.builtins-x86_64.a
for dir in "$src"/lib/clang/*; do
    [ -d "$dir/include" ] && [ -s "$dir/lib/windows/$builtins" ] || continue
    [ -z "$resource" ] || { echo "More than one x86-64 Clang resource directory in $src/lib/clang" >&2; exit 1; }
    resource=$dir
done
[ -n "$resource" ] || { echo "No x86-64 Clang resource directory in $src/lib/clang" >&2; exit 1; }
version=${resource##*/}
destination=$2
bin=$src/bin
target=$src/x86_64-w64-mingw32
set -- "$bin/clang.exe" "$bin/clang++.exe" "$bin/x86_64-w64-mingw32-clang.exe" "$bin/x86_64-w64-mingw32-clang++.exe" \
       "$bin/ld.lld.exe" "$bin"/libLLVM-*.dll "$bin/libclang-cpp.dll" "$bin/libc++.dll" "$bin/libunwind.dll" \
       "$bin"/clang-[0-9]*.exe "$bin/mingw32-common.cfg" "$bin"/x86_64-*.cfg
for file in "$@" "$src/include/stdio.h" "$resource/include/stddef.h" "$target/lib/crt2.o" "$target/lib/libc++.a" \
            "$src/LICENSE.TXT" "$target"/share/mingw32/COPYING*; do
    [ -f "$file" ] && [ -s "$file" ] ||
        { echo "Compiler bundle input is missing or empty: ${file#"$src/"}" >&2; exit 1; }
done

reject_inside_source() {
    case "${1%/}/" in
        "${src%/}/"*)
            echo "Compiler bundle destination must be outside the source: $destination" >&2
            exit 2
            ;;
    esac
}

parent=$(dirname -- "$destination")
# Check the nearest existing parent before mkdir can put staging paths in the input tree.
existing_parent=$parent
while [ ! -d "$existing_parent" ]; do
    existing_parent=$(dirname -- "$existing_parent")
done
resolved_parent=$(cd -- "$existing_parent" && pwd -P) || exit 2
reject_inside_source "$resolved_parent"
parent=$(mkdir -p -- "$parent" && cd -- "$parent" && pwd -P) || exit 2
output=$parent/$(basename -- "$destination")
if [ -d "$output" ]; then
    output=$(cd -- "$output" && pwd -P) || exit 2
    parent=$(dirname -- "$output")
elif [ -e "$output" ] || [ -L "$output" ]; then
    echo "Compiler bundle destination must be a directory: $output" >&2
    exit 2
fi
case "$src/" in
    "$output/"*)
        echo "Compiler bundle destination must not contain the source: $output" >&2
        exit 2
        ;;
esac
[ "$output" != / ] || { echo "The filesystem root cannot be a compiler bundle destination" >&2; exit 2; }
reject_inside_source "$output"

stage=$(mktemp -d "$parent/.qilin-toolchain.XXXXXXXX")
dst=$stage/bundle
published=no
cleanup() {
    if [ "$published" = no ] && [ -d "$stage/previous" ]; then
        if [ -e "$output" ] || [ -L "$output" ] || ! mv -T -- "$stage/previous" "$output"; then
            echo "Previous compiler bundle preserved at $stage/previous" >&2
            return
        fi
    fi
    rm -rf -- "$stage"
}
trap cleanup EXIT
mkdir -p "$dst/bin" "$dst/lib" "$dst/licenses"
cp -p "$@" "$dst/bin/"
# Materialize linked headers and libraries in the portable bundle.
cp -RLp "$src/include" "$dst/"
find "$dst/include" -name '*.idl' -delete      # interface sources: headers made from them are kept
mkdir -p "$dst/x86_64-w64-mingw32"
cp -RLp "$target/lib" "$dst/x86_64-w64-mingw32/"
mkdir -p "$dst/lib/clang/$version/lib/windows"
cp -RLp "$resource/include" "$dst/lib/clang/$version/"
# (Not the compiler's headers for processors and languages that aren't Windows x86-64's.)
(cd "$dst/lib/clang/$version/include"
 rm -rf cuda_wrappers hlsl openmp_wrappers ppc_wrappers llvm_libc_wrappers llvm_offload_wrappers zos_wrappers
 rm -f altivec.h amo.h andes_vector.h arm_*.h arm64intr.h armintr.h hexagon_*.h hvx_*.h htmintrin.h htmxlintrin.h larchintrin.h lasxintrin.h \
       lsxintrin.h msa.h opencl-c*.h riscv_*.h s390intrin.h sifive_vector.h spirvintrin.h __clang_spirv_builtins.h __clang_cuda_*.h __clang_hip_*.h \
       vecintrin.h velintrin*.h wasm_simd128.h)
cp -p "$resource/lib/windows/$builtins" "$dst/lib/clang/$version/lib/windows/"
cp -p "$src/LICENSE.TXT" "$dst/licenses/LLVM-LICENSE.TXT"
cp -p "$target"/share/mingw32/COPYING* "$dst/licenses/"

if [ -d "$output" ]; then mv -T -- "$output" "$stage/previous"; fi
mv -T -- "$dst" "$output"
published=yes
