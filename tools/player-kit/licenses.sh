# The licences every download carries (sourced by package.sh,
# package-linux.sh and package-macos.sh, which add their compiler's or
# MoltenVK's): project_licenses <LICENSES folder>, with $root (the source),
# $build (the build folder) and $PACKAGE set; crlf=1 gives the project's own
# texts Windows line ends.
#   <PACKAGE>/LICENSE.txt      this project (all rights reserved)
#   mkdd-decomp/               third_party/mkdd (CC0 1.0): the PAL build's
#                              symbols and splits, a check on the names that
#                              placed kit/plan.tsv's and kit/plans/'s libraries
#   SDL3/, Dear ImGui/, Vulkan-Headers/, volk/
#                              what the launcher and the game's runtime are built with
#   SMAA/, FidelityFX-FSR/     compiled into the runtime: SMAA's tables and
#                              shaders, FSR 1's shaders and constants
#   FidelityFX-SDK/            compiled into the runtime: FSR 3's shaders
#                              (third_party/fsr3)
#   libchdr/                   the disc reader's decompressors for GCZ, WIA
#                              and RVZ images: libchdr's, the LZMA SDK's,
#                              miniz's and zstd's licences
#   bzip2/                     the WIA and RVZ bzip2 decompressor
project_licenses() (
    lic=$1
    cr=$(printf '\r')
    to_text() { if [ "${crlf:-0}" = 1 ]; then sed "s/$cr\$//; s/\$/$cr/" "$1"; else cat "$1"; fi; }
    cache_value() { sed -n "s/^$1:[^=]*=//p" "$build/CMakeCache.txt"; }
    deps_dir=$(cache_value FETCHCONTENT_BASE_DIR) || exit
    deps_dir=${deps_dir:-$build/_deps}
    dependency_source() {
        source_dir=$(cache_value "FETCHCONTENT_SOURCE_DIR_$1") || return
        printf '%s\n' "${source_dir:-$deps_dir/$2-src}"
    }
    mkdir -p "$lic/$PACKAGE" "$lic/mkdd-decomp" "$lic/SDL3" "$lic/Dear ImGui" "$lic/Vulkan-Headers" "$lic/volk" "$lic/SMAA" "$lic/FidelityFX-FSR" "$lic/FidelityFX-SDK" "$lic/libchdr"
    to_text "$root/LICENSE" > "$lic/$PACKAGE/LICENSE.txt"  # all rights reserved
    to_text "$root/third_party/mkdd/LICENSE" > "$lic/mkdd-decomp/LICENSE.txt"  # CC0 1.0
    {
        echo "kit/plan.tsv and kit/plans/<ID>/plan.tsv, the plans of which parts of main.dol"
        echo "are recompiled and which are replaced, name the libraries in their ranges."
        echo "GM4E01's names were checked, and GM4P01's (the European release) derived from,"
        echo "the symbols and splits of the Mario Kart: Double Dash!! decompilation"
        echo "(https://github.com/doldecomp/mkdd, commit 0c3baef1ba96867f4ebbcdde02f7a43624224a85),"
        echo "which the project keeps in third_party/mkdd under CC0 1.0: LICENSE.txt here."
    } > "$lic/mkdd-decomp/README.txt.tmp"
    to_text "$lic/mkdd-decomp/README.txt.tmp" > "$lic/mkdd-decomp/README.txt"
    rm "$lic/mkdd-decomp/README.txt.tmp"
    sdl=$(dependency_source SDL3 sdl3) || exit
    imgui=$(dependency_source IMGUI imgui) || exit
    vulkan=$(dependency_source VULKANHEADERS vulkanheaders) || exit
    volk=$(dependency_source VOLK volk) || exit
    cp "$sdl/LICENSE.txt" "$lic/SDL3/"
    cp "$imgui/LICENSE.txt" "$lic/Dear ImGui/"
    found_vulkan_license=no
    for f in "$vulkan"/LICENSE*; do
        [ -f "$f" ] || continue
        [ -s "$f" ] || { echo "no licence text: $f" >&2; exit 1; }
        cp "$f" "$lic/Vulkan-Headers/"
        found_vulkan_license=yes
    done
    [ "$found_vulkan_license" = yes ] || { echo "no Vulkan-Headers licence in $vulkan" >&2; exit 1; }
    if [ -d "$vulkan/LICENSES" ]; then
        mkdir -p "$lic/Vulkan-Headers/LICENSES"
        found_vulkan_license=no
        for f in "$vulkan"/LICENSES/*; do
            [ -f "$f" ] || continue
            [ -s "$f" ] || { echo "no licence text: $f" >&2; exit 1; }
            cp "$f" "$lic/Vulkan-Headers/LICENSES/"
            found_vulkan_license=yes
        done
        [ "$found_vulkan_license" = yes ] || { echo "no licence text in $vulkan/LICENSES" >&2; exit 1; }
    fi
    cp "$volk/LICENSE.md" "$lic/volk/"
    # (Fetched and checked by CMake: host/shaders/post/third_party.txt.)
    cp "$build/_deps/qilin_post/smaa/LICENSE.txt" "$lic/SMAA/"
    cp "$build/_deps/qilin_post/fsr1/license.txt" "$lic/FidelityFX-FSR/"
    to_text "$root/third_party/fsr3/LICENSE.txt" > "$lic/FidelityFX-SDK/LICENSE.txt"  # MIT
    # libchdr's bundled decompressors (GCZ, WIA, RVZ images: disc/src/compressed_disc.cpp): libchdr's
    # licence, the LZMA SDK's, miniz's (from miniz.c) and zstd's (downloaded by CMake: libchdr lacks it).
    chdr=$(dependency_source LIBCHDR libchdr) || exit
    cp "$chdr/LICENSE.txt" "$lic/libchdr/LICENSE.txt"
    cp "$chdr"/deps/lzma-*/LICENSE "$lic/libchdr/LZMA-LICENSE.txt"
    sed -n '/This is free and unencumbered/,/unlicense.org/p' "$chdr"/deps/miniz-*/miniz.c > "$lic/libchdr/miniz-LICENSE.txt"
    cp "$build/_deps/zstd-LICENSE.txt" "$lic/libchdr/zstd-LICENSE.txt"
    mkdir -p "$lic/bzip2"
    cp "$build/_deps/bzip2-LICENSE.txt" "$lic/bzip2/LICENSE.txt"
    for f in "$lic/$PACKAGE/LICENSE.txt" "$lic/mkdd-decomp/LICENSE.txt" "$lic/SDL3/LICENSE.txt" "$lic/Dear ImGui/LICENSE.txt" "$lic/volk/LICENSE.md" \
             "$lic/SMAA/LICENSE.txt" "$lic/FidelityFX-FSR/license.txt" "$lic/FidelityFX-SDK/LICENSE.txt" \
             "$lic/libchdr/LICENSE.txt" "$lic/libchdr/LZMA-LICENSE.txt" "$lic/libchdr/miniz-LICENSE.txt" "$lic/libchdr/zstd-LICENSE.txt" "$lic/bzip2/LICENSE.txt"; do
        [ -s "$f" ] || { echo "no licence text: $f" >&2; exit 1; }
    done
)
