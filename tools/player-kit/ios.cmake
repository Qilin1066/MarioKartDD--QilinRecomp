# The iOS kit's CMake side (iPadOS and iOS; tools/player-kit/package-ios-kit.sh
# lays the kit out), as Toy Commander's: included from CMakeLists.txt when
# CMAKE_SYSTEM_NAME is iOS, for a device (CMAKE_OSX_SYSROOT=iphoneos) or the
# Simulator (iphonesimulator), arm64 only.

# MoltenVK's static library for the SDK being built for, from its release
# (MoltenVK.xcframework's ios-arm64 or ios-arm64_x86_64-simulator folder):
# merged into the kit's archive, so the app needs no framework of its own.
set(QILIN_MOLTENVK_STATIC "" CACHE FILEPATH "MoltenVK's libMoltenVK.a for this SDK (its release's static MoltenVK.xcframework)")

# The iOS kit (called from CMakeLists.txt's player kit section, which sets
# kit_libraries and lifted_text): everything but the lifted code in one
# static archive, libmkdd_ios_kit.a (the game's runtime, the disc reader, the
# host layer with its iOS side, SDL3, Dear ImGui, volk, MoltenVK), and
# build-flags.txt, which the Mac launcher compiles the player's lifted code
# with (xcrun --sdk iphoneos clang++): the 64 files qilin lift writes and
# qilin-dsp's dsp_ucode.cpp, everything in work/gen. The app around them is
# the kit's Xcode project (tools/player-kit/ios).
function(qilin_player_kit_ios)
    if(NOT TARGET SDL3-static)
        message(FATAL_ERROR "the iOS kit needs SDL3 built statically (QILIN_HOST=ON)")
    endif()
    if(NOT CMAKE_OSX_ARCHITECTURES STREQUAL "arm64")
        message(FATAL_ERROR "the iOS kit is arm64 only: configure it with -DCMAKE_OSX_ARCHITECTURES=arm64")
    endif()
    if(NOT QILIN_MOLTENVK_STATIC OR NOT EXISTS "${QILIN_MOLTENVK_STATIC}")
        message(FATAL_ERROR "the iOS kit needs MoltenVK's static library: -DQILIN_MOLTENVK_STATIC=<MoltenVK.xcframework/.../libMoltenVK.a>")
    endif()
    # The device's SDK or the Simulator's: the lifted code's target.
    if(CMAKE_OSX_SYSROOT MATCHES "[Ss]imulator")
        set(target "arm64-apple-ios${CMAKE_OSX_DEPLOYMENT_TARGET}-simulator")
        set(sdk iphonesimulator)
    else()
        set(target "arm64-apple-ios${CMAKE_OSX_DEPLOYMENT_TARGET}")
        set(sdk iphoneos)
    endif()
    # Apple's libtool merges archives (Apple's ar has no MRI scripts), as for macOS.
    find_program(QILIN_APPLE_LIBTOOL NAMES libtool PATHS /usr/bin NO_DEFAULT_PATH REQUIRED)
    set(kit_dir "${CMAKE_BINARY_DIR}/ios-kit")
    set(ios_archive "${kit_dir}/lib/libmkdd_ios_kit.a")
    set(inputs)
    foreach(library IN LISTS kit_libraries)
        list(APPEND inputs "$<TARGET_FILE:${library}>")
    endforeach()
    list(APPEND inputs "${QILIN_MOLTENVK_STATIC}")
    set(merge_script "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/merge-apple.cmake")
    add_custom_command(OUTPUT "${ios_archive}"
        COMMAND "${CMAKE_COMMAND}" "-DLIBTOOL=${QILIN_APPLE_LIBTOOL}" "-DOUT=${ios_archive}"
                "-DINPUTS=${inputs}" -P "${merge_script}"
        DEPENDS ${kit_libraries} "${QILIN_MOLTENVK_STATIC}" "${merge_script}"
        COMMENT "Merging the iOS kit (${sdk})" VERBATIM)
    add_custom_target(mkdd_ios_kit ALL DEPENDS "${ios_archive}")
    # Read by the Mac launcher: `name = value` lines, $kit the ios-kit folder.
    # The player's lifted code (the game's and the DSP microcode's) is
    # compiled with these (xcrun --sdk <sdk> clang++) and archived into one
    # static library, which the Xcode project links with the kit's
    # (QILIN_LIFTED_LIB, QILIN_KIT_LIB). No native line: the code is built for
    # every arm64 iPad and iPhone the iOS version runs on.
    file(WRITE "${kit_dir}/build-flags.txt"
        "# Written by CMake for the iOS kit (QILIN_PLAYER_KIT, CMAKE_SYSTEM_NAME=iOS): ${sdk}, arm64.\n"
        "sdk = ${sdk}\n"
        "cxxflags = -target ${target} -O2 -DNDEBUG -std=c++23 -w ${lifted_text} -fvisibility=hidden -I$kit/include\n")
endfunction()
