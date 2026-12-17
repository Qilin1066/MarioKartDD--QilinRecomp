# The licences every download carries (sourced by package.sh,
# package-linux.sh and package-macos.sh, which add their compiler's or
# MoltenVK's): project_licenses <LICENSES folder>, with $root (the source),
# $build (the build folder) and $PACKAGE set; crlf=1 gives the project's own
# texts Windows line ends.
#   <PACKAGE>/LICENSE.txt      this project (GPL-3.0)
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
project_licenses() {
    lic=$1
    to_text() { if [ "${crlf:-0}" = 1 ]; then sed 's/$/\r/' "$1"; else cat "$1"; fi; }
    mkdir -p "$lic/$PACKAGE" "$lic/mkdd-decomp" "$lic/SDL3" "$lic/Dear ImGui" "$lic/Vulkan-Headers" "$lic/volk" "$lic/SMAA" "$lic/FidelityFX-FSR" "$lic/FidelityFX-SDK" "$lic/libchdr"
    to_text "$root/LICENSE" > "$lic/$PACKAGE/LICENSE.txt"  # GPL-3.0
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
    cp "$build/_deps/sdl3-src/LICENSE.txt" "$lic/SDL3/"
    imgui=$(sed -n 's/^FETCHCONTENT_SOURCE_DIR_IMGUI:PATH=//p' "$build/CMakeCache.txt")
    [ -n "$imgui" ] || imgui="$build/_deps/imgui-src"
    cp "$imgui/LICENSE.txt" "$lic/Dear ImGui/"
    cp "$build/_deps/vulkanheaders-src/LICENSE.md" "$lic/Vulkan-Headers/" 2>/dev/null || cp "$build/_deps/vulkanheaders-src/LICENSE"* "$lic/Vulkan-Headers/"
    cp "$build/_deps/volk-src/LICENSE.md" "$lic/volk/"
    # (Fetched and checked by CMake: host/shaders/post/third_party.txt.)
    cp "$build/_deps/qilin_post/smaa/LICENSE.txt" "$lic/SMAA/"
    cp "$build/_deps/qilin_post/fsr1/license.txt" "$lic/FidelityFX-FSR/"
    to_text "$root/third_party/fsr3/LICENSE.txt" > "$lic/FidelityFX-SDK/LICENSE.txt"  # MIT
    # libchdr's bundled decompressors (GCZ, WIA, RVZ images: disc/src/compressed_disc.cpp): libchdr's
    # licence, the LZMA SDK's, miniz's (from miniz.c) and zstd's (downloaded by CMake: libchdr lacks it).
    chdr=$(sed -n 's/^FETCHCONTENT_SOURCE_DIR_LIBCHDR:PATH=//p' "$build/CMakeCache.txt")
    [ -n "$chdr" ] || chdr="$build/_deps/libchdr-src"
    cp "$chdr/LICENSE.txt" "$lic/libchdr/LICENSE.txt"
    cp "$chdr"/deps/lzma-*/LICENSE "$lic/libchdr/LZMA-LICENSE.txt"
    sed -n '/This is free and unencumbered/,/unlicense.org/p' "$chdr"/deps/miniz-*/miniz.c > "$lic/libchdr/miniz-LICENSE.txt"
    cp "$build/_deps/zstd-LICENSE.txt" "$lic/libchdr/zstd-LICENSE.txt"
    for f in "$lic/$PACKAGE/LICENSE.txt" "$lic/mkdd-decomp/LICENSE.txt" "$lic/SDL3/LICENSE.txt" "$lic/Dear ImGui/LICENSE.txt" "$lic/volk/LICENSE.md" \
             "$lic/SMAA/LICENSE.txt" "$lic/FidelityFX-FSR/license.txt" "$lic/FidelityFX-SDK/LICENSE.txt" \
             "$lic/libchdr/LICENSE.txt" "$lic/libchdr/LZMA-LICENSE.txt" "$lic/libchdr/miniz-LICENSE.txt" "$lic/libchdr/zstd-LICENSE.txt"; do
        [ -s "$f" ] || { echo "no licence text: $f" >&2; exit 1; }
    done
}
