#!/bin/sh
# trim-zig.sh <zig release, unpacked> <destination> <x86_64|aarch64>
# Copies what `zig c++` needs from a zig release to compile and link programs for Linux with glibc
# on that processor: 16,700 files of 190 MB become about 2,850 of 20 MB beside the zig program.
# Only for links with -nostdlib++ -rtlib=none and the libraries zig-libraries.sh made: the sources zig
# would compile them from are left out too.
# Every file left out is one less for a player to download, for a Raspberry Pi's memory card to
# unpack, and for the launcher to look at before it takes a compiled file from its cache.
set -eu
unset CDPATH
if [ "$#" -ne 3 ] || [ ! -x "$1/zig" ] || [ ! -d "$1/lib" ] || [ -z "$2" ]; then
    echo "Usage: trim-zig.sh <zig folder> <destination> <x86_64|aarch64>" >&2
    exit 2
fi
case $3 in
    x86_64) family=x86; intrinsics=arm ;;
    aarch64) family=aarch64; intrinsics=x86 ;;
    *) echo "trim-zig.sh: no such processor: $3" >&2; exit 2 ;;
esac
[ ! -e "$2" ] || { echo "trim-zig.sh: already there: $2" >&2; exit 2; }
# Resolve links in the copy: pruning a linked lib tree would otherwise remove files from the source
# installation, and a linked compiler may not exist once the archive is unpacked elsewhere.
cp -RLp "$1" "$2"
z=$2
# Documentation, the thread sanitizer, the fuzzer, zig's own build system, other systems' C libraries.
rm -rf "$z/doc" "$z/lib/docs" "$z/lib/init" "$z/lib/build-web" "$z/lib/lldb" "$z/lib/libtsan" "$z/lib/fuzzer.zig" \
       "$z/lib/libc/mingw" "$z/lib/libc/darwin" "$z/lib/libc/wasi" "$z/lib/libc/musl" \
       "$z/lib/libc/freebsd" "$z/lib/libc/netbsd" "$z/lib/libc/openbsd"
# The headers of other systems, of the musl C library, and of other processors.
for d in "$z"/lib/libc/include/*; do
    case ${d##*/} in
    any-linux-any|generic-glibc|"$family"-linux-any|"$family"-linux-gnu) ;;
    *) rm -rf "$d" ;;
    esac
done
# The kernel's headers for devices and network filters: neither glibc's headers nor the C++ library's name them.
(cd "$z/lib/libc/include/any-linux-any"
 rm -rf cxl drm fwctl misc mtd rdma regulator scsi sound video xen
 cd linux
 rm -rf android can cifs counter dvb genwqe hsi iio media mmc netfilter netfilter_arp netfilter_bridge netfilter_ipv4 netfilter_ipv6 \
        nfsd raid spi sunrpc surface_aggregator tc_act tc_ematch usb)
# What the C++ library and the compiler runtime are compiled from (their licences stay). std.zig alone
# stays of zig's library: it is how zig knows its folder.
for d in std compiler_rt compiler libcxx/src libcxxabi/src libunwind/src; do
    [ -d "$z/lib/$d" ] || continue
    find "$z/lib/$d" -type f ! -iname 'LICENSE*' ! -path "$z/lib/std/std.zig" -exec rm -f {} +
    find "$z/lib/$d" -depth -type d -empty -exec rmdir {} \;
done
rm -rf "$z/lib/c" "$z/lib/c.zig" "$z/lib/zig.h" "$z/lib/compiler_rt.zig" "$z/lib/ubsan_rt.zig"
# The compiler's own headers for processors and languages that aren't here.
(cd "$z/lib/include"
 rm -rf cuda_wrappers hlsl openmp_wrappers ppc_wrappers llvm_libc_wrappers llvm_offload_wrappers zos_wrappers
 rm -f altivec.h amo.h andes_vector.h hexagon_*.h hvx_*.h htmintrin.h htmxlintrin.h larchintrin.h lasxintrin.h lsxintrin.h \
       msa.h riscv_*.h s390intrin.h sifive_vector.h spirvintrin.h __clang_spirv_builtins.h vecintrin.h velintrin*.h wasm_simd128.h \
       arm_cde.h arm_cmse.h arm_mve.h
 if [ "$intrinsics" = arm ]; then
     rm -f arm_*.h arm64intr.h armintr.h
 else
     # (Kept: the plain headers. x86's intrinsics are all named so.)
     rm -f ./*mmintrin.h avx*.h amx*.h ./*intrin.h intrin0.h cpuid.h cet.h mm3dnow.h mm_malloc.h
 fi)
for f in zig LICENSE lib/std/std.zig lib/include/stddef.h lib/include/stdatomic.h \
         lib/libcxx/include/vector lib/libcxxabi/include/cxxabi.h \
         lib/libc/glibc/abilists lib/libc/include/generic-glibc/stdio.h lib/libc/include/any-linux-any/linux/errno.h; do
    [ -s "$z/$f" ] || { echo "trim-zig.sh: missing from the zig release: $f" >&2; exit 1; }
done
