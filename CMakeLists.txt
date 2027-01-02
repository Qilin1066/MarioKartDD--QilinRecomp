cmake_minimum_required(VERSION 3.25)
include("${CMAKE_CURRENT_LIST_DIR}/cmake/pinned_sources.cmake")
# macOS: what players run (the runtime) is built for macOS 10.15, the oldest
# macOS a Vulkan 1.3 MoltenVK runs on; so runtime code avoids std::format,
# which Apple's libc++ only has from 13.3. The developer tools (qilin, the
# tests) need 13.3 and are built for it.
# iPadOS and iOS (-DCMAKE_SYSTEM_NAME=iOS, tools/player-kit/ios.cmake): iOS
# 16, the oldest the iOS kit is built for (docs/runtime.md, "iPadOS and iOS").
if(CMAKE_SYSTEM_NAME STREQUAL "iOS" AND NOT CMAKE_OSX_DEPLOYMENT_TARGET)
    set(CMAKE_OSX_DEPLOYMENT_TARGET 16.0 CACHE STRING "oldest iOS the runtime runs on")
endif()
if(APPLE AND NOT CMAKE_OSX_DEPLOYMENT_TARGET)
    set(CMAKE_OSX_DEPLOYMENT_TARGET 10.15 CACHE STRING "oldest macOS the runtime runs on")
endif()
# The single source of the version number (see CHANGELOG.md for the scheme).
project(MarioKartDDQilinRecomp VERSION 0.10.2 LANGUAGES C CXX)

# ---- Language: C++23 everywhere (recompiler, runtime, generated code) ----
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
# No C++ modules anywhere: without this, Ninja builds scan every C++ source
# for them with clang-scan-deps, which zig's Clang (the Linux download's
# compiler, and a Windows PC's without LLVM) doesn't have.
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
endif()

# Minimum compilers for the C++23 language and library features we use:
# GCC 14, Clang 19, Xcode 16 (AppleClang 16), Visual Studio 2022 17.10
# (std::expected, std::print, std::ranges, std::string::contains).
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU" AND CMAKE_CXX_COMPILER_VERSION VERSION_LESS 14)
    message(FATAL_ERROR "GCC ${CMAKE_CXX_COMPILER_VERSION} is too old: C++23 <print> needs GCC 14 or newer")
elseif(CMAKE_CXX_COMPILER_ID STREQUAL "Clang" AND CMAKE_CXX_COMPILER_VERSION VERSION_LESS 19)
    # Clang 18 lacks the C++20 concepts level libstdc++ requires for std::expected.
    message(FATAL_ERROR "Clang ${CMAKE_CXX_COMPILER_VERSION} is too old: needs Clang 19 or newer")
elseif(CMAKE_CXX_COMPILER_ID STREQUAL "AppleClang" AND CMAKE_CXX_COMPILER_VERSION VERSION_LESS 16)
    message(FATAL_ERROR "AppleClang ${CMAKE_CXX_COMPILER_VERSION} is too old: needs Xcode 16 or newer")
elseif(MSVC AND MSVC_VERSION LESS 1940)
    message(FATAL_ERROR "MSVC ${MSVC_VERSION} is too old: needs Visual Studio 2022 17.10 or newer")
endif()
if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "64-bit hosts only (see docs/roadmap-and-design-targets.md)")
endif()

option(QILIN_WERROR "Treat warnings in our own code as errors" OFF)
# Symbols for MKDD_PROFILE's report on Windows (tools/analysis/profile_report.py): with MSVC,
# everything is compiled with /Zi and linked with /DEBUG, beside the executable's PDB. /OPT:REF
# and /OPT:ICF, which /DEBUG would turn off, are kept, so the code is the release build's. Off:
# the builds that are shipped have none.
option(QILIN_PROFILE_SYMBOLS "MSVC: a PDB for the profiler's report (/Zi, /DEBUG; the same code)" OFF)
if(MSVC AND QILIN_PROFILE_SYMBOLS)
    add_compile_options(/Zi)
    add_link_options(/DEBUG /OPT:REF /OPT:ICF)
endif()
if(ANDROID)
    # arm64-v8a for phones; x86_64 only for CI's emulator self-test APK
    # (tools/player-kit/build-android-apk.sh).
    if(NOT CMAKE_ANDROID_ARCH_ABI MATCHES "^(arm64-v8a|x86_64)$")
        message(FATAL_ERROR "the experimental Android kit supports arm64-v8a (and x86_64 for CI's self-test) only")
    endif()
    set(CMAKE_POSITION_INDEPENDENT_CODE ON)
    add_compile_definitions(QILIN_ANDROID=1)
endif()
# iPadOS and iOS: the game's runtime only (the iOS kit, target mkdd_ios_kit),
# for a device or the Simulator, as Toy Commander's and Billy Hatcher's. QILIN_IOS is defined for
# every compile: the host layer's iOS side (host/src/ios.cpp), the disc from
# the app's Documents (mkdd/src/main.cpp).
if(CMAKE_SYSTEM_NAME STREQUAL "iOS")
    set(QILIN_IOS ON)
    add_compile_definitions(QILIN_IOS=1)
else()
    set(QILIN_IOS OFF)
endif()

# Floating point is bit-exact with the guest: the host compiler must not fuse
# a multiply and an add on its own (Broadway's fmadd family is fused, and is
# written as std::fma; nothing else is).
if(NOT MSVC)
    add_compile_options(-ffp-contract=off)
endif()

# Sanitizers (GCC and Clang): -DQILIN_SANITIZE=address,undefined builds everything with them,
# and the first report stops the program. The code lifted from the game is left out unless
# QILIN_SANITIZE_LIFTED is on (32 large files: several times the build time); the lifter's output
# is covered either way by the differential test, whose lifted code always gets them.
set(QILIN_SANITIZE "" CACHE STRING "Sanitizers to build with, e.g. address,undefined (GCC, Clang)")
option(QILIN_SANITIZE_LIFTED "With QILIN_SANITIZE: the game's lifted code too" OFF)
if(QILIN_SANITIZE)
    if(MSVC)
        message(FATAL_ERROR "QILIN_SANITIZE is for GCC and Clang")
    endif()
    # (-g1: the functions and lines a report names. Variables and types, which nobody looks at there, were most of the objects.)
    add_compile_options(-fsanitize=${QILIN_SANITIZE} -fno-sanitize-recover=all -fno-omit-frame-pointer -g1)
    add_link_options(-fsanitize=${QILIN_SANITIZE})
endif()

# For this machine's own CPU (a build that runs only here, as
# tools/build-mkdd.sh makes): the Raspberry Pi 4's Cortex-A72, say,
# instead of the baseline ARMv8.0 or x86-64. Off by default (CI, downloads).
option(QILIN_NATIVE "Optimise for the CPU of the machine building (not portable)" OFF)
if(QILIN_NATIVE AND NOT MSVC)
    if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64|ARM64)$")
        add_compile_options(-mcpu=native)
    else()
        add_compile_options(-march=native)
    endif()
elseif(QILIN_NATIVE AND MSVC)
    # MSVC has no "native": /arch:AVX2 (with FMA, for the Wii's fused
    # multiply-adds) when this machine runs it.
    try_run(qilin_avx2_runs qilin_avx2_compiles ${CMAKE_BINARY_DIR}/cpu_avx2 ${CMAKE_SOURCE_DIR}/cmake/cpu_avx2.cpp)
    if(qilin_avx2_compiles AND qilin_avx2_runs EQUAL 0)
        add_compile_options(/arch:AVX2)
        message(STATUS "QILIN_NATIVE: /arch:AVX2")
    else()
        message(STATUS "QILIN_NATIVE: this CPU has no AVX2 and FMA; the baseline instructions")
    endif()
endif()

# ---- Warnings for our own targets ----
add_library(qilin_warnings INTERFACE)
if(MSVC)
    target_compile_options(qilin_warnings INTERFACE /W4 /permissive- /utf-8 /Zc:__cplusplus /Zc:preprocessor)
    # fopen/strerror etc. are standard C++; MSVC's "use the _s variants" advice is not.
    target_compile_definitions(qilin_warnings INTERFACE _CRT_SECURE_NO_WARNINGS)
    if(QILIN_WERROR)
        target_compile_options(qilin_warnings INTERFACE /WX)
    endif()
else()
    target_compile_options(qilin_warnings INTERFACE -Wall -Wextra -Wpedantic -Wshadow)
    if(QILIN_WERROR)
        target_compile_options(qilin_warnings INTERFACE -Werror)
    endif()
endif()

# Developer tools on macOS: macOS 13.3 or later (std::format).
function(qilin_tool target)
    if(APPLE AND NOT QILIN_IOS)  # (an iOS build makes the iOS kit only: no tools)
        target_compile_options(${target} PRIVATE -mmacosx-version-min=13.3)
        target_link_options(${target} PRIVATE -mmacosx-version-min=13.3)
    endif()
endfunction()

# ---- The DOL loader: runtime code too (no std::format) ----
add_library(qilin_dol STATIC recomp/src/dol.cpp recomp/src/sha256.cpp recomp/src/sha1.cpp recomp/src/builds.cpp recomp/src/natives.cpp)
target_include_directories(qilin_dol PUBLIC recomp/src PRIVATE runtime/include)
target_link_libraries(qilin_dol PRIVATE qilin_warnings)

# ---- Recompiler core ----
add_library(qilin_core STATIC
    recomp/src/dol_json.cpp
    recomp/src/decoder.cpp
    recomp/src/cfg.cpp
    recomp/src/lift.cpp
    recomp/src/liveness.cpp
    recomp/src/idle.cpp
)
target_include_directories(qilin_core PUBLIC recomp/src)
target_link_libraries(qilin_core PUBLIC qilin_dol PRIVATE qilin_warnings)
qilin_tool(qilin_core)

add_executable(qilin recomp/src/main.cpp)
find_package(Threads REQUIRED)  # (lift: on every processor)
target_link_libraries(qilin PRIVATE qilin_core qilin_warnings Threads::Threads)
qilin_tool(qilin)
target_compile_definitions(qilin PRIVATE QILIN_VERSION="${PROJECT_VERSION}")

# The DSP microcode's recompiler (docs/audio.md): the game's sound program, from the player's DOL, as C++.
add_executable(qilin-dsp recomp/src/dsp/dsplift.cpp)
target_link_libraries(qilin-dsp PRIVATE qilin_dol qilin_warnings)
qilin_tool(qilin-dsp)
# What its output includes, whose hash that output carries (dsplift.cpp): a change there makes a new
# dsp_ucode.cpp, so a player's computer compiles that one file again and nothing else.
set(QILIN_DSP_HEADERS mkdd/src/dsp_core.hpp)
option(QILIN_PLAYER_KIT "Build the player kit (tools/player-kit): the game's runtime as one archive, for the downloads" OFF)
if(QILIN_PLAYER_KIT)
    set(dsp_header_hashes "")
    foreach(header IN LISTS QILIN_DSP_HEADERS)
        file(SHA256 "${CMAKE_CURRENT_SOURCE_DIR}/${header}" hash)
        string(APPEND dsp_header_hashes "${hash}")
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${header}")
    endforeach()
    string(SHA256 dsp_header_hashes "${dsp_header_hashes}")
    target_compile_definitions(qilin-dsp PRIVATE QILIN_DSP_HEADERS="${dsp_header_hashes}")
endif()

# ---- Runtime (what players run: no std::format) ----
add_library(qilin_rt STATIC runtime/src/memory.cpp runtime/src/system.cpp runtime/src/report.cpp runtime/src/file.cpp
            runtime/src/writes_under_way.cpp runtime/src/fine_condition.cpp runtime/src/double_mode.cpp runtime/src/flight.cpp runtime/src/program_image.cpp)
target_include_directories(qilin_rt PUBLIC runtime/include)
target_link_libraries(qilin_rt PRIVATE qilin_warnings)
target_link_libraries(qilin PRIVATE qilin_rt)
if(ANDROID)
    target_link_libraries(qilin_rt PUBLIC log)  # (system.cpp: the log's lines to logcat as well)
endif()

enable_testing()
    add_executable(qilin_cache_file_test host/tests/cache_file_test.cpp host/src/cache_file.cpp)
    target_include_directories(qilin_cache_file_test PRIVATE host/include runtime/include)
    target_link_libraries(qilin_cache_file_test PRIVATE qilin_warnings)
    add_test(NAME qilin_cache_file_test COMMAND qilin_cache_file_test)


# ---- Compressed disc images (compressed_disc.hpp): GCZ, WIA and RVZ, read in place ----
# The decompressors come from libchdr (BSD-3-Clause) v0.3.0, fetched and
# pinned as in Toy Commander, of which only the libraries it bundles are built:
# the LZMA SDK's decoder (public domain; LZMA, and LZMA2's chunks on top of
# it), miniz (Unlicense; zlib, for GCZ) and zstd's decompressor (taken under
# its BSD licence; RVZ). Its own CMake project is added by hand (SOURCE_SUBDIR
# points nowhere) so its test programs stay out of the build; its CHD library
# is never built (nothing links it). Runtime code: no std::format.
include(FetchContent)
# (Downloaded by qilin_fetch_file, which asks a server that refuses again; FetchContent's own tries end at the first refusal.)
set(libchdr_archive ${CMAKE_BINARY_DIR}/third_party/libchdr.tar.gz)
if(NOT FETCHCONTENT_SOURCE_DIR_LIBCHDR)
    qilin_fetch_file(https://github.com/rtissera/libchdr/archive/93d8c239ff0d4e8d7722985992649fce12d2463b.tar.gz
                   ${libchdr_archive} f38fb1b3e907c8927271a57ad6e3c02347eaa2d5803f910880b4b3c3021b3657)
endif()
FetchContent_Declare(libchdr
    URL ${libchdr_archive}
    URL_HASH SHA256=f38fb1b3e907c8927271a57ad6e3c02347eaa2d5803f910880b4b3c3021b3657
    SOURCE_SUBDIR no-cmake)
FetchContent_MakeAvailable(libchdr)
set(qilin_saved_shared ${BUILD_SHARED_LIBS})
set(BUILD_SHARED_LIBS OFF)
set(WITH_SYSTEM_ZLIB OFF CACHE BOOL "" FORCE)
set(WITH_SYSTEM_ZSTD OFF CACHE BOOL "" FORCE)
set(WITH_LZMA_ASM OFF CACHE BOOL "" FORCE)  # plain C: no assembler needed on any target
add_subdirectory(${libchdr_SOURCE_DIR} ${libchdr_BINARY_DIR} EXCLUDE_FROM_ALL SYSTEM)
set(BUILD_SHARED_LIBS ${qilin_saved_shared})
# bzip2 is a separate dependency for WIA and RVZ. Build the library only.
set(bzip2_archive ${CMAKE_BINARY_DIR}/third_party/bzip2-1.0.8.tar.gz)
if(NOT FETCHCONTENT_SOURCE_DIR_BZIP2)
    qilin_fetch_file(https://sourceware.org/pub/bzip2/bzip2-1.0.8.tar.gz
                   ${bzip2_archive} ab5a03176ee106d3f0fa90e381da478ddae405918153cca248e682cd0c4a2269)
endif()
FetchContent_Declare(bzip2
    URL ${bzip2_archive}
    URL_HASH SHA256=ab5a03176ee106d3f0fa90e381da478ddae405918153cca248e682cd0c4a2269
    SOURCE_SUBDIR no-cmake)
FetchContent_MakeAvailable(bzip2)
add_library(qilin_bzip2 STATIC
    ${bzip2_SOURCE_DIR}/blocksort.c ${bzip2_SOURCE_DIR}/huffman.c
    ${bzip2_SOURCE_DIR}/crctable.c ${bzip2_SOURCE_DIR}/randtable.c
    ${bzip2_SOURCE_DIR}/compress.c ${bzip2_SOURCE_DIR}/decompress.c
    ${bzip2_SOURCE_DIR}/bzlib.c)
target_include_directories(qilin_bzip2 SYSTEM PUBLIC ${bzip2_SOURCE_DIR})
# bzlib.h uses DLL function pointers on Windows unless BZ_EXPORT is defined.
target_compile_definitions(qilin_bzip2 PUBLIC
    $<$<PLATFORM_ID:Windows>:BZ_EXPORT;NOMINMAX>)
configure_file("${bzip2_SOURCE_DIR}/LICENSE" "${CMAKE_BINARY_DIR}/_deps/bzip2-LICENSE.txt" COPYONLY)
set(QILIN_DECOMPRESSORS chdr-lzma miniz zstd qilin_bzip2)
foreach(library IN LISTS QILIN_DECOMPRESSORS)
    set_target_properties(${library} PROPERTIES POSITION_INDEPENDENT_CODE ON)
    if(MSVC)
        target_compile_options(${library} PRIVATE /W0)  # third-party code: its warnings aren't ours
    else()
        target_compile_options(${library} PRIVATE -w)
    endif()
endforeach()
add_library(qilin_compressed STATIC disc/src/compressed_disc.cpp disc/src/unpack.cpp disc/src/zip_member.cpp)
target_include_directories(qilin_compressed PUBLIC disc/src)
target_include_directories(qilin_compressed SYSTEM PRIVATE ${libchdr_SOURCE_DIR}/deps/lzma-25.01/include
                           ${libchdr_SOURCE_DIR}/deps/miniz-3.1.1 ${libchdr_SOURCE_DIR}/deps/zstd-1.5.7)
target_link_libraries(qilin_compressed PRIVATE ${QILIN_DECOMPRESSORS} qilin_warnings)
set_target_properties(qilin_compressed PROPERTIES POSITION_INDEPENDENT_CODE ON)
# What the disc library adds to the player kit's archive (its kit_libraries).
set(QILIN_DISC_LIBRARIES qilin_compressed ${QILIN_DECOMPRESSORS})
# zstd's licence text, which libchdr's copy of its code doesn't carry: for the
# downloads' LICENSES folder (libchdr's LICENSE.txt, the LZMA SDK's LICENSE and
# miniz's notice at the top of miniz.c are in ${libchdr_SOURCE_DIR}).
set(QILIN_ZSTD_LICENSE "${CMAKE_BINARY_DIR}/_deps/zstd-LICENSE.txt")
if(NOT EXISTS "${QILIN_ZSTD_LICENSE}")
    qilin_fetch_file(https://raw.githubusercontent.com/facebook/zstd/v1.5.7/LICENSE "${QILIN_ZSTD_LICENSE}"
                   7055266497633c9025b777c78eb7235af13922117480ed5c674677adc381c9d8)
endif()

# ---- The disc: >>> the disc block (docs/disc.md) ----
# A GameCube image (.iso, .gcm, .ciso, .gcz, .wia, .rvz, .tgc), alone, in parts or in an archive, or an extracted folder.
# Runtime code too (no std::format): the game reads its files through it.
add_library(qilin_disc STATIC disc/src/container.cpp disc/src/disc.cpp disc/src/file.cpp disc/src/image_check.cpp disc/src/tools.cpp)
target_include_directories(qilin_disc PUBLIC disc/include)
target_link_libraries(qilin_disc PRIVATE qilin_compressed qilin_warnings)

# qilin-disc: info, list, extract, dol, verify (the launcher's and the build's way to main.dol).
add_executable(qilin_disc_tool disc/src/main.cpp)
set_target_properties(qilin_disc_tool PROPERTIES OUTPUT_NAME qilin-disc)
target_include_directories(qilin_disc_tool PRIVATE disc/src)
target_link_libraries(qilin_disc_tool PRIVATE qilin_disc qilin_dol qilin_warnings)
qilin_tool(qilin_disc_tool)

# Synthetic discs as image, CISO and folder: no game files needed.
add_executable(qilin_disc_tests disc/tests/tests.cpp)
target_link_libraries(qilin_disc_tests PRIVATE qilin_disc qilin_compressed qilin_bzip2 qilin_warnings)
qilin_tool(qilin_disc_tests)
add_test(NAME qilin_disc_tests COMMAND qilin_disc_tests)
set_tests_properties(qilin_disc_tests PROPERTIES TIMEOUT 120)
# Damaged and made-up files, a few thousand of each format from a fixed seed (runtime/tests/fuzz.hpp);
# the time limit is for a reader that never ends.
add_executable(qilin_disc_fuzz_test disc/tests/fuzz_test.cpp)
target_include_directories(qilin_disc_fuzz_test PRIVATE runtime/tests)
target_link_libraries(qilin_disc_fuzz_test PRIVATE qilin_disc qilin_compressed qilin_bzip2 qilin_warnings)
qilin_tool(qilin_disc_fuzz_test)
add_test(NAME qilin_disc_fuzz_test COMMAND qilin_disc_fuzz_test)
set_tests_properties(qilin_disc_fuzz_test PROPERTIES TIMEOUT 300)
# ---- <<< the disc block ----

# qilin identify (recomp/src/identify.hpp): what a disc image is, for the
# downloads' launcher, through the disc reader. Its tests make their own images.
add_library(qilin_identify STATIC recomp/src/identify.cpp)
target_include_directories(qilin_identify PUBLIC recomp/src)
target_link_libraries(qilin_identify PUBLIC qilin_dol qilin_disc PRIVATE qilin_compressed qilin_warnings)
qilin_tool(qilin_identify)
target_link_libraries(qilin PRIVATE qilin_identify)
# The builds' descriptions (builds.hpp): GM4E01's as the constants before them, GM4P01's complete,
# verify_build on stand-in DOLs; with MKDD_MAIN_DOL set, GM4E01's against its real main.dol too.
add_executable(qilin_build_test recomp/tests/build_test.cpp)
target_link_libraries(qilin_build_test PRIVATE qilin_core qilin_warnings)
qilin_tool(qilin_build_test)
add_test(NAME qilin_build_test COMMAND qilin_build_test)

add_executable(qilin_identify_test recomp/tests/identify_test.cpp)
target_link_libraries(qilin_identify_test PRIVATE qilin_identify qilin_compressed qilin_bzip2 qilin_warnings)
target_include_directories(qilin_identify_test PRIVATE disc/tests)  # compressed_disc_test.hpp's image writers
qilin_tool(qilin_identify_test)
add_test(NAME qilin_identify_test COMMAND qilin_identify_test)

# The downloads' launcher (tools/player-kit/launcher, the same files in every
# QilinRecomp project, copied from Toy Commander's: ADOPTING.md there): its
# core and tests here, its program in the host section below (where SDL3 and
# Dear ImGui are known). Its build test runs the real build with stand-in
# children, and qilin's identify.
option(QILIN_REQUIRE_LAUNCHER_TESTS "Require the launcher's build test (CI): a native build, not a cross-compile" OFF)
if(QILIN_REQUIRE_LAUNCHER_TESTS AND CMAKE_CROSSCOMPILING)
    message(FATAL_ERROR "the launcher's build test needs a native build")
endif()
set(QILIN_LAUNCHER_QILIN qilin)
include(tools/player-kit/launcher/launcher.cmake)

# ---- The host platform: window, input and audio (SDL3), Vulkan ----
# Fetched at configure time, pinned, built statically: SDL3, the Vulkan headers
# and volk (which loads Vulkan at run time, so no SDK is needed to build or run).
option(QILIN_HOST "Build the host platform layer (window, Vulkan, input, audio)" ON)
# AMD FSR 3 (FidelityFX SDK v2.4.0, MIT; third_party/fsr3): the renderer's upscaler, frame generation and motion vectors.
set(mkdd_fsr3_sources mkdd/src/fsr3/fsr3_upscale.cpp mkdd/src/fsr3/fsr3_fg.cpp mkdd/src/fsr3/fsr3_inputs.cpp)

if(QILIN_HOST)
    include(FetchContent)
    set(FETCHCONTENT_QUIET ON)
    set(SDL_SHARED OFF CACHE BOOL "" FORCE)
    set(SDL_STATIC ON CACHE BOOL "" FORCE)
    set(SDL_TEST_LIBRARY OFF CACHE BOOL "" FORCE)
    set(SDL_EXAMPLES OFF CACHE BOOL "" FORCE)
    set(SDL_TESTS OFF CACHE BOOL "" FORCE)
    set(SDL_INSTALL OFF CACHE BOOL "" FORCE)
    set(SDL_X11_XTEST OFF CACHE BOOL "" FORCE)  # synthetic input: not needed
    # Parts nothing here calls, in every build, every download and every game a player links: the game
    # draws with its own Vulkan, and the launcher with the first of Direct3D 11, Metal or OpenGL.
    foreach(part IN ITEMS GPU CAMERA TRAY RENDER_GPU RENDER_VULKAN RENDER_D3D12)
        set(SDL_${part} OFF CACHE BOOL "" FORCE)
    endforeach()
    if(QILIN_IOS)
        # Not used on iPadOS: OpenGL ES (no OpenGL anywhere), and
        # HIDAPI, whose Bluetooth controllers would need a Bluetooth
        # permission; controllers come through Apple's GameController.
        set(SDL_OPENGLES OFF CACHE BOOL "" FORCE)
        set(SDL_HIDAPI OFF CACHE BOOL "" FORCE)
    elseif(ANDROID)
        # The game draws with Vulkan. SDL's OpenGL ES renderer would need
        # libGLESv2 and libEGL in the link the phone makes of the game
        # (DeviceBuild.java), which the APK's kit doesn't carry.
        set(SDL_OPENGLES OFF CACHE BOOL "" FORCE)
    endif()
    FetchContent_Declare(SDL3 GIT_REPOSITORY https://github.com/libsdl-org/SDL GIT_TAG release-3.4.20 GIT_SHALLOW ON)
    FetchContent_Declare(VulkanHeaders GIT_REPOSITORY https://github.com/KhronosGroup/Vulkan-Headers
                         GIT_TAG vulkan-sdk-1.4.363.0 GIT_SHALLOW ON)
    # volk is one C file: fetched without its own CMake project (SOURCE_SUBDIR points nowhere).
    FetchContent_Declare(volk GIT_REPOSITORY https://github.com/zeux/volk GIT_TAG vulkan-sdk-1.4.363.0 GIT_SHALLOW ON
                         SOURCE_SUBDIR no-cmake)
    FetchContent_MakeAvailable(SDL3 VulkanHeaders volk)
    # SDL's Wayland protocol headers, made from its own XML, before the
    # system's (as Toy Commander's): SDL adds them as a system folder, and
    # zig's compiler (the Linux download's) searches the system's
    # /usr/include first, whose older wayland-client-protocol.h (Ubuntu
    # 22.04's) lacks what SDL uses (WL_KEYBOARD_KEY_STATE_REPEATED). SDL
    # includes them in quotes, and -iquote folders come before every -I and
    # -isystem one. (An option, not an include folder: CMake would merge
    # that into SDL's system one.)
    if(TARGET SDL3-static AND EXISTS "${sdl3_BINARY_DIR}/wayland-generated-protocols" AND NOT MSVC)
        target_compile_options(SDL3-static BEFORE PRIVATE "-iquote${sdl3_BINARY_DIR}/wayland-generated-protocols")
    endif()
    add_library(qilin_volk STATIC ${volk_SOURCE_DIR}/volk.c)
    target_include_directories(qilin_volk PUBLIC ${volk_SOURCE_DIR})
    target_link_libraries(qilin_volk PUBLIC Vulkan::Headers ${CMAKE_DL_LIBS})
    target_compile_definitions(qilin_volk PUBLIC VK_NO_PROTOTYPES)
    if(QILIN_IOS)
        # MoltenVK is linked in statically (iOS has no dlopen for it), and
        # its library defines every Vulkan function under its own name: volk's
        # pointers of the same names go into namespace volk (VOLK_NAMESPACE,
        # which compiles volk.c as C++), and volk is given MoltenVK's
        # vkGetInstanceProcAddr (host/src/moltenvk.cpp). The window's
        # surface is a Metal layer's (VK_EXT_metal_surface).
        set_source_files_properties(${volk_SOURCE_DIR}/volk.c PROPERTIES LANGUAGE CXX)
        target_compile_definitions(qilin_volk PUBLIC VOLK_NAMESPACE VK_USE_PLATFORM_METAL_EXT)
    endif()

    # Dear ImGui (MIT) for the settings menu, as the other Qilin recomps draw
    # theirs: the same commit (v1.93.0), its core and its SDL3 and Vulkan
    # backends, fetched and pinned. Its Vulkan backend loads its functions
    # through volk (no prototypes).
    qilin_declare_archive(imgui https://github.com/ocornut/imgui/archive/c1aaac65e896a45f81f47a4d68f9959e0f86c859.tar.gz
        b3d8f99838bb3ff05e14185562345f85e00c032da4d8fc277608d7898d847114)
    FetchContent_MakeAvailable(imgui)
    add_library(qilin_imgui STATIC
        ${imgui_SOURCE_DIR}/imgui.cpp ${imgui_SOURCE_DIR}/imgui_draw.cpp ${imgui_SOURCE_DIR}/imgui_tables.cpp
        ${imgui_SOURCE_DIR}/imgui_widgets.cpp ${imgui_SOURCE_DIR}/backends/imgui_impl_sdl3.cpp
        ${imgui_SOURCE_DIR}/backends/imgui_impl_vulkan.cpp)
    target_include_directories(qilin_imgui PUBLIC ${imgui_SOURCE_DIR} ${imgui_SOURCE_DIR}/backends)
    target_compile_definitions(qilin_imgui PUBLIC IMGUI_IMPL_VULKAN_NO_PROTOTYPES VK_NO_PROTOTYPES IMGUI_DISABLE_OBSOLETE_FUNCTIONS)
    target_link_libraries(qilin_imgui PUBLIC SDL3::SDL3-static Vulkan::Headers)
    if(MSVC)
        target_compile_options(qilin_imgui PRIVATE /W0)  # third-party code: its warnings aren't ours
    else()
        target_compile_options(qilin_imgui PRIVATE -w)
    endif()

    # SMAA's tables and AMD FSR 1's constants (both MIT), for the passes before the
    # picture is shown (host/src/post.cpp): the files named in host/shaders/post/third_party.txt,
    # each fetched once and checked against its SHA-256.
    set(QILIN_POST_SOURCES ${CMAKE_BINARY_DIR}/_deps/qilin_post)
    qilin_fetch_pinned_sources("${CMAKE_CURRENT_SOURCE_DIR}/host/shaders/post/third_party.txt" "${QILIN_POST_SOURCES}")

    # A GLSL compiler for tools/build_shaders.py (the SPIR-V is committed: only
    # someone changing a shader needs one). Off by default; with it on, the
    # qilin_shader_compiler target builds Khronos's, pinned, and the script finds it.
    option(QILIN_SHADER_COMPILER "Build glslang, to regenerate the committed SPIR-V" OFF)
    if(QILIN_SHADER_COMPILER)
        set(ENABLE_OPT OFF CACHE BOOL "" FORCE)
        set(ENABLE_HLSL OFF CACHE BOOL "" FORCE)
        set(GLSLANG_TESTS OFF CACHE BOOL "" FORCE)
        set(GLSLANG_ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
        set(ENABLE_GLSLANG_BINARIES ON CACHE BOOL "" FORCE)
        set(BUILD_EXTERNAL OFF CACHE BOOL "" FORCE)
        FetchContent_Declare(glslang GIT_REPOSITORY https://github.com/KhronosGroup/glslang GIT_TAG 15.4.0 GIT_SHALLOW ON
                             EXCLUDE_FROM_ALL)
        FetchContent_MakeAvailable(glslang)
        add_custom_target(qilin_shader_compiler DEPENDS glslang-standalone)
    endif()

    add_library(qilin_host STATIC host/src/vulkan.cpp host/src/display.cpp host/src/post.cpp host/src/fsr_constants.cpp
                host/src/capture.cpp host/src/png_write.cpp host/src/png_read.cpp host/src/precise_sleep.cpp host/src/audio.cpp host/src/paths.cpp host/src/image.cpp host/src/session_end.cpp)
    target_include_directories(qilin_host PUBLIC host/include PRIVATE ${QILIN_POST_SOURCES} runtime/include)  # (qilin/path.hpp)
    target_link_libraries(qilin_host PUBLIC qilin_volk PRIVATE SDL3::SDL3-static qilin_warnings $<LINK_ONLY:qilin_rt>)  # (qilin_rt: the flight recorder)
    add_executable(qilin_image_test host/tests/image_test.cpp)
    target_link_libraries(qilin_image_test PRIVATE qilin_host SDL3::SDL3-static qilin_warnings)
    qilin_tool(qilin_image_test)
    add_test(NAME qilin_image_test COMMAND qilin_image_test)
    set_tests_properties(qilin_image_test PROPERTIES TIMEOUT 60)
    if(QILIN_IOS)  # iPadOS and iOS: start-up, messages, the big stack, MoltenVK linked in (ios.hpp)
        target_sources(qilin_host PRIVATE host/src/ios.cpp host/src/moltenvk.cpp)
    endif()
    # Vulkan structures are written {sType} with the rest zeroed: that's the idiom, not a mistake.
    # (On the sources, so it comes after -Wextra on the command line.)
    if(NOT MSVC)
        set_source_files_properties(host/src/vulkan.cpp host/src/display.cpp host/src/post.cpp host/src/audio.cpp host/src/paths.cpp host/src/ios.cpp host/tests/vktest.cpp host/tests/present_bench.cpp
                                    PROPERTIES COMPILE_OPTIONS -Wno-missing-field-initializers)
    endif()
    # AMD's header, built for the CPU: its warnings aren't ours.
    set_source_files_properties(host/src/fsr_constants.cpp PROPERTIES COMPILE_OPTIONS "$<IF:$<CXX_COMPILER_ID:MSVC>,/W0,-w>")

    # The Vulkan layer's own test: a device, an offscreen frame, read back. Skips
    # (exit 77) where there's no Vulkan 1.3 device, as on CI runners.
    add_executable(qilin_vktest host/tests/vktest.cpp)
    target_link_libraries(qilin_vktest PRIVATE qilin_host SDL3::SDL3-static qilin_warnings)
    add_test(NAME qilin_vktest COMMAND qilin_vktest)
    set_tests_properties(qilin_vktest PROPERTIES SKIP_RETURN_CODE 77)
    add_executable(qilin_present_bench EXCLUDE_FROM_ALL host/tests/present_bench.cpp)  # (by hand: what each way of showing the picture costs)
    target_link_libraries(qilin_present_bench PRIVATE qilin_host qilin_warnings)

    # The hidden window's surface lost three times before a graphics card is chosen: made again. (It ended the start.)
    add_executable(qilin_first_surfaces_test host/tests/first_surfaces_test.cpp)
    target_link_libraries(qilin_first_surfaces_test PRIVATE qilin_host SDL3::SDL3-static qilin_warnings)
    add_test(NAME qilin_first_surfaces_test COMMAND qilin_first_surfaces_test)
    set_tests_properties(qilin_first_surfaces_test PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 60 ENVIRONMENT QILIN_LOSE_FIRST_SURFACES=3)

    # The data folder from MKDD_SAVE_DIR named in Japanese and with accents, with
    # no UTF-8 manifest: created where it says, a file written and read back there.
    add_executable(qilin_paths_test host/tests/paths_test.cpp)
    target_link_libraries(qilin_paths_test PRIVATE qilin_host qilin_rt qilin_warnings)
    add_test(NAME qilin_paths_test COMMAND qilin_paths_test)
    if(WIN32)
        add_test(NAME qilin_paths_long_files_test COMMAND qilin_paths_test --long-files)
        set_tests_properties(qilin_paths_long_files_test PROPERTIES TIMEOUT 60)
    endif()
    # ... and from QILIN_SAVE_DIR, as the player kit's launcher names it.
    add_test(NAME qilin_paths_launcher_test COMMAND qilin_paths_test launcher)
    add_test(NAME qilin_paths_relative_test COMMAND qilin_paths_test --relative)
    add_test(NAME qilin_paths_frame_dump_test COMMAND qilin_paths_test --frame-dump)
    set_tests_properties(qilin_paths_relative_test qilin_paths_frame_dump_test PROPERTIES TIMEOUT 60)
    if(WIN32)  # without LOCALAPPDATA: USERPROFILE's AppData\Local
        add_test(NAME qilin_paths_profile_test COMMAND qilin_paths_test --profile)
    endif()

    # What the window's side decides from time alone (window_watch.hpp), and the choice of card (card_choice.hpp).
    add_executable(qilin_window_watch_test host/tests/window_watch_test.cpp)
    target_include_directories(qilin_window_watch_test PRIVATE host/include)
    target_link_libraries(qilin_window_watch_test PRIVATE qilin_warnings)
    add_test(NAME qilin_window_watch_test COMMAND qilin_window_watch_test)

    # Signing out of Windows (session_end.hpp): its messages, sent to the test's own hidden window.
    add_executable(qilin_session_end_test host/tests/session_end_test.cpp host/src/session_end.cpp)
    target_include_directories(qilin_session_end_test PRIVATE host/include)
    target_link_libraries(qilin_session_end_test PRIVATE qilin_warnings)
    qilin_tool(qilin_session_end_test)
    add_test(NAME qilin_session_end_test COMMAND qilin_session_end_test)
    set_tests_properties(qilin_session_end_test PROPERTIES TIMEOUT 60)

    # One copy of the game to a data folder (paths.hpp's lock).
    add_executable(qilin_folder_lock_test host/tests/folder_lock_test.cpp)
    target_link_libraries(qilin_folder_lock_test PRIVATE qilin_host qilin_warnings)
    add_test(NAME qilin_folder_lock_test COMMAND qilin_folder_lock_test)
    if(WIN32)
        add_test(NAME qilin_folder_lock_test_long COMMAND qilin_folder_lock_test --long)
        set_tests_properties(qilin_folder_lock_test_long PROPERTIES TIMEOUT 60)
    endif()

    # A controller reaches the game (SDL's virtual gamepad). Needs a window:
    # skips where there's no display, as on CI runners.
    add_executable(qilin_padtest host/tests/padtest.cpp)
    target_link_libraries(qilin_padtest PRIVATE qilin_host SDL3::SDL3-static qilin_warnings)
    add_test(NAME qilin_padtest COMMAND qilin_padtest)
    set_tests_properties(qilin_padtest PROPERTIES SKIP_RETURN_CODE 77)
    add_test(NAME qilin_virtual_pad_test COMMAND qilin_padtest --hidden)
    set_tests_properties(qilin_virtual_pad_test PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 60)
    # What the system tells the app (background, foreground, memory short) reaches the game: a window never shown.
    add_test(NAME qilin_app_events_test COMMAND qilin_padtest --app-events)
    set_tests_properties(qilin_app_events_test PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 60)
    # The game's renderer end to end, without the game: GX register writes through
    # the recorder and renderer, the frame read back (skipped without Vulkan 1.3).
    add_executable(mkdd_render_test mkdd/tests/render_test.cpp mkdd/src/recorder.cpp mkdd/src/latency.cpp mkdd/src/texture.cpp mkdd/src/pack_names.cpp mkdd/src/memory_watch.cpp
                   mkdd/src/renderer.cpp mkdd/src/priority.cpp mkdd/src/gpu.cpp mkdd/src/interp.cpp mkdd/src/mtxtag.cpp mkdd/src/profile.cpp mkdd/src/video.cpp ${mkdd_fsr3_sources})
    target_include_directories(mkdd_render_test PRIVATE mkdd/src)
    target_sources(mkdd_render_test PRIVATE mkdd/src/hud.cpp)  # (the recorder places the HUD)
    target_link_libraries(mkdd_render_test PRIVATE qilin_dol qilin_host qilin_rt qilin_warnings)
    qilin_tool(mkdd_render_test)
    if(NOT MSVC)  # Vulkan structures written {sType}, as in the host layer
        set_source_files_properties(mkdd/tests/render_test.cpp mkdd/src/renderer.cpp PROPERTIES COMPILE_OPTIONS -Wno-missing-field-initializers)
    endif()
    add_test(NAME mkdd_render_test COMMAND mkdd_render_test)
    add_test(NAME mkdd_vertex_array_test COMMAND mkdd_render_test --vertex-array-test)  # (no GPU needed)
    # (with every kept list's registers checked against its commands read one by one)
    set_tests_properties(mkdd_vertex_array_test PROPERTIES TIMEOUT 60 ENVIRONMENT "MKDD_CHECK_DECODE=1")
    add_test(NAME mkdd_lost_device_test COMMAND mkdd_render_test --lost-device)
    set_tests_properties(mkdd_lost_device_test PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
    add_test(NAME mkdd_refused_pipelines_test COMMAND mkdd_render_test --refused-pipelines)
    set_tests_properties(mkdd_refused_pipelines_test PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
    add_test(NAME mkdd_shader_journal_test COMMAND mkdd_render_test --shader-journal-test)
    set_tests_properties(mkdd_shader_journal_test PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 120 ENVIRONMENT "MKDD_SPECIALIZE_SYNC=1")
    add_test(NAME mkdd_scaled_copy_test COMMAND mkdd_render_test --scaled-copy-test)  # (the deflicker filter at 2x)
    set_tests_properties(mkdd_scaled_copy_test PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 1500)
    set_tests_properties(mkdd_render_test PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 1500)
    # The same checks on each pixel shader path: the ubershader alone, and
    # every draw specialised to its shape (compiled as it's needed).
    add_test(NAME mkdd_render_test_ubershader COMMAND mkdd_render_test)
    set_tests_properties(mkdd_render_test_ubershader PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 1500 ENVIRONMENT "MKDD_UBERSHADER=1")
    add_test(NAME mkdd_render_test_specialized COMMAND mkdd_render_test)
    set_tests_properties(mkdd_render_test_specialized PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 1500 ENVIRONMENT "MKDD_SPECIALIZE_SYNC=1")
    # And with every vertex in the full layout (the compact one is the default).
    add_test(NAME mkdd_render_test_full_vertices COMMAND mkdd_render_test)
    set_tests_properties(mkdd_render_test_full_vertices PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 1500 ENVIRONMENT "MKDD_FULL_VERTICES=1")
    # And with every renderer multisampled 4x (the menu's setting), as players may have it.
    add_test(NAME mkdd_render_test_msaa COMMAND mkdd_render_test)
    set_tests_properties(mkdd_render_test_msaa PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 1500 ENVIRONMENT "MKDD_MSAA=4")
    # And 8x, the menu's most (skipped where the GPU hasn't it).
    add_test(NAME mkdd_render_test_msaa8 COMMAND mkdd_render_test)
    set_tests_properties(mkdd_render_test_msaa8 PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 1500 ENVIRONMENT "MKDD_MSAA=8")
    if(APPLE)  # (and as on a card without dual-source blending: Metal then resolves the depth together with a stencil)
        add_test(NAME mkdd_render_test_msaa_stencil COMMAND mkdd_render_test)
        set_tests_properties(mkdd_render_test_msaa_stencil PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 1500 ENVIRONMENT "MKDD_MSAA=4;MKDD_NO_DUAL_SOURCE=1")
    endif()
    # And with every piece of graphics memory full of a strange value when it is given out: what is read unwritten shows.
    add_test(NAME mkdd_render_test_strange_memory COMMAND mkdd_render_test)
    set_tests_properties(mkdd_render_test_strange_memory PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 1500 ENVIRONMENT "QILIN_STRANGE_MEMORY=1")
    # What reads the depth and the constant alpha, as on a GPU without dual-source blending (many
    # phones): the depth has a stencil beside it there.
    add_test(NAME mkdd_no_dual_source_test COMMAND mkdd_render_test --no-dual-source-test)
    set_tests_properties(mkdd_no_dual_source_test PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 600 ENVIRONMENT "MKDD_MSAA=4")
    # And where the depth can't be resolved without the stencil.
    add_test(NAME mkdd_stencil_resolve_test COMMAND mkdd_render_test --no-dual-source-test)
    set_tests_properties(mkdd_stencil_resolve_test PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 600 ENVIRONMENT "MKDD_MSAA=4;MKDD_STENCIL_RESOLVE=1")
    # The write-gather pipe: stores of every size reach the FIFO as their bytes (cpu.hpp's inline gathering).
    add_test(NAME mkdd_pipe_test COMMAND mkdd_render_test --pipe)
    set_tests_properties(mkdd_pipe_test PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 60)
    # The pixel engine's token and draw-done interrupts, one per acknowledgement (no GPU needed).
    add_test(NAME mkdd_pe_test COMMAND mkdd_render_test --pe)
    set_tests_properties(mkdd_pe_test PROPERTIES TIMEOUT 60)
    # Which models are the karts' wheels, for the pictures between frames (no GPU needed).
    add_test(NAME mkdd_wheels_test COMMAND mkdd_render_test --wheels)
    set_tests_properties(mkdd_wheels_test PROPERTIES TIMEOUT 60)
    # Pointers and formats that aren't there cost a draw, never the game (no GPU needed).
    add_test(NAME mkdd_stale_state_test COMMAND mkdd_render_test --stale-state-test)
    set_tests_properties(mkdd_stale_state_test PROPERTIES TIMEOUT 60)
    # The game's read of a copy for the CPU waits for a slow renderer, not a fixed quarter second (no GPU needed).
    add_test(NAME mkdd_cpu_copy_test COMMAND mkdd_render_test --cpu-copy-test)
    # Display lists decoded from the copies made as their calls were sent, the GPU thread behind (no GPU needed).
    add_test(NAME mkdd_display_list_copy_test COMMAND mkdd_render_test --display-list-copy-test)
    set_tests_properties(mkdd_display_list_copy_test PROPERTIES TIMEOUT 60 ENVIRONMENT "MKDD_GPU_THREAD=1")
    set_tests_properties(mkdd_cpu_copy_test PROPERTIES TIMEOUT 60)
    add_test(NAME mkdd_compute_rules_test COMMAND mkdd_render_test --compute-rules)  # (FSR 3's passes against a device's limits; no GPU)
    set_tests_properties(mkdd_compute_rules_test PROPERTIES TIMEOUT 60)
    add_test(NAME mkdd_pack_test COMMAND mkdd_render_test --pack-test)  # (texture packs: names, PNG files, dumps, replacements; no GPU)
    set_tests_properties(mkdd_pack_test PROPERTIES TIMEOUT 60)
    # More environment for the tests that open a Vulkan device (VAR=value;...): CI's LeakSanitizer
    # run preloads the driver, so the loader's dlclose at vkDestroyInstance doesn't unmap it before
    # the leak check, which then can't name (or suppress) what the driver keeps.
    set(QILIN_GRAPHICS_TEST_ENV "" CACHE STRING "Extra environment for the tests that draw (VAR=value;...)")
    if(QILIN_GRAPHICS_TEST_ENV)
        set_property(TEST qilin_vktest qilin_first_surfaces_test qilin_padtest mkdd_render_test mkdd_refused_pipelines_test mkdd_shader_journal_test mkdd_render_test_ubershader mkdd_render_test_specialized
                     mkdd_render_test_full_vertices mkdd_render_test_msaa mkdd_render_test_msaa8 mkdd_no_dual_source_test mkdd_stencil_resolve_test mkdd_pipe_test mkdd_scaled_copy_test APPEND PROPERTY ENVIRONMENT ${QILIN_GRAPHICS_TEST_ENV})
    endif()

    # The downloads' launcher, `Play Double Dash` (Windows: .exe; macOS: the
    # app's program), which reads kit/game.txt (tools/player-kit/launcher).
    find_package(Threads REQUIRED)
    if(NOT ANDROID)
        qilin_launcher_program(IMGUI_DIR ${imgui_SOURCE_DIR} LIBRARIES qilin_imgui qilin_volk SDL3::SDL3-static Threads::Threads)
    endif()
    if(WIN32)
        # The launcher's icon for the game too, which the player's PC links
        # (the player kit's icon.o; QILIN_WINDOWS_RESOURCES is launcher.cmake's).
        if(QILIN_WINDOWS_RESOURCES)
            add_library(qilin_game_icon OBJECT tools/player-kit/game_icon.rc)
        elseif(QILIN_PLAYER_KIT)
            message(FATAL_ERROR "the player kit needs QILIN_WINDOWS_RESOURCES=ON (the game's icon and manifest)")
        endif()
    endif()
endif()

# The macOS download's CMake side (the universal kit): tools/player-kit/macos.cmake.
# The iOS kit (iPadOS and iOS, a device or the Simulator) is the Mac
# download's too, but built for iOS: tools/player-kit/ios.cmake.
if(ANDROID)
    include(tools/player-kit/android.cmake)
elseif(QILIN_IOS)
    include(tools/player-kit/ios.cmake)
elseif(APPLE)
    include(tools/player-kit/macos.cmake)
endif()

# ---- Tests (no game files needed) ----
add_executable(mkdd_interp_test mkdd/tests/interp_test.cpp mkdd/src/interp.cpp mkdd/src/hud.cpp)
target_include_directories(mkdd_interp_test PRIVATE mkdd/src host/include runtime/include)
target_link_libraries(mkdd_interp_test PRIVATE qilin_warnings)
qilin_tool(mkdd_interp_test)
add_test(NAME mkdd_interp_test COMMAND mkdd_interp_test)

add_executable(qilin_tests recomp/tests/tests.cpp)
target_link_libraries(qilin_tests PRIVATE qilin_core qilin_rt qilin_warnings)
qilin_tool(qilin_tests)
add_test(NAME qilin_tests COMMAND qilin_tests)
# Paired singles as vectors (cpu.hpp, ps::V) against the scalar single-mode helpers: the
# implementation this build uses, the plain pairs every other host gets, and on x86 the NEON
# one's logic over x86 stand-ins for its intrinsics.
add_executable(qilin_ps_test recomp/tests/ps_test.cpp)
target_link_libraries(qilin_ps_test PRIVATE qilin_rt qilin_warnings)
qilin_tool(qilin_ps_test)
add_test(NAME qilin_ps_test COMMAND qilin_ps_test)
add_executable(qilin_ps_test_pairs recomp/tests/ps_test.cpp)
target_compile_definitions(qilin_ps_test_pairs PRIVATE QILIN_PS_SCALAR)
target_link_libraries(qilin_ps_test_pairs PRIVATE qilin_rt qilin_warnings)
qilin_tool(qilin_ps_test_pairs)
add_test(NAME qilin_ps_test_pairs COMMAND qilin_ps_test_pairs)
if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|amd64)$")
    add_executable(qilin_ps_test_neon_shim recomp/tests/ps_test.cpp)
    target_compile_definitions(qilin_ps_test_neon_shim PRIVATE QILIN_PS_NEON_SHIM)
    target_link_libraries(qilin_ps_test_neon_shim PRIVATE qilin_rt qilin_warnings)
    qilin_tool(qilin_ps_test_neon_shim)
    add_test(NAME qilin_ps_test_neon_shim COMMAND qilin_ps_test_neon_shim)
endif()
# The guest routines' native versions, against what their x86 code gives (for ARM64, where no
# comparison with the game's own code is run).
add_executable(qilin_native_test recomp/tests/native_test.cpp)
target_link_libraries(qilin_native_test PRIVATE qilin_rt qilin_warnings)
qilin_tool(qilin_native_test)
add_test(NAME qilin_native_test COMMAND qilin_native_test)
# The crash handler's report, from a host thread that says what it is: a bad access, and a stack
# overflow (which needs the handler's own stack). Judged by the report; not under the sanitizers,
# which take these faults themselves.
if(NOT QILIN_SANITIZE)
    add_executable(qilin_crash_report_test runtime/tests/crash_report_test.cpp)
    target_link_libraries(qilin_crash_report_test PRIVATE qilin_rt qilin_warnings)
    # (GCC sees that one class alone has an act() and calls it directly: no pure virtual call then.)
    target_compile_options(qilin_crash_report_test PRIVATE $<$<CXX_COMPILER_ID:GNU>:-fno-devirtualize>)
    qilin_tool(qilin_crash_report_test)
    add_test(NAME qilin_crash_report_test_fault COMMAND qilin_crash_report_test fault)
    set_tests_properties(qilin_crash_report_test_fault PROPERTIES TIMEOUT 60
        PASS_REGULAR_EXPRESSION "crashed: (an access violation|a segmentation fault|a bus error)[^\n]*\n  .not on a guest thread: on the test's thread[^\n]*\n  build: the test's build 1.2.3 \\((Windows|Linux|macOS) (x86-64|ARM64)\\)")
    add_test(NAME qilin_crash_report_test_overflow COMMAND qilin_crash_report_test overflow)
    set_tests_properties(qilin_crash_report_test_overflow PROPERTIES TIMEOUT 60
        PASS_REGULAR_EXPRESSION "crashed: (a stack overflow|a segmentation fault|a bus error)[^\n]*\n  .not on a guest thread: on the test's thread")
    add_test(NAME qilin_crash_report_test_writes COMMAND qilin_crash_report_test writes)
    set_tests_properties(qilin_crash_report_test_writes PROPERTIES TIMEOUT 60)
    foreach(kind abort purecall throw two-threads saving)
        add_test(NAME qilin_crash_report_test_${kind} COMMAND qilin_crash_report_test ${kind})
        set_tests_properties(qilin_crash_report_test_${kind} PROPERTIES TIMEOUT 60)
    endforeach()
    set_tests_properties(qilin_crash_report_test_saving PROPERTIES PASS_REGULAR_EXPRESSION "crashed: .*the save is written")
    set_tests_properties(qilin_crash_report_test_abort PROPERTIES PASS_REGULAR_EXPRESSION "crashed: an abort")
    # (Outside Windows the C++ library's own message, then its abort.)
    set_tests_properties(qilin_crash_report_test_purecall PROPERTIES PASS_REGULAR_EXPRESSION "crashed: an? (pure virtual|abort|error nothing caught)")
    set_tests_properties(qilin_crash_report_test_throw PROPERTIES
        PASS_REGULAR_EXPRESSION "crashed: an exception nothing caught[^\n]*: the test's own words")
    set_tests_properties(qilin_crash_report_test_two-threads PROPERTIES
        PASS_REGULAR_EXPRESSION "crashed: [^\n]*\n  .not on a guest thread[^\n]*\n  build: " FAIL_REGULAR_EXPRESSION "crashed: .*crashed: ")
    add_test(NAME qilin_crash_report_test_memory COMMAND qilin_crash_report_test memory)
    set_tests_properties(qilin_crash_report_test_memory PROPERTIES TIMEOUT 60)
    if(NOT WIN32)
        add_test(NAME qilin_crash_report_test_no_reader COMMAND qilin_crash_report_test no-reader)
    endif()
    # The log file stops at 64 MiB, but for a crash report after it.
    add_test(NAME qilin_crash_report_test_log COMMAND qilin_crash_report_test log)
    set_tests_properties(qilin_crash_report_test_log PROPERTIES TIMEOUT 120)
    add_test(NAME qilin_crash_report_test_out_of_memory COMMAND qilin_crash_report_test out-of-memory)
    add_test(NAME qilin_crash_report_test_fatal_out_of_memory COMMAND qilin_crash_report_test fatal-out-of-memory)
    set_tests_properties(qilin_crash_report_test_fatal_out_of_memory PROPERTIES TIMEOUT 60
                         PASS_REGULAR_EXPRESSION "mkdd: memory exhausted while preparing this game buffer")
    if(WIN32)
        add_test(NAME qilin_crash_report_test_execute_fault COMMAND qilin_crash_report_test execute-fault)
        set_tests_properties(qilin_crash_report_test_execute_fault PROPERTIES TIMEOUT 60
                             PASS_REGULAR_EXPRESSION "access violation \\(executing address")
        add_test(NAME qilin_crash_report_test_in_page_fault COMMAND qilin_crash_report_test in-page-fault)
        set_tests_properties(qilin_crash_report_test_in_page_fault PROPERTIES TIMEOUT 60
                             PASS_REGULAR_EXPRESSION "reading address .*NTSTATUS C000009C")
    endif()
    set_tests_properties(qilin_crash_report_test_out_of_memory PROPERTIES TIMEOUT 60
        PASS_REGULAR_EXPRESSION "crashed: an exception nothing caught[^\n]*\n  .not on a guest thread: on the out-of-memory test")
endif()
add_executable(qilin_frame_times_test host/tests/frame_times_test.cpp)
target_include_directories(qilin_frame_times_test PRIVATE host/include)
target_link_libraries(qilin_frame_times_test PRIVATE qilin_warnings)
qilin_tool(qilin_frame_times_test)
add_test(NAME qilin_frame_times_test COMMAND qilin_frame_times_test)
add_executable(qilin_fine_condition_test host/tests/fine_condition_test.cpp)
find_package(Threads REQUIRED)
target_link_libraries(qilin_fine_condition_test PRIVATE qilin_rt qilin_warnings Threads::Threads)
qilin_tool(qilin_fine_condition_test)
add_test(NAME qilin_fine_condition_test COMMAND qilin_fine_condition_test)

# The flight recorder: what the log says about a late picture (work, a wait, a pause of the game's own).
add_executable(qilin_flight_test runtime/tests/flight_test.cpp)
target_link_libraries(qilin_flight_test PRIVATE qilin_rt qilin_warnings Threads::Threads)
qilin_tool(qilin_flight_test)
add_test(NAME qilin_flight_test COMMAND qilin_flight_test)
# A capture's files: the PNG and tar writers (no window, no GPU).
add_executable(qilin_capture_test host/tests/capture_test.cpp host/src/capture.cpp host/src/png_write.cpp)
target_include_directories(qilin_capture_test PRIVATE host/include runtime/include)
find_package(Threads REQUIRED)  # (F9's PNGs made on a thread of their own, as the file thread does)
target_link_libraries(qilin_capture_test PRIVATE qilin_warnings Threads::Threads)
qilin_tool(qilin_capture_test)
add_test(NAME qilin_capture_test COMMAND qilin_capture_test)

# The thread model (the game's scheduler and interrupt layer) with guest
# functions written in C++: no game files needed.
add_executable(mkdd_threads_test mkdd/tests/threads_test.cpp mkdd/src/threads.cpp mkdd/src/fiber.cpp mkdd/src/os.cpp mkdd/src/restart.cpp mkdd/src/priority.cpp)
target_include_directories(mkdd_threads_test PRIVATE mkdd/src)
target_link_libraries(mkdd_threads_test PRIVATE qilin_dol qilin_rt qilin_warnings)
qilin_tool(mkdd_threads_test)
add_test(NAME mkdd_threads_test COMMAND mkdd_threads_test)
add_test(NAME mkdd_refused_threads_test COMMAND mkdd_threads_test --refused-threads)
foreach(language 0 1 4 5)  # the European console's SRAM: English, German, Italian, and one the disc hasn't
    add_test(NAME mkdd_pal_sram_test_${language} COMMAND mkdd_threads_test --pal-sram ${language})
    set_tests_properties(mkdd_pal_sram_test_${language} PROPERTIES TIMEOUT 60)
endforeach()
set_tests_properties(mkdd_refused_threads_test PROPERTIES TIMEOUT 60)
# The thread model's tests: 0.3 s on an idle computer, 107 s measured (2026-12-17, Wii Sports) while a
# parallel build (-j 32 on 16 cores) loaded every core, when each guest thread had a host thread of its own.
set_tests_properties(mkdd_threads_test PROPERTIES TIMEOUT 300)
add_test(NAME mkdd_threads_test_shutdown COMMAND mkdd_threads_test)
set_tests_properties(mkdd_threads_test_shutdown PROPERTIES TIMEOUT 300 ENVIRONMENT THREADS_TEST_LEAVE=shutdown
                     PASS_REGULAR_EXPRESSION "the game chose the console's menu: closing" FAIL_REGULAR_EXPRESSION "FAIL")
add_test(NAME mkdd_threads_test_poweroff COMMAND mkdd_threads_test)
set_tests_properties(mkdd_threads_test_poweroff PROPERTIES TIMEOUT 60 ENVIRONMENT THREADS_TEST_LEAVE=poweroff
                     PASS_REGULAR_EXPRESSION "shutdown ran each reset phase once and finalized the process"
                     FAIL_REGULAR_EXPRESSION "FAIL")
add_test(NAME mkdd_threads_test_restart COMMAND mkdd_threads_test)
set_tests_properties(mkdd_threads_test_restart PROPERTIES TIMEOUT 300 ENVIRONMENT THREADS_TEST_LEAVE=restart
                     PASS_REGULAR_EXPRESSION "all passed after OSResetSystem started the program again" FAIL_REGULAR_EXPRESSION "FAIL")
# A guest thread's faults, on a stack of its own (fiber.cpp): the report must come all the same, name the
# guest thread, and tell an overflow of that stack.
if(NOT QILIN_SANITIZE)
    foreach(kind fault overflow throw)
        add_test(NAME mkdd_threads_test_crash_${kind} COMMAND mkdd_threads_test --crash ${kind})
        set_tests_properties(mkdd_threads_test_crash_${kind} PROPERTIES TIMEOUT 30)
    endforeach()
    set_tests_properties(mkdd_threads_test_crash_fault PROPERTIES
        PASS_REGULAR_EXPRESSION "crashed: (an access violation|a segmentation fault|a bus error)[^\n]*\n  the guest's thread here:")
    set_tests_properties(mkdd_threads_test_crash_overflow PROPERTIES
        PASS_REGULAR_EXPRESSION "crashed: (a stack overflow|a segmentation fault|a bus error)[^\n]*\n  the guest's thread here:")
    set_tests_properties(mkdd_threads_test_crash_throw PROPERTIES
        PASS_REGULAR_EXPRESSION "crashed: an exception nothing caught[^\n]*: the guest thread's own words\n  the guest's thread here:")
endif()
# x86-64's shadow stacks (CET) keep the return addresses a second time, where a switch of stacks written
# by hand doesn't follow: a program with this file isn't marked as ready for them, whatever the
# distribution's compiler turns on by itself.
if(NOT WIN32 AND NOT APPLE AND CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64|amd64")
    set_property(SOURCE mkdd/src/fiber.cpp APPEND PROPERTY COMPILE_OPTIONS -fcf-protection=none)
endif()
# The GPU command stream's scan (the display lists copied as called): in pieces as a byte at a time.
add_executable(mkdd_command_scan_test mkdd/tests/command_scan_test.cpp)
target_include_directories(mkdd_command_scan_test PRIVATE mkdd/src)
target_link_libraries(mkdd_command_scan_test PRIVATE qilin_warnings)
qilin_tool(mkdd_command_scan_test)
add_test(NAME mkdd_command_scan_test COMMAND mkdd_command_scan_test)
set_tests_properties(mkdd_command_scan_test PROPERTIES TIMEOUT 60)
# What the recorder keeps between draws and frames, and what tells that memory changed.
add_executable(mkdd_recorder_data_test mkdd/tests/recorder_data_test.cpp mkdd/src/memory_watch.cpp)
target_include_directories(mkdd_recorder_data_test PRIVATE mkdd/src)
target_link_libraries(mkdd_recorder_data_test PRIVATE qilin_warnings qilin_rt)
qilin_tool(mkdd_recorder_data_test)
add_test(NAME mkdd_recorder_data_test COMMAND mkdd_recorder_data_test)
set_tests_properties(mkdd_recorder_data_test PROPERTIES TIMEOUT 30)
# What a weak phone is given: its GPU's load, its cores (no GPU or phone needed).
add_executable(mkdd_weak_device_test mkdd/tests/weak_device_test.cpp)
target_include_directories(mkdd_weak_device_test PRIVATE mkdd/src host/include)
target_link_libraries(mkdd_weak_device_test PRIVATE qilin_warnings)
qilin_tool(mkdd_weak_device_test)
add_test(NAME mkdd_weak_device_test COMMAND mkdd_weak_device_test)
set_tests_properties(mkdd_weak_device_test PROPERTIES TIMEOUT 60)
# The guest's clock: pauses and host stops (sleep, a debugger) left out of the time base.
add_executable(mkdd_background_test mkdd/tests/background_test.cpp)
target_include_directories(mkdd_background_test PRIVATE mkdd/src)
target_link_libraries(mkdd_background_test PRIVATE qilin_warnings)
qilin_tool(mkdd_background_test)
add_test(NAME mkdd_background_test COMMAND mkdd_background_test)
# Texture packs with the names packs made for Dolphin have.
add_executable(mkdd_pack_names_test mkdd/tests/pack_names_test.cpp mkdd/src/pack_names.cpp)
target_include_directories(mkdd_pack_names_test PRIVATE mkdd/src host/include runtime/include)
target_link_libraries(mkdd_pack_names_test PRIVATE qilin_warnings)
qilin_tool(mkdd_pack_names_test)
add_test(NAME mkdd_pack_names_test COMMAND mkdd_pack_names_test)
add_executable(mkdd_guest_clock_test mkdd/tests/guest_clock_test.cpp)
target_include_directories(mkdd_guest_clock_test PRIVATE mkdd/src)
target_link_libraries(mkdd_guest_clock_test PRIVATE qilin_warnings)
qilin_tool(mkdd_guest_clock_test)
add_test(NAME mkdd_guest_clock_test COMMAND mkdd_guest_clock_test)
set_tests_properties(mkdd_guest_clock_test PROPERTIES TIMEOUT 60)

# The poll clock's alarm, and the last stretch before a deadline.
add_executable(mkdd_idle_test mkdd/tests/idle_test.cpp)
target_include_directories(mkdd_idle_test PRIVATE mkdd/src runtime/include)
target_link_libraries(mkdd_idle_test PRIVATE qilin_warnings)
if(NOT WIN32)
    find_package(Threads REQUIRED)
    target_link_libraries(mkdd_idle_test PRIVATE Threads::Threads)
endif()
qilin_tool(mkdd_idle_test)
add_test(NAME mkdd_idle_test COMMAND mkdd_idle_test)
set_tests_properties(mkdd_idle_test PROPERTIES TIMEOUT 30)

# The settings file's reader and writer.
add_executable(mkdd_settings_test mkdd/tests/settings_test.cpp mkdd/src/menu_text.cpp mkdd/src/settings.cpp mkdd/src/lan.cpp)
target_include_directories(mkdd_settings_test PRIVATE mkdd/src host/include)
target_link_libraries(mkdd_settings_test PRIVATE qilin_rt qilin_warnings)
qilin_tool(mkdd_settings_test)
add_test(NAME mkdd_settings_test COMMAND mkdd_settings_test)
# The file thread the settings and F9 captures are written on in play (host/include/qilin/host/file_worker.hpp).
find_package(Threads REQUIRED)
add_executable(qilin_file_worker_test host/tests/file_worker_test.cpp)
target_include_directories(qilin_file_worker_test PRIVATE host/include)
target_link_libraries(qilin_file_worker_test PRIVATE qilin_rt qilin_warnings Threads::Threads)
qilin_tool(qilin_file_worker_test)
add_test(NAME qilin_file_worker_test COMMAND qilin_file_worker_test)
set_tests_properties(qilin_file_worker_test PROPERTIES TIMEOUT 60)
# The widened picture without the game: the aspect getters and the cameras over
# guest memory, the HUD's placing through the recorder (no window, no GPU). With the host layer:
# texture.cpp's texture packs read and write PNG files through it (SDL).
if(QILIN_HOST)
    add_executable(mkdd_enhance_test mkdd/tests/enhance_test.cpp mkdd/src/enhance.cpp mkdd/src/hud.cpp mkdd/src/sound_mix.cpp mkdd/src/recorder.cpp mkdd/src/latency.cpp
                   mkdd/src/texture.cpp mkdd/src/pack_names.cpp mkdd/src/memory_watch.cpp mkdd/src/priority.cpp)
    target_include_directories(mkdd_enhance_test PRIVATE mkdd/src host/include)
    target_link_libraries(mkdd_enhance_test PRIVATE qilin_dol qilin_rt qilin_host qilin_warnings)
    qilin_tool(mkdd_enhance_test)
    add_test(NAME mkdd_enhance_test COMMAND mkdd_enhance_test)
endif()
# The controller ports: bindings to a GameCube controller, and scripted input.
add_executable(mkdd_input_test mkdd/tests/input_test.cpp mkdd/src/input.cpp mkdd/src/driving.cpp mkdd/src/lap_book.cpp mkdd/src/settings.cpp mkdd/src/lan.cpp)
target_include_directories(mkdd_input_test PRIVATE mkdd/src host/include)
target_link_libraries(mkdd_input_test PRIVATE qilin_dol qilin_rt qilin_warnings)
qilin_tool(mkdd_input_test)
add_test(NAME mkdd_input_test COMMAND mkdd_input_test)
add_executable(mkdd_touch_test mkdd/tests/touch_test.cpp mkdd/src/android_touch.cpp)
target_include_directories(mkdd_touch_test PRIVATE mkdd/src)
target_link_libraries(mkdd_touch_test PRIVATE qilin_dol qilin_rt qilin_warnings Threads::Threads)
qilin_tool(mkdd_touch_test)
add_test(NAME mkdd_touch_test COMMAND mkdd_touch_test)

# The lifter's differential test: random encodings of every instruction in the
# slice, lifted at build time, run against an independent reference interpreter.
add_executable(qilin_difftest_gen recomp/tests/difftest/gen.cpp)
target_link_libraries(qilin_difftest_gen PRIVATE qilin_core qilin_warnings)
qilin_tool(qilin_difftest_gen)
add_custom_command(
    OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/difftest_cases.cpp
    COMMAND qilin_difftest_gen ${CMAKE_CURRENT_BINARY_DIR}/difftest_cases.cpp 96
    DEPENDS qilin_difftest_gen
    COMMENT "Generating the lifter's differential test cases")
add_executable(qilin_difftest
    recomp/tests/difftest/run.cpp
    recomp/tests/difftest/ref.cpp
    ${CMAKE_CURRENT_BINARY_DIR}/difftest_cases.cpp)
target_include_directories(qilin_difftest PRIVATE recomp/tests/difftest)
target_link_libraries(qilin_difftest PRIVATE qilin_core qilin_rt qilin_warnings)
qilin_tool(qilin_difftest)
# Generated code: the lifter's output isn't held to our warning set (unused labels, locals).
if(MSVC)
    set_source_files_properties(${CMAKE_CURRENT_BINARY_DIR}/difftest_cases.cpp PROPERTIES COMPILE_OPTIONS "/w;/bigobj")
else()
    set_source_files_properties(${CMAKE_CURRENT_BINARY_DIR}/difftest_cases.cpp PROPERTIES COMPILE_OPTIONS "-w")
endif()
add_test(NAME qilin_difftest COMMAND qilin_difftest)
# Small programs (calls, loops, branches, single mode across instructions) against the same
# reference: what the lifter does across instructions, which the test above can't see.
add_executable(qilin_seqtest_gen recomp/tests/difftest/seqgen.cpp)
target_include_directories(qilin_seqtest_gen PRIVATE recomp/tests/difftest runtime/include)
target_link_libraries(qilin_seqtest_gen PRIVATE qilin_core qilin_warnings)
qilin_tool(qilin_seqtest_gen)
add_custom_command(
    OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/seqtest_cases.cpp
    COMMAND qilin_seqtest_gen ${CMAKE_CURRENT_BINARY_DIR}/seqtest_cases.cpp
    DEPENDS qilin_seqtest_gen
    COMMENT "Generating the lifter's sequence test cases")
add_executable(qilin_seqtest
    recomp/tests/difftest/seqrun.cpp
    recomp/tests/difftest/ref.cpp
    ${CMAKE_CURRENT_BINARY_DIR}/seqtest_cases.cpp)
target_include_directories(qilin_seqtest PRIVATE recomp/tests/difftest)
target_link_libraries(qilin_seqtest PRIVATE qilin_core qilin_rt qilin_warnings)
qilin_tool(qilin_seqtest)
set_source_files_properties(${CMAKE_CURRENT_BINARY_DIR}/seqtest_cases.cpp PROPERTIES COMPILE_OPTIONS "$<IF:$<CXX_COMPILER_ID:MSVC>,/w;/bigobj,-w>")
# Keep line numbers for generated cases without full GCC sanitizer debug data.
if(QILIN_SANITIZE AND CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    set_property(SOURCE ${CMAKE_CURRENT_BINARY_DIR}/seqtest_cases.cpp APPEND PROPERTY COMPILE_OPTIONS -g1)
endif()
add_test(NAME qilin_seqtest COMMAND qilin_seqtest)

# The same reference against the game's own code (recomp/tests/difftest/game.cpp): main.dol
# lifted with the library plan, each lifted function run from made-up states. Not part of "all"
# (32 large files): build the target qilin_game_difftest, then run it on main.dol. Its lifted
# code is compiled with our warning set, which is what shows the lifter's output is clean.
if(QILIN_GAME_DOL)
    set(gen_all ${CMAKE_CURRENT_BINARY_DIR}/generated_all)
    set(gen_all_sources ${gen_all}/table.cpp ${gen_all}/replaced.cpp)
    foreach(i RANGE 31)
        if(i LESS 10)
            set(i "0${i}")
        endif()
        list(APPEND gen_all_sources ${gen_all}/lifted_0${i}.cpp)
    endforeach()
    add_custom_command(
        OUTPUT ${gen_all}/functions.hpp ${gen_all_sources}
        COMMAND qilin lift ${QILIN_GAME_DOL} -o ${gen_all} --plans ${CMAKE_CURRENT_SOURCE_DIR}/data --files 32
        DEPENDS qilin ${QILIN_GAME_DOL} ${CMAKE_CURRENT_SOURCE_DIR}/data/GM4E01/plan.tsv ${CMAKE_CURRENT_SOURCE_DIR}/data/GM4P01/plan.tsv
        COMMENT "Lifting main.dol for the differential test")
    add_executable(qilin_game_difftest EXCLUDE_FROM_ALL recomp/tests/difftest/game.cpp recomp/tests/difftest/ref.cpp
                   ${gen_all_sources})
    target_include_directories(qilin_game_difftest PRIVATE recomp/tests/difftest ${gen_all})
    target_link_libraries(qilin_game_difftest PRIVATE qilin_core qilin_rt qilin_warnings)
    qilin_tool(qilin_game_difftest)
    if(MSVC)
        target_compile_options(qilin_game_difftest PRIVATE /bigobj /MP6)
        target_link_options(qilin_game_difftest PRIVATE /STACK:16777216)  # lifted calls nest as the guest's do
    endif()
    # JAudio's native routine against main.dol's own instructions: no lifted code in it, so quick to build.
    add_executable(qilin_native_audio_check EXCLUDE_FROM_ALL recomp/tests/difftest/native_audio.cpp recomp/tests/difftest/ref.cpp)
    target_include_directories(qilin_native_audio_check PRIVATE recomp/tests/difftest)
    target_link_libraries(qilin_native_audio_check PRIVATE qilin_core qilin_rt qilin_warnings)
    qilin_tool(qilin_native_audio_check)
endif()

# The runtime's floating-point helpers against exact rational arithmetic
# (recomp/tests/fp/fp_check.py): rounding, the NI flush, round25, the single
# multiply-add's one rounding, conversions, quantisation, and fres/frsqrte
# (with exact results from Andrew Church's tests). Built with this compiler and run on this
# CPU, so each CI platform checks its own FPU's part in the results.
add_executable(qilin_fp_eval recomp/tests/fp/fp_eval.cpp)
target_link_libraries(qilin_fp_eval PRIVATE qilin_rt qilin_warnings)
qilin_tool(qilin_fp_eval)
find_package(Python3 COMPONENTS Interpreter)
if(Python3_FOUND)
    # The headers a kit gives the player's compiler: every one the lifted code reads, and no other.
    # The Android app's texts: every one has a phrase in each language (tools/player-kit/android, Say.java).
    add_test(NAME qilin_android_text_test COMMAND Python3::Interpreter ${CMAKE_CURRENT_SOURCE_DIR}/tools/tests/android_text_test.py)
    add_test(NAME qilin_kit_headers_test COMMAND Python3::Interpreter -B ${CMAKE_CURRENT_SOURCE_DIR}/tools/player-kit/check-kit-includes.py)
    add_test(NAME qilin_fp_check COMMAND Python3::Interpreter ${CMAKE_CURRENT_SOURCE_DIR}/recomp/tests/fp/fp_check.py
             $<TARGET_FILE:qilin_fp_eval> --cases 40000)
endif()

# The game's runtime: everything in mkdd but the code lifted from main.dol.
set(mkdd_runtime_sources mkdd/src/save_history.cpp mkdd/src/latency.cpp mkdd/src/main.cpp mkdd/src/boot.cpp mkdd/src/os.cpp mkdd/src/dvd.cpp mkdd/src/vi.cpp mkdd/src/threads.cpp mkdd/src/fiber.cpp mkdd/src/gpu.cpp mkdd/src/video.cpp mkdd/src/pad.cpp mkdd/src/pilot.cpp mkdd/src/card.cpp mkdd/src/exi.cpp mkdd/src/eth.cpp mkdd/src/lan.cpp mkdd/src/ar.cpp mkdd/src/later.cpp mkdd/src/hw.cpp mkdd/src/dsp.cpp mkdd/src/dsp_core.cpp mkdd/src/dsp_fast.cpp mkdd/src/recorder.cpp mkdd/src/texture.cpp mkdd/src/pack_names.cpp mkdd/src/memory_watch.cpp mkdd/src/renderer.cpp mkdd/src/interp.cpp mkdd/src/mtxtag.cpp mkdd/src/settings.cpp mkdd/src/restart.cpp mkdd/src/profile.cpp mkdd/src/menu.cpp mkdd/src/priority.cpp)
list(APPEND mkdd_runtime_sources mkdd/src/dsp_trace.cpp)  # (MKDD_AUDIO_DUMP, MKDD_AUDIO_TRACE)
list(APPEND mkdd_runtime_sources mkdd/src/input.cpp mkdd/src/late_input.cpp mkdd/src/menu_text.cpp mkdd/src/phone.cpp mkdd/src/android_touch.cpp mkdd/src/driving.cpp mkdd/src/lap_book.cpp)  # the controller ports (input.hpp)
list(APPEND mkdd_runtime_sources mkdd/src/enhance.cpp mkdd/src/hud.cpp mkdd/src/sound_mix.cpp)  # the widened picture (enhance.hpp)
list(APPEND mkdd_runtime_sources ${mkdd_fsr3_sources})  # AMD FSR 3 (renderer.cpp)
list(APPEND mkdd_runtime_sources mkdd/src/dsp_compare.cpp)  # (MKDD_DSP_COMPARE, MKDD_DSP_RECORD)
# Windows: the game's manifest (UTF-8 for every narrow path and string, long paths): MSVC's linker
# takes the .manifest, MinGW links the resource (where there is a resource compiler: the option
# QILIN_WINDOWS_RESOURCES, launcher.cmake's, which enables RC; zig has none).
function(mkdd_manifest target)
    if(MSVC)
        target_sources(${target} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/mkdd/res/mkdd.manifest)
    elseif(WIN32 AND QILIN_WINDOWS_RESOURCES)
        target_sources(${target} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/mkdd/res/mkdd.rc)
    endif()
endfunction()
if(WIN32 AND (MSVC OR QILIN_WINDOWS_RESOURCES))  # the manifest at work: paths in any script through the narrow APIs
    add_executable(mkdd_utf8_paths_test mkdd/tests/utf8_paths_test.cpp)
    target_link_libraries(mkdd_utf8_paths_test PRIVATE qilin_warnings)
    target_include_directories(mkdd_utf8_paths_test PRIVATE runtime/include)  # (qilin/path.hpp)
    mkdd_manifest(mkdd_utf8_paths_test)
    add_test(NAME mkdd_utf8_paths_test COMMAND mkdd_utf8_paths_test)
endif()

# ---- The game: built only from the player's own main.dol ----
# cmake -DQILIN_GAME_DOL=<extracted disc>/sys/main.dol: qilin lift turns it
# into C++ at build time (into the build tree, never the source tree), with the
# library plan in data/GM4E01, and the mkdd executable is built from that.
set(QILIN_GAME_DOL "" CACHE FILEPATH "Mario Kart: Double Dash!! main.dol (GM4E01; GM4P01 derived, experimental): builds the mkdd executable")
if(QILIN_GAME_DOL)
    if(NOT QILIN_HOST)
        message(FATAL_ERROR "the game needs the host platform layer: configure with QILIN_HOST=ON")
    endif()
    if(QILIN_IOS)
        message(FATAL_ERROR "iOS builds make the iOS kit only: the game is linked by its Xcode project (tools/player-kit/ios)")
    endif()
    set(QILIN_LIFT_FILES 64)
    # The library plan: by default the one of main.dol's build, data/<disc ID>/plan.tsv (qilin lift
    # --plans: GM4E01's, or GM4P01's, derived and unchecked); a file here overrides it.
    set(QILIN_GAME_PLAN "" CACHE FILEPATH "A library plan for qilin lift instead of data/<disc ID>/plan.tsv")
    if(QILIN_GAME_PLAN)
        set(lift_plan --plan ${QILIN_GAME_PLAN})
        set(lift_plan_files ${QILIN_GAME_PLAN})
    else()
        set(lift_plan --plans ${CMAKE_CURRENT_SOURCE_DIR}/data)
        set(lift_plan_files ${CMAKE_CURRENT_SOURCE_DIR}/data/GM4E01/plan.tsv ${CMAKE_CURRENT_SOURCE_DIR}/data/GM4P01/plan.tsv)
    endif()
    set(gen ${CMAKE_CURRENT_BINARY_DIR}/generated)
    set(gen_sources ${gen}/table.cpp ${gen}/replaced.cpp)
    math(EXPR last "${QILIN_LIFT_FILES} - 1")
    foreach(i RANGE ${last})
        string(LENGTH "${i}" len)
        if(len EQUAL 1)
            set(i "00${i}")
        elseif(len EQUAL 2)
            set(i "0${i}")
        endif()
        list(APPEND gen_sources ${gen}/lifted_${i}.cpp)
    endforeach()
    add_custom_command(
        OUTPUT ${gen}/functions.hpp ${gen_sources}
        COMMAND qilin lift ${QILIN_GAME_DOL} -o ${gen} ${lift_plan}
                --files ${QILIN_LIFT_FILES}
        DEPENDS qilin ${QILIN_GAME_DOL} ${lift_plan_files}
        COMMENT "Lifting the game's main.dol to C++")
    add_executable(mkdd ${mkdd_runtime_sources} ${gen_sources})
    mkdd_manifest(mkdd)
    target_include_directories(mkdd PRIVATE mkdd/src ${gen})
    target_link_libraries(mkdd PRIVATE qilin_rt qilin_dol qilin_disc qilin_host qilin_imgui SDL3::SDL3-static)
    if(WIN32)
        target_link_libraries(mkdd PRIVATE winmm ws2_32)  # timeBeginPeriod (main.cpp); the LAN's sockets (lan.cpp)
    endif()
    target_compile_definitions(mkdd PRIVATE MKDD_VERSION="${PROJECT_VERSION}")
    # Our own sources get the warning set; the lifter's output doesn't (unused labels and locals).
    set_source_files_properties(mkdd/src/main.cpp mkdd/src/boot.cpp mkdd/src/os.cpp mkdd/src/dvd.cpp mkdd/src/vi.cpp mkdd/src/threads.cpp mkdd/src/fiber.cpp mkdd/src/gpu.cpp mkdd/src/video.cpp mkdd/src/pad.cpp mkdd/src/pilot.cpp mkdd/src/card.cpp mkdd/src/exi.cpp mkdd/src/eth.cpp mkdd/src/lan.cpp mkdd/src/ar.cpp mkdd/src/later.cpp mkdd/src/hw.cpp mkdd/src/dsp.cpp mkdd/src/ax.cpp mkdd/src/recorder.cpp mkdd/src/texture.cpp mkdd/src/pack_names.cpp mkdd/src/memory_watch.cpp mkdd/src/settings.cpp
        PROPERTIES COMPILE_OPTIONS "$<IF:$<CXX_COMPILER_ID:MSVC>,/W4;/permissive-,-Wall;-Wextra;-Wpedantic;-Wshadow>")
    # The renderer writes Vulkan structures {sType} with the rest zeroed, as the host layer does.
    set_source_files_properties(mkdd/src/renderer.cpp mkdd/src/menu.cpp
        PROPERTIES COMPILE_OPTIONS "$<IF:$<CXX_COMPILER_ID:MSVC>,/W4;/permissive-,-Wall;-Wextra;-Wpedantic;-Wshadow;-Wno-missing-field-initializers>")
    if(MSVC)
        set_source_files_properties(${gen_sources} PROPERTIES COMPILE_OPTIONS "/w;/bigobj")
        # Lifted code calls nest as deeply as the guest's: a large host stack.
        target_link_options(mkdd PRIVATE /STACK:16777216)
        # MSBuild compiles one project's files one at a time without this: the lifted files take long.
        # Bounded: a lifted file's compiler takes up to about 1 GB, and unbounded /MP with several
        # builds at once ran a 32 GB PC out of memory. At most 6, no more than the processor has threads,
        # and as the memory holds at 1 GB each beside about 3 GB for Windows and Visual Studio.
        cmake_host_system_information(RESULT qilin_memory_mb QUERY TOTAL_PHYSICAL_MEMORY)
        cmake_host_system_information(RESULT qilin_threads QUERY NUMBER_OF_LOGICAL_CORES)
        math(EXPR qilin_mp "(${qilin_memory_mb} - 3000) / 1000")
        foreach(most IN ITEMS 6 ${qilin_threads})
            if(qilin_mp GREATER most)
                set(qilin_mp ${most})
            endif()
        endforeach()
        if(qilin_mp LESS 1)
            set(qilin_mp 1)
        endif()
        target_compile_options(mkdd PRIVATE /MP${qilin_mp})
    else()
        if(QILIN_SANITIZE AND NOT QILIN_SANITIZE_LIFTED)
            set_source_files_properties(${gen_sources} PROPERTIES COMPILE_OPTIONS "-w;-fno-sanitize=all;-g0")
        else()
            # (Clang's and GCC's vectorisers off, as in the player kit: QILIN_LIFTED_OPTIONS below says why.)
            set_source_files_properties(${gen_sources} PROPERTIES COMPILE_OPTIONS
                                        "-w;$<IF:$<CXX_COMPILER_ID:GNU>,-fno-tree-slp-vectorize;-fno-tree-loop-vectorize,-fno-slp-vectorize;-fno-vectorize>")
        endif()
    endif()
    # The DSP microcode, lifted beside the game's code (never into the source tree).
    add_custom_command(
        OUTPUT ${gen}/dsp_ucode.cpp
        COMMAND qilin-dsp lift ${QILIN_GAME_DOL} -o ${gen}/dsp_ucode.cpp
        DEPENDS qilin-dsp ${QILIN_GAME_DOL}
        COMMENT "Lifting the DSP microcode in main.dol to C++")
    target_sources(mkdd PRIVATE ${gen}/dsp_ucode.cpp)
    set_source_files_properties(${gen}/dsp_ucode.cpp PROPERTIES COMPILE_OPTIONS "$<IF:$<CXX_COMPILER_ID:MSVC>,/w,-w>")
    set_source_files_properties(mkdd/src/dsp_compare.cpp mkdd/src/dsp_core.cpp mkdd/src/dsp_fast.cpp PROPERTIES COMPILE_OPTIONS "$<IF:$<CXX_COMPILER_ID:MSVC>,/W4;/permissive-,-Wall;-Wextra;-Wpedantic;-Wshadow>")
    # The microcode driven without the game (docs/audio.md): run by hand, it needs the disc's files.
    add_executable(mkdd_dsp_check mkdd/tests/dsp_game_check.cpp mkdd/src/dsp_compare.cpp mkdd/src/dsp_core.cpp mkdd/src/dsp_fast.cpp ${gen}/dsp_ucode.cpp)
    target_include_directories(mkdd_dsp_check PRIVATE mkdd/src)
    target_compile_definitions(mkdd_dsp_check PRIVATE MKDD_DSP_SPOIL_DEAD)  # (--compare: what the native routines leave alone is filled with rubbish)
    target_link_libraries(mkdd_dsp_check PRIVATE qilin_dol)
    qilin_tool(mkdd_dsp_check)
endif()

# ---- The player kit: everything mkdd needs but the code lifted from main.dol ----
# For the downloads (tools/player-kit), as Toy Commander's and Punch-Out's:
# the game's runtime and every library it links (the disc reader, the host
# layer, SDL3, Dear ImGui, volk) in one archive (kit/lib/libmkdd_kit.a), the
# headers the lifted code includes (kit/include: three of the runtime's;
# kit/sound: dsp_core.hpp for the DSP microcode's), the tools the launcher's steps run
# (qilin-disc, qilin, qilin-dsp), the library plan (kit/plan.tsv), and
# kit/build-flags.txt: how the launcher (tools/player-kit/launcher, build.cpp)
# compiles and links the code it lifts from the player's own disc. Windows:
# cross-compiled on Linux with llvm-mingw (package.sh). Linux: built with the
# zig the download bundles, so the archive's libc++ is the one the player's
# compiles link with (package-linux.sh). macOS: universal, with Apple's clang
# (package-macos.sh, tools/player-kit/macos.cmake).
# (QILIN_PLAYER_KIT: above, with qilin-dsp.)
# What the lifted code is compiled with, in build-flags.txt (all the kits' compilers are Clang), as
# the mkdd target's:
# -g0: zig's Clang writes debug information unless told not to, which was a quarter of the player's
# build time, a third of its memory and four fifths of its objects.
# No vectorisers: the lifter writes the paired singles as vectors itself. Left on, they gather
# registers a caller has just stored one by one into the Cpu with 16-byte loads (which wait for the
# stores to reach the cache), end functions with a vzeroupper, and take a twelfth of the compile time.
# QILIN_LIFTED_TEXT: cpu.hpp leaves out the headers only the runtime needs.
set(QILIN_LIFTED_OPTIONS -g0 -ffp-contract=off -fno-vectorize -fno-slp-vectorize -DQILIN_LIFTED_TEXT)
if(QILIN_PLAYER_KIT)
    if(NOT QILIN_HOST OR NOT TARGET SDL3-static)
        message(FATAL_ERROR "the player kit needs the host layer with SDL3 built statically (QILIN_HOST=ON)")
    endif()
    add_library(mkdd_kit_main STATIC ${mkdd_runtime_sources})
    target_include_directories(mkdd_kit_main PRIVATE mkdd/src)
    target_link_libraries(mkdd_kit_main PRIVATE qilin_rt qilin_dol qilin_disc qilin_host qilin_imgui SDL3::SDL3-static qilin_warnings)
    target_compile_definitions(mkdd_kit_main PRIVATE MKDD_VERSION="${PROJECT_VERSION}")
    if(NOT MSVC)  # Vulkan structures written {sType}, as in the host layer
        set_source_files_properties(mkdd/src/renderer.cpp mkdd/src/menu.cpp PROPERTIES COMPILE_OPTIONS -Wno-missing-field-initializers)
    endif()
    set(kit_libraries mkdd_kit_main qilin_rt qilin_dol qilin_disc ${QILIN_DISC_LIBRARIES} qilin_host qilin_imgui qilin_volk SDL3-static)
    set(kit_archive "${CMAKE_BINARY_DIR}/kit/libmkdd_kit.a")
    string(JOIN " " lifted_text ${QILIN_LIFTED_OPTIONS})
    if(ANDROID)
        qilin_player_kit_android()
    elseif(QILIN_IOS)
        qilin_player_kit_ios()  # tools/player-kit/ios.cmake: mkdd_ios_kit
    elseif(APPLE)
        qilin_player_kit_macos()  # tools/player-kit/macos.cmake
    else()
        set(mri "CREATE ${kit_archive}\n")
        foreach(library IN LISTS kit_libraries)
            string(APPEND mri "ADDLIB $<TARGET_FILE:${library}>\n")
        endforeach()
        string(APPEND mri "SAVE\nEND\n")
        file(GENERATE OUTPUT "${CMAKE_BINARY_DIR}/kit/mkdd_kit.mri" CONTENT "${mri}")
        if(MSVC)  # (the kit's own tools are zig's or MinGW's: this one is to see that its parts go together)
            set(kit_archive "${CMAKE_BINARY_DIR}/kit/mkdd_kit.lib")
            set(kit_members ${kit_libraries})
            list(TRANSFORM kit_members REPLACE "(.+)" "$<TARGET_FILE:\\1>")
            add_custom_command(OUTPUT "${kit_archive}"
                COMMAND "${CMAKE_COMMAND}" -E make_directory "${CMAKE_BINARY_DIR}/kit"
                COMMAND "${CMAKE_AR}" /NOLOGO /IGNORE:4006 /IGNORE:4221 "/OUT:${kit_archive}" ${kit_members}
                DEPENDS ${kit_libraries} COMMENT "Merging the player kit's libraries" VERBATIM)
        else()
        add_custom_command(OUTPUT "${kit_archive}"
            COMMAND "${CMAKE_COMMAND}" -E make_directory "${CMAKE_BINARY_DIR}/kit"
            COMMAND "${CMAKE_COMMAND}" "-DAR=${CMAKE_AR}" "-DMRI=${CMAKE_BINARY_DIR}/kit/mkdd_kit.mri" "-DOUT=${kit_archive}"
                    -P "${CMAKE_SOURCE_DIR}/tools/player-kit/merge.cmake"
            DEPENDS ${kit_libraries} "${CMAKE_BINARY_DIR}/kit/mkdd_kit.mri"
            COMMENT "Merging the player kit's libraries" VERBATIM)
        endif()
        add_custom_target(mkdd_kit ALL DEPENDS "${kit_archive}")
        if(WIN32)
            # The system libraries SDL3 and the runtime need (MinGW names).
            # Lifted calls nest as deeply as the guest's: a 16 MB main stack,
            # as MSVC's /STACK. The game's manifest (mkdd_manifest.o: UTF-8
            # paths, long paths) and icon (icon.o) are objects of their own:
            # from an archive, nothing would pull them in.
            set(kit_system_libraries -lm -lkernel32 -luser32 -lgdi32 -lwinmm -lws2_32 -limm32 -lole32 -loleaut32 -lversion -luuid -ladvapi32
                -lsetupapi -lshell32 -ldinput8 -lwinspool -lcomdlg32)
            set(kit_ldflags "-static -O2 -Wl,--stack,16777216")
            set(kit_objects " $kit/lib/mkdd_manifest.o $kit/lib/icon.o")
            set(kit_native "")  # the launcher's default, -march=native (FMA for the GameCube's fused multiply-adds)
        elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
            # SDL3 loads X11, Wayland, the sound servers and Vulkan at run
            # time: the game links only glibc's own libraries (and zig's libc++).
            # Lifted calls nest deeply: the main thread's stack is the
            # system's (8 MB by default), as the mkdd target's.
            set(kit_system_libraries -lm -ldl -lpthread -lrt)
            # (zig compiles as for a shared library, and with a frame pointer. The lifted functions are
            # short of registers, and every loop reads the poll flag, through a table without the second.)
            string(APPEND lifted_text " -fomit-frame-pointer -fvisibility=hidden")
            # -g0: zig c++ writes debug information of its own accord. It took 27 to 35 % of a compile's
            # time and made its object 7 to 14 times as large (measured on lifted code, zig 0.17.1).
            string(PREPEND lifted_text "-g0 ")
            # -nostdlib++, -rtlib=none: zig's C++ library and compiler runtime are in the kit, built
            # (package-linux.sh, zig-libraries.sh); zig would compile them from source for the first link.
            set(kit_ldflags "-O2 -nostdlib++ -rtlib=none")
            set(kit_objects " $kit/lib/libc++.a $kit/lib/libc++abi.a $kit/lib/libunwind.a $kit/lib/libcompiler_rt.a")
            # For the player's processor: x86-64's -march. ARM64 stays portable, as the packaged runtime is: a
            # processor can be known by a name whose instructions (SVE) its firmware or kernel doesn't offer, and
            # the game then ends with "illegal instruction". zig also builds C++ support libraries as it links, so
            # the link is told the same (MetropolisStreetRacer--QilinRecomp#4).
            if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64|ARM64)$")
                set(kit_native "native = -mcpu=generic\n")
                string(APPEND kit_ldflags " -mcpu=generic")
            else()
                set(kit_native "native = -march=native\n")
            endif()
            # The system the game is compiled for, named: the C library this kit was built on, not the player's. Left
            # out, zig looks at the player's system (/usr/bin/env, its libc, /usr/include) at each call, and the game
            # asks for that C library's newest parts: it then stops starting where another one is in place (a Flatpak's
            # or Steam's container, Bazzite and Silverblue gone back to an earlier image).
            if(CMAKE_CXX_COMPILER MATCHES "zig")
                execute_process(COMMAND getconf GNU_LIBC_VERSION OUTPUT_VARIABLE kit_glibc ERROR_QUIET)
                if(NOT kit_glibc MATCHES "^glibc ([0-9]+\\.[0-9]+)")
                    message(FATAL_ERROR "getconf names no glibc version (${kit_glibc}): the player kit's compiler needs it")
                endif()
                string(REPLACE arm64 aarch64 kit_target "-target ${CMAKE_SYSTEM_PROCESSOR}-linux-gnu.${CMAKE_MATCH_1}")
                string(PREPEND lifted_text "${kit_target} ")
                string(PREPEND kit_ldflags "${kit_target} ")
            endif()
        else()
            message(FATAL_ERROR "no player kit for ${CMAKE_SYSTEM_NAME} yet")
        endif()
        string(JOIN " " kit_system_text ${kit_system_libraries})
        # Read by the launcher (tools/player-kit/launcher/build.cpp): `name = value`
        # lines, $kit the kit's folder.
        file(WRITE "${CMAKE_BINARY_DIR}/kit/build-flags.txt"
            "# Written by CMake for the player kit (QILIN_PLAYER_KIT).\n"
            "cxxflags = -O2 -DNDEBUG -std=c++23 -w ${lifted_text} -I$kit/include -I$kit/sound\n"
            "${kit_native}"
            "ldflags = ${kit_ldflags}\n"
            "libs = $kit/lib/libmkdd_kit.a${kit_objects} ${kit_system_text}\n")
        # Linked with stand-ins for the lifted code (the game's, and the DSP
        # microcode's empty table): the kit is complete.
        add_executable(mkdd_kit_link_check tools/player-kit/link_check.cpp mkdd/src/dsp_no_ucode.cpp)
        target_include_directories(mkdd_kit_link_check PRIVATE runtime/include mkdd/src)
        if(MSVC)
            # (The list is MinGW's names, for the kit; the manifest is the game's own object, added below.)
            list(TRANSFORM kit_system_libraries REPLACE "^-l(.+)$" "\\1.lib" OUTPUT_VARIABLE kit_check_libraries)
            list(REMOVE_ITEM kit_check_libraries m.lib)
            target_link_options(mkdd_kit_link_check PRIVATE /MANIFEST:NO)
        else()
            set(kit_check_libraries ${kit_system_libraries})
        endif()
        target_link_libraries(mkdd_kit_link_check PRIVATE "${kit_archive}" ${kit_check_libraries})
        add_dependencies(mkdd_kit_link_check mkdd_kit)
        if(WIN32)
            add_library(mkdd_kit_manifest OBJECT mkdd/res/mkdd.rc)
            target_sources(mkdd_kit_link_check PRIVATE $<TARGET_OBJECTS:mkdd_kit_manifest>)
            # The game's icon (the launcher's), linked into it on the player's PC.
            add_dependencies(mkdd_kit qilin_game_icon mkdd_kit_manifest)
            install(FILES $<TARGET_OBJECTS:mkdd_kit_manifest> DESTINATION kit/lib RENAME mkdd_manifest.o COMPONENT mkdd)
            install(FILES $<TARGET_OBJECTS:qilin_game_icon> DESTINATION kit/lib RENAME icon.o COMPONENT mkdd)
        endif()
        install(TARGETS qilin qilin_disc_tool qilin-dsp RUNTIME DESTINATION kit COMPONENT mkdd)
        install(FILES "${kit_archive}" DESTINATION kit/lib COMPONENT mkdd)
        install(FILES "${CMAKE_BINARY_DIR}/kit/build-flags.txt" DESTINATION kit COMPONENT mkdd)
    endif()
    install(FILES data/GM4E01/plan.tsv DESTINATION kit COMPONENT mkdd)
    # Each build's plan, for qilin lift --plans kit/plans (GM4P01's derived and unchecked: builds.hpp).
    install(FILES data/GM4E01/plan.tsv DESTINATION kit/plans/GM4E01 COMPONENT mkdd)
    install(FILES data/GM4P01/plan.tsv DESTINATION kit/plans/GM4P01 COMPONENT mkdd)
    # The launcher keeps a compiled file while its text and everything in kit/include are the same. So
    # only what lifted code includes is there (kit-headers.txt), or a change to any of the runtime's other
    # headers would compile the whole game again on every player's computer; and what qilin-dsp's output
    # includes has a folder of its own, kit/sound (its hash is in that output: see qilin-dsp).
    include(${CMAKE_SOURCE_DIR}/tools/player-kit/kit-headers.cmake)
    qilin_install_kit_headers(mkdd)
endif()

# Compile/link the complete runtime without distributing or requiring game data.
if(QILIN_HOST AND NOT QILIN_GAME_DOL AND NOT QILIN_PLAYER_KIT)
    add_executable(mkdd_runtime_check ${mkdd_runtime_sources} tools/player-kit/link_check.cpp)
    mkdd_manifest(mkdd_runtime_check)
    target_sources(mkdd_runtime_check PRIVATE mkdd/src/dsp_no_ucode.cpp)
    target_include_directories(mkdd_runtime_check PRIVATE mkdd/src)
    target_link_libraries(mkdd_runtime_check PRIVATE qilin_rt qilin_dol qilin_disc qilin_host qilin_imgui SDL3::SDL3-static qilin_warnings)
    target_compile_definitions(mkdd_runtime_check PRIVATE MKDD_VERSION="${PROJECT_VERSION}")
    # Until the host's input layer and the audio layer's ARAM are merged: pad.cpp and ar.cpp bring stand-ins.
    if(WIN32)
        target_link_libraries(mkdd_runtime_check PRIVATE winmm ws2_32)
    endif()
    if(NOT MSVC)
        set_source_files_properties(mkdd/src/renderer.cpp mkdd/src/menu.cpp PROPERTIES COMPILE_OPTIONS -Wno-missing-field-initializers)
    endif()
endif()

# The settings menu, its hint, the readout and the touch controls drawn in memory (no window, no graphics device),
# in every language and on many screens: nothing cut off or out of a finger's reach. With a folder: as pictures.
# (With the player kit too: its build of the same sources left this test out without a word.)
if(QILIN_HOST AND NOT ANDROID AND NOT QILIN_IOS)
    if(NOT MSVC)
        set_source_files_properties(mkdd/src/renderer.cpp mkdd/src/menu.cpp PROPERTIES COMPILE_OPTIONS -Wno-missing-field-initializers)
    endif()
    set(menu_view_sources ${mkdd_runtime_sources})
    list(REMOVE_ITEM menu_view_sources mkdd/src/main.cpp)
    add_executable(mkdd_menu_view ${menu_view_sources} mkdd/src/dsp_no_ucode.cpp tools/player-kit/link_check.cpp mkdd/tests/menu_view.cpp)
    target_include_directories(mkdd_menu_view PRIVATE mkdd/src)
    target_link_libraries(mkdd_menu_view PRIVATE qilin_rt qilin_dol qilin_disc qilin_host qilin_imgui SDL3::SDL3-static qilin_warnings)
    target_compile_definitions(mkdd_menu_view PRIVATE MKDD_VERSION="${PROJECT_VERSION}")
    if(WIN32)
        target_link_libraries(mkdd_menu_view PRIVATE winmm ws2_32)
    endif()
    qilin_tool(mkdd_menu_view)
    add_test(NAME mkdd_menu_view COMMAND mkdd_menu_view)
    set_tests_properties(mkdd_menu_view PROPERTIES TIMEOUT 120)
endif()

# The audio DMA registers and timer, without game microcode or a host device.
add_executable(mkdd_audio_dma_test mkdd/tests/audio_dma_test.cpp mkdd/src/dsp.cpp mkdd/src/dsp_compare.cpp mkdd/src/dsp_core.cpp mkdd/src/dsp_fast.cpp mkdd/src/dsp_trace.cpp mkdd/src/dsp_no_ucode.cpp)
target_include_directories(mkdd_audio_dma_test PRIVATE mkdd/src)
target_link_libraries(mkdd_audio_dma_test PRIVATE qilin_rt qilin_warnings)
qilin_tool(mkdd_audio_dma_test)
add_test(NAME mkdd_audio_dma_test COMMAND mkdd_audio_dma_test)

# The DSP's boot and control (dsp.cpp) with two small microcodes of the test's own, with and without
# the DSP's thread; and what must stop with a message, each by the text it has to have.
add_executable(mkdd_dsp_control_test mkdd/tests/dsp_control_test.cpp mkdd/src/dsp.cpp mkdd/src/dsp_compare.cpp mkdd/src/dsp_core.cpp mkdd/src/dsp_fast.cpp mkdd/src/dsp_trace.cpp)
target_include_directories(mkdd_dsp_control_test PRIVATE mkdd/src)
target_link_libraries(mkdd_dsp_control_test PRIVATE qilin_rt qilin_warnings)
qilin_tool(mkdd_dsp_control_test)
add_test(NAME mkdd_dsp_control_test COMMAND mkdd_dsp_control_test)
add_test(NAME mkdd_dsp_control_test_thread COMMAND mkdd_dsp_control_test)
set_tests_properties(mkdd_dsp_control_test_thread PROPERTIES ENVIRONMENT "MKDD_DSP_THREAD=1")
foreach(stop name:12345678 parameter:80F3D002 place:00000123 data:00000456 "program:62 bytes at 00100000" rom:8123)
    string(REPLACE ":" ";" stop "${stop}")
    list(GET stop 0 what)
    list(GET stop 1 text)
    add_test(NAME mkdd_dsp_control_test_${what} COMMAND mkdd_dsp_control_test ${what})
    set_tests_properties(mkdd_dsp_control_test_${what} PROPERTIES PASS_REGULAR_EXPRESSION "${text}")
endforeach()

# The DSP core and the microcode lifter: a program written for the test, lifted at build time.
add_custom_command(
    OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/dsp_test/dsp_synth.cpp
    COMMAND qilin-dsp lift --words ${CMAKE_CURRENT_SOURCE_DIR}/mkdd/tests/dsp_synth.txt --roots 00e8,00ea
            -o ${CMAKE_CURRENT_BINARY_DIR}/dsp_test/dsp_synth.cpp
    DEPENDS qilin-dsp ${CMAKE_CURRENT_SOURCE_DIR}/mkdd/tests/dsp_synth.txt
    COMMENT "Lifting the DSP test program")
add_executable(mkdd_dsp_test mkdd/tests/dsp_test.cpp mkdd/tests/dsp_fast_plain.cpp mkdd/src/dsp_compare.cpp mkdd/src/dsp_core.cpp mkdd/src/dsp_fast.cpp ${CMAKE_CURRENT_BINARY_DIR}/dsp_test/dsp_synth.cpp)
target_include_directories(mkdd_dsp_test PRIVATE mkdd/src)
target_link_libraries(mkdd_dsp_test PRIVATE qilin_warnings)
set_source_files_properties(${CMAKE_CURRENT_BINARY_DIR}/dsp_test/dsp_synth.cpp PROPERTIES COMPILE_OPTIONS "$<IF:$<CXX_COMPILER_ID:MSVC>,/w,-w>")
qilin_tool(mkdd_dsp_test)
add_test(NAME mkdd_dsp_test COMMAND mkdd_dsp_test)

add_executable(mkdd_save_history_test mkdd/tests/save_history_test.cpp mkdd/src/save_history.cpp)
target_include_directories(mkdd_save_history_test PRIVATE mkdd/src)
target_link_libraries(mkdd_save_history_test PRIVATE qilin_rt qilin_warnings)
qilin_tool(mkdd_save_history_test)
add_test(NAME mkdd_save_history_test COMMAND mkdd_save_history_test)

# The devices' replacements over synthetic guest memory, without the game.
add_executable(mkdd_card_test mkdd/tests/card_test.cpp mkdd/src/card.cpp mkdd/src/later.cpp mkdd/src/save_history.cpp)
target_include_directories(mkdd_card_test PRIVATE mkdd/src host/include)
target_link_libraries(mkdd_card_test PRIVATE qilin_dol qilin_rt qilin_warnings)
qilin_tool(mkdd_card_test)
add_test(NAME mkdd_card_test COMMAND mkdd_card_test)
if(WIN32)
    add_test(NAME mkdd_card_deep_test COMMAND mkdd_card_test --deep)  # a data folder past Windows' usual length limit
endif()

add_executable(mkdd_pad_test mkdd/tests/pad_test.cpp mkdd/src/android_touch.cpp mkdd/src/driving.cpp mkdd/src/lap_book.cpp mkdd/src/pad.cpp mkdd/src/later.cpp mkdd/src/latency.cpp)
target_include_directories(mkdd_pad_test PRIVATE mkdd/src host/include)
target_link_libraries(mkdd_pad_test PRIVATE qilin_dol qilin_rt qilin_warnings)
qilin_tool(mkdd_pad_test)
add_test(NAME mkdd_pad_test COMMAND mkdd_pad_test)

add_executable(mkdd_early_show_test mkdd/tests/early_show_test.cpp)
target_include_directories(mkdd_early_show_test PRIVATE mkdd/src)
target_link_libraries(mkdd_early_show_test PRIVATE qilin_warnings)
qilin_tool(mkdd_early_show_test)
add_test(NAME mkdd_early_show_test COMMAND mkdd_early_show_test)
set_tests_properties(mkdd_early_show_test PROPERTIES TIMEOUT 10)

add_executable(mkdd_latency_test mkdd/tests/latency_test.cpp mkdd/src/latency.cpp)
target_include_directories(mkdd_latency_test PRIVATE mkdd/src)
target_link_libraries(mkdd_latency_test PRIVATE qilin_rt qilin_warnings)
qilin_tool(mkdd_latency_test)
add_test(NAME mkdd_latency_test COMMAND mkdd_latency_test)
set_tests_properties(mkdd_latency_test PROPERTIES TIMEOUT 60 ENVIRONMENT "MKDD_LATENCY=0;MKDD_LATENCY_AHEAD=2")

# (With an ARAM block of its own: the real one is the audio layer's.)
add_executable(mkdd_ar_test mkdd/tests/ar_test.cpp mkdd/src/ar.cpp mkdd/src/exi.cpp mkdd/src/later.cpp)
target_include_directories(mkdd_ar_test PRIVATE mkdd/src)
target_compile_definitions(mkdd_ar_test PRIVATE MKDD_DEVICES_STANDALONE)
target_link_libraries(mkdd_ar_test PRIVATE qilin_dol qilin_rt qilin_warnings)
qilin_tool(mkdd_ar_test)
add_test(NAME mkdd_ar_test COMMAND mkdd_ar_test)

# The devices' delayed work (later.cpp): when and in what order it runs, on the harness's clock.
add_executable(mkdd_later_test mkdd/tests/later_test.cpp mkdd/src/later.cpp)
target_include_directories(mkdd_later_test PRIVATE mkdd/src)
target_link_libraries(mkdd_later_test PRIVATE qilin_rt qilin_warnings)
qilin_tool(mkdd_later_test)
add_test(NAME mkdd_later_test COMMAND mkdd_later_test)

# The video interface's frame-buffer bookkeeping (vi.cpp), with the rest of the runtime stood in for.
add_executable(mkdd_vi_test mkdd/tests/vi_test.cpp mkdd/src/vi.cpp)
target_include_directories(mkdd_vi_test PRIVATE mkdd/src)
target_link_libraries(mkdd_vi_test PRIVATE qilin_dol qilin_rt qilin_warnings)
qilin_tool(mkdd_vi_test)
add_test(NAME mkdd_vi_test COMMAND mkdd_vi_test)
add_test(NAME mkdd_vi_pal_boot_test COMMAND mkdd_vi_test --pal-boot)
add_test(NAME mkdd_vi_uncached_configure_test COMMAND mkdd_vi_test --uncached-configure)
set_tests_properties(mkdd_vi_pal_boot_test mkdd_vi_uncached_configure_test PROPERTIES TIMEOUT 60)

# LAN play: the wire between copies of the game over the loopback interface (lan.cpp), and the
# Broadband Adapter's driver calls over it (eth.cpp).
add_executable(mkdd_lan_test mkdd/tests/lan_test.cpp mkdd/src/lan.cpp mkdd/src/eth.cpp mkdd/src/later.cpp mkdd/src/priority.cpp)
target_include_directories(mkdd_lan_test PRIVATE mkdd/src)
target_link_libraries(mkdd_lan_test PRIVATE qilin_dol qilin_rt qilin_warnings)
if(WIN32)
    target_link_libraries(mkdd_lan_test PRIVATE ws2_32)
    target_link_libraries(mkdd_settings_test PRIVATE ws2_32)
    target_link_libraries(mkdd_input_test PRIVATE ws2_32)
endif()
qilin_tool(mkdd_lan_test)
add_test(NAME mkdd_lan_test COMMAND mkdd_lan_test)
set_tests_properties(mkdd_lan_test PROPERTIES TIMEOUT 60 SKIP_RETURN_CODE 77)

# The DVD replacements over a small synthetic disc image.
add_executable(mkdd_dvd_test mkdd/tests/dvd_test.cpp mkdd/src/dvd.cpp mkdd/src/later.cpp)
target_include_directories(mkdd_dvd_test PRIVATE mkdd/src)
target_link_libraries(mkdd_dvd_test PRIVATE qilin_dol qilin_rt qilin_disc qilin_warnings)
qilin_tool(mkdd_dvd_test)
add_test(NAME mkdd_dvd_test COMMAND mkdd_dvd_test)

add_executable(qilin_analog_test host/tests/analog_test.cpp)
target_include_directories(qilin_analog_test PRIVATE host/include)
target_link_libraries(qilin_analog_test PRIVATE qilin_warnings)
qilin_tool(qilin_analog_test)
add_test(NAME qilin_analog_test COMMAND qilin_analog_test)
add_executable(qilin_wheel_test host/tests/wheel_test.cpp)
target_include_directories(qilin_wheel_test PRIVATE host/include)
target_link_libraries(qilin_wheel_test PRIVATE qilin_warnings)
if(QILIN_HOST AND SDL_VIRTUAL_JOYSTICK)
    target_compile_definitions(qilin_wheel_test PRIVATE QILIN_TEST_SDL)
    target_link_libraries(qilin_wheel_test PRIVATE SDL3::SDL3-static)
endif()
qilin_tool(qilin_wheel_test)
add_test(NAME qilin_wheel_test COMMAND qilin_wheel_test)
# Back + Start: neither reaches the game on the way to the menu.
add_executable(qilin_menu_shortcut_test host/tests/menu_shortcut_test.cpp)
target_include_directories(qilin_menu_shortcut_test PRIVATE host/include)
target_link_libraries(qilin_menu_shortcut_test PRIVATE qilin_warnings)
qilin_tool(qilin_menu_shortcut_test)
add_test(NAME qilin_menu_shortcut_test COMMAND qilin_menu_shortcut_test)
# A download tried again, its SHA-256 checked, and a clear stop after the last try (local files only).
add_executable(qilin_audio_transition_test host/tests/audio_transition_test.cpp)
target_include_directories(qilin_audio_transition_test PRIVATE host/include)
target_link_libraries(qilin_audio_transition_test PRIVATE qilin_warnings)
qilin_tool(qilin_audio_transition_test)
add_test(NAME qilin_audio_transition_test COMMAND qilin_audio_transition_test)
add_executable(qilin_audio_band_limit_test host/tests/audio_band_limit_test.cpp)
target_include_directories(qilin_audio_band_limit_test PRIVATE host/include)
target_link_libraries(qilin_audio_band_limit_test PRIVATE qilin_warnings)
qilin_tool(qilin_audio_band_limit_test)
add_test(NAME qilin_audio_band_limit_test COMMAND qilin_audio_band_limit_test)
if(QILIN_HOST)
    add_executable(qilin_audio_callback_test host/tests/audio_callback_test.cpp)
    target_link_libraries(qilin_audio_callback_test PRIVATE qilin_host SDL3::SDL3-static qilin_warnings)
    qilin_tool(qilin_audio_callback_test)
    add_test(NAME qilin_audio_callback_test COMMAND qilin_audio_callback_test)
    set_tests_properties(qilin_audio_callback_test PROPERTIES ENVIRONMENT "SDL_AUDIODRIVER=dummy;SDL_AUDIO_DEVICE_SAMPLE_FRAMES=128" TIMEOUT 120)
    # The sound on a device of 16 kHz: audio.cpp built once more, told so by the test (never heard).
    add_executable(qilin_low_rate_device_test host/tests/low_rate_device_test.cpp host/src/audio.cpp)
    target_compile_definitions(qilin_low_rate_device_test PRIVATE SDL_GetAudioDeviceFormat=low_rate_device_format)
    target_include_directories(qilin_low_rate_device_test PRIVATE runtime/include)
    target_link_libraries(qilin_low_rate_device_test PRIVATE qilin_host SDL3::SDL3-static qilin_warnings)
    qilin_tool(qilin_low_rate_device_test)
    add_test(NAME qilin_low_rate_device_test COMMAND qilin_low_rate_device_test)
    set_tests_properties(qilin_low_rate_device_test PROPERTIES TIMEOUT 60)
    add_test(NAME qilin_audio_stats_test COMMAND qilin_audio_callback_test --stats-only)
    set_tests_properties(qilin_audio_stats_test PROPERTIES ENVIRONMENT "SDL_AUDIO_DRIVER=dummy;SDL_AUDIO_DEVICE_SAMPLE_FRAMES=128" TIMEOUT 60)
endif()

if(Python3_FOUND)
    if(NOT CMAKE_CROSSCOMPILING)
        add_test(NAME qilin_cli_output_test COMMAND Python3::Interpreter ${CMAKE_CURRENT_SOURCE_DIR}/tools/tests/qilin_cli_test.py $<TARGET_FILE:qilin>)
        set_tests_properties(qilin_cli_output_test PROPERTIES TIMEOUT 60)
    endif()
    add_test(NAME mkdd_menu_text_test COMMAND Python3::Interpreter -B ${CMAKE_CURRENT_SOURCE_DIR}/tools/tests/menu_text_test.py)
    add_test(NAME mkdd_timing_check_test COMMAND Python3::Interpreter ${CMAKE_CURRENT_SOURCE_DIR}/tools/tests/timing_check_test.py)
    add_test(NAME mkdd_publish_pair_test COMMAND Python3::Interpreter -B ${CMAKE_CURRENT_SOURCE_DIR}/tools/tests/publish_pair_test.py)
    foreach(name IN ITEMS hot_functions lift_report lifted_headers compare_speed trim_zig zig_libraries keep_used_toolchain)
        add_test(NAME qilin_${name}_test COMMAND Python3::Interpreter -B ${CMAKE_CURRENT_SOURCE_DIR}/tools/tests/${name}_test.py)
        set_tests_properties(qilin_${name}_test PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
    endforeach()
    add_test(NAME mkdd_pipeline_seed_test COMMAND Python3::Interpreter ${CMAKE_CURRENT_SOURCE_DIR}/tools/tests/pipeline_seed_test.py)
    add_test(NAME mkdd_picture_check_test COMMAND Python3::Interpreter ${CMAKE_CURRENT_SOURCE_DIR}/tools/tests/picture_check_test.py)
    add_test(NAME qilin_decoder_check_test COMMAND Python3::Interpreter -B ${CMAKE_CURRENT_SOURCE_DIR}/tools/tests/decoder_check_test.py)
    add_test(NAME mkdd_derive_build_test COMMAND Python3::Interpreter -B ${CMAKE_CURRENT_SOURCE_DIR}/tools/tests/derive_build_test.py)
    add_test(NAME mkdd_port_symbols_test COMMAND Python3::Interpreter -B ${CMAKE_CURRENT_SOURCE_DIR}/tools/tests/port_symbols_test.py)
    add_test(NAME mkdd_dspdis_test COMMAND Python3::Interpreter -B ${CMAKE_CURRENT_SOURCE_DIR}/tools/tests/dspdis_test.py)
    add_test(NAME mkdd_make_plan_test COMMAND Python3::Interpreter -B ${CMAKE_CURRENT_SOURCE_DIR}/tools/tests/make_plan_test.py)
    add_test(NAME mkdd_enhance_scan_test COMMAND Python3::Interpreter -B ${CMAKE_CURRENT_SOURCE_DIR}/tools/tests/enhance_scan_test.py)
    add_test(NAME qilin_windows_compile_check_test COMMAND Python3::Interpreter -B
             ${CMAKE_CURRENT_SOURCE_DIR}/tools/tests/windows_compile_test.py)
    set_tests_properties(qilin_decoder_check_test mkdd_derive_build_test mkdd_port_symbols_test mkdd_dspdis_test
                         mkdd_make_plan_test mkdd_enhance_scan_test qilin_windows_compile_check_test PROPERTIES TIMEOUT 600)
    add_test(NAME mkdd_profile_report_test COMMAND Python3::Interpreter ${CMAKE_CURRENT_SOURCE_DIR}/tools/tests/profile_report_test.py)
    add_test(NAME mkdd_mtxtag_check_test COMMAND Python3::Interpreter ${CMAKE_CURRENT_SOURCE_DIR}/tools/tests/mtxtag_check_test.py)
    add_test(NAME mkdd_dff_cut_test COMMAND Python3::Interpreter ${CMAKE_CURRENT_SOURCE_DIR}/tools/tests/dff_cut_test.py)
    add_test(NAME mkdd_gcdol_test COMMAND Python3::Interpreter ${CMAKE_CURRENT_SOURCE_DIR}/tools/tests/gcdol_test.py)
    add_test(NAME mkdd_boot_path_test COMMAND Python3::Interpreter ${CMAKE_CURRENT_SOURCE_DIR}/tools/tests/boot_path_test.py)
    add_test(NAME mkdd_dsp_waves_test COMMAND Python3::Interpreter ${CMAKE_CURRENT_SOURCE_DIR}/tools/tests/dsp_waves_test.py)
    add_test(NAME mkdd_hardware_access_test COMMAND Python3::Interpreter ${CMAKE_CURRENT_SOURCE_DIR}/tools/tests/hardware_access_test.py)
    add_test(NAME mkdd_shader_build_test COMMAND Python3::Interpreter ${CMAKE_CURRENT_SOURCE_DIR}/tools/tests/shader_build_test.py)
    # (The tool tests start Python several times each: minutes on a heavily loaded Windows machine.)
    set_tests_properties(mkdd_timing_check_test mkdd_pipeline_seed_test mkdd_picture_check_test
                         mkdd_profile_report_test mkdd_mtxtag_check_test mkdd_dff_cut_test
                         mkdd_gcdol_test mkdd_boot_path_test mkdd_dsp_waves_test mkdd_hardware_access_test
                         mkdd_shader_build_test PROPERTIES TIMEOUT 600)
    # Every place the runtime names is in each build's description (builds.cpp, builds_gm4p01.inc).
    add_test(NAME mkdd_build_places_test COMMAND Python3::Interpreter ${CMAKE_CURRENT_SOURCE_DIR}/tools/tests/build_places_test.py)
    # kit/game.txt's old_files spares what the launcher keeps (work/built-with.txt: else a rebuild at every start).
    add_test(NAME mkdd_game_txt_test COMMAND Python3::Interpreter ${CMAKE_CURRENT_SOURCE_DIR}/tools/tests/game_txt_test.py)
    find_package(Java QUIET COMPONENTS Runtime Development)
    if(Java_FOUND)
        add_test(NAME mkdd_android_touch_layout_test COMMAND Python3::Interpreter ${CMAKE_CURRENT_SOURCE_DIR}/tools/tests/android_touch_test.py
                 --java ${Java_JAVA_EXECUTABLE} --javac ${Java_JAVAC_EXECUTABLE})
    endif()
endif()
if(Python3_FOUND AND UNIX)
    add_test(NAME mkdd_launcher_test COMMAND Python3::Interpreter ${CMAKE_CURRENT_SOURCE_DIR}/tools/tests/launcher_test.py)
endif()
find_program(QILIN_POWERSHELL NAMES pwsh powershell)
if(WIN32)
    install(FILES "Play Mario Kart Arcade GP.bat" DESTINATION kit/arcade COMPONENT mkdd_arcade EXCLUDE_FROM_ALL)
    install(FILES tools/play-arcade.ps1 DESTINATION kit/arcade/tools COMPONENT mkdd_arcade EXCLUDE_FROM_ALL)
endif()
if(QILIN_POWERSHELL)
    add_test(NAME mkdd_powershell_syntax_test COMMAND ${QILIN_POWERSHELL} -NoProfile -ExecutionPolicy Bypass
             -File ${CMAKE_CURRENT_SOURCE_DIR}/tools/tests/powershell_syntax_test.ps1)
    if(WIN32)
        add_test(NAME mkdd_arcade_launcher_test COMMAND ${QILIN_POWERSHELL} -NoProfile -ExecutionPolicy Bypass
                 -File ${CMAKE_CURRENT_SOURCE_DIR}/tools/tests/arcade_launcher_test.ps1)
        add_test(NAME mkdd_windows_disc_paths_test COMMAND ${QILIN_POWERSHELL} -NoProfile -ExecutionPolicy Bypass
                 -File ${CMAKE_CURRENT_SOURCE_DIR}/tools/tests/build_mkdd_disc_test.ps1)
        add_test(NAME mkdd_arcade_install_test COMMAND ${QILIN_POWERSHELL} -NoProfile -ExecutionPolicy Bypass
                 -File ${CMAKE_CURRENT_SOURCE_DIR}/tools/tests/arcade_install_test.ps1
                 -CMake "${CMAKE_COMMAND}" -BuildDirectory "${CMAKE_BINARY_DIR}")
        set_tests_properties(mkdd_arcade_launcher_test mkdd_windows_disc_paths_test mkdd_arcade_install_test PROPERTIES TIMEOUT 600)
    endif()
endif()
# The shell scripts (the build script, the packaging and checks) parsed by sh and bash: bash once
# failed to parse a quote inside ${...} that sh took (Simpsons Road Rage's build script).
if(Python3_Interpreter_FOUND)
    if(TARGET mkdd_runtime_check)
        add_test(NAME mkdd_game_cli_test COMMAND Python3::Interpreter ${CMAKE_CURRENT_SOURCE_DIR}/tools/tests/game_cli_test.py
                 $<TARGET_FILE:mkdd_runtime_check>)
        set_tests_properties(mkdd_game_cli_test PROPERTIES TIMEOUT 60)
    endif()
    # The pinned files' downloads, against a server of the test's own: refused, wrong, gone.
    add_test(NAME qilin_fetch_file_test COMMAND Python3::Interpreter ${CMAKE_CURRENT_SOURCE_DIR}/tools/tests/fetch_file_test.py --cmake ${CMAKE_COMMAND})
    set_tests_properties(qilin_fetch_file_test PROPERTIES TIMEOUT 300)
    add_test(NAME mkdd_shell_syntax_test COMMAND Python3::Interpreter ${CMAKE_CURRENT_SOURCE_DIR}/tools/tests/shell_syntax_test.py)
    set_tests_properties(mkdd_shell_syntax_test PROPERTIES SKIP_RETURN_CODE 77)
    add_test(NAME mkdd_source_launcher_test COMMAND Python3::Interpreter ${CMAKE_CURRENT_SOURCE_DIR}/tools/tests/source_launcher_test.py)
    set_tests_properties(mkdd_source_launcher_test PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 600)
endif()



# Checked cache persistence is part of the host archive shipped in player kits.
if(TARGET qilin_host)
    target_sources(qilin_host PRIVATE host/src/cache_file.cpp)
endif()

# Bounded DOL loading, including an allocation-limited oversized-file regression.
# Not under the sanitizers: the test replaces the global operator new, which their runtimes
# define too (Clang's, linked whole, clash with it at the link).
if(NOT QILIN_SANITIZE)
    add_executable(qilin_dol_load_test recomp/tests/dol_load_test.cpp)
    target_link_libraries(qilin_dol_load_test PRIVATE qilin_dol qilin_warnings)
    if(COMMAND qilin_tool)
        qilin_tool(qilin_dol_load_test)
    endif()
    add_test(NAME qilin_dol_load_test COMMAND qilin_dol_load_test "${CMAKE_CURRENT_BINARY_DIR}/dol-load-check-$<CONFIG>")
endif()

# No test reads or writes the player's own data folder: each has one of its own. (The renderer's tests saved their
# pipelines over the player's, and the menu's read the player's memory card.) The folders' own tests choose theirs.
get_property(qilin_all_tests DIRECTORY PROPERTY TESTS)
foreach(test IN LISTS qilin_all_tests)
    if(NOT test MATCHES "_paths_")
        set_property(TEST ${test} APPEND PROPERTY ENVIRONMENT "MKDD_SAVE_DIR=${CMAKE_BINARY_DIR}/test-data/${test}")
    endif()
endforeach()

# (Last: when every program is there.)
include(cmake/compile_once.cmake)
qilin_compile_once()
