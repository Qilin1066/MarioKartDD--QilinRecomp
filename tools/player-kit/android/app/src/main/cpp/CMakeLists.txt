cmake_minimum_required(VERSION 3.25)
project(DoubleDashPlayer LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)
add_compile_definitions(QILIN_LIFTED_TEXT)  # (cpu.hpp without the headers only the runtime needs)
if(NOT ANDROID OR NOT ANDROID_ABI STREQUAL "arm64-v8a")
    message(FATAL_ERROR "this APK supports Android arm64-v8a only")
endif()
get_filename_component(kit "${CMAKE_CURRENT_LIST_DIR}/../../../.." ABSOLUTE)
file(GLOB generated CONFIGURE_DEPENDS "${kit}/generated/*.cpp")
if(NOT generated)
    message(FATAL_ERROR "no player-generated sources: run build-apk.py with your own disc first")
endif()
# As the phone's own build compiles them (DeviceBuild.java, DeviceRecipe.compilerFlags).
add_compile_options(-g0 -fno-vectorize -fno-slp-vectorize -fomit-frame-pointer -fvisibility=hidden)
add_library(main SHARED ${generated})
target_include_directories(main PRIVATE "${kit}/include")
target_compile_options(main PRIVATE -O2 -w -ffp-contract=off)
# What each of the game's files begins with, read once: every function's declaration, or in a lift whose files
# declare what they call themselves the runtime's header.
file(STRINGS "${kit}/generated/lifted_000.cpp" begins REGEX "^#include \"" LIMIT_COUNT 1)
if(begins MATCHES "functions\\.hpp" AND EXISTS "${kit}/generated/functions.hpp")
    target_precompile_headers(main PRIVATE "${kit}/generated/functions.hpp")
elseif(begins MATCHES "qilin/rt/cpu\\.hpp")
    target_precompile_headers(main PRIVATE "${kit}/include/qilin/rt/cpu.hpp")
endif()
target_link_libraries(main PRIVATE -Wl,--whole-archive "${kit}/lib/libmkdd_android_kit.a" -Wl,--no-whole-archive
                      android log OpenSLES dl m)
# -Bsymbolic: direct calls and reads within the library, as DeviceBuild.java links it on the phone.
# exports.map: only what Java and SDL ask for by name, as there; its relocations packed too.
target_link_options(main PRIVATE "-Wl,--version-script=${CMAKE_CURRENT_LIST_DIR}/exports.map" -Wl,--undefined-version -Wl,--pack-dyn-relocs=relr -Wl,-Bsymbolic -Wl,--no-undefined -Wl,-z,max-page-size=16384)
