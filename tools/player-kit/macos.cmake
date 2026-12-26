# The macOS download's CMake side (tools/player-kit/package-macos.sh lays out
# the app), as Toy Commander's and Punch-Out's: included from CMakeLists.txt on Apple
# systems.

# (The launcher's macOS part, apple_tools.cpp, is added by
# tools/player-kit/launcher/launcher.cmake.)

# The macOS player kit (called from CMakeLists.txt's player kit section, which
# sets kit_libraries, kit_archive and lifted_text): everything but the lifted
# code in one universal archive (arm64 and x86_64), the tools the steps run
# (qilin-disc, qilin, qilin-dsp), the runtime's headers and build-flags.txt, which the launcher compiles and
# links the player's lifted code with, using Apple's clang from the Command
# Line Tools (/usr/bin/clang++, game.txt's compiler).
function(qilin_player_kit_macos)
    if(NOT "arm64" IN_LIST CMAKE_OSX_ARCHITECTURES OR NOT "x86_64" IN_LIST CMAKE_OSX_ARCHITECTURES)
        message(FATAL_ERROR "the macOS player kit is universal: configure it with -DCMAKE_OSX_ARCHITECTURES=\"arm64;x86_64\"")
    endif()
    # Apple's libtool merges archives, universal ones too (Apple's ar has no MRI scripts).
    find_program(QILIN_APPLE_LIBTOOL NAMES libtool PATHS /usr/bin NO_DEFAULT_PATH REQUIRED)
    set(inputs)
    foreach(library IN LISTS kit_libraries)
        list(APPEND inputs "$<TARGET_FILE:${library}>")
    endforeach()
    set(merge_script "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/merge-apple.cmake")
    add_custom_command(OUTPUT "${kit_archive}"
        COMMAND "${CMAKE_COMMAND}" "-DLIBTOOL=${QILIN_APPLE_LIBTOOL}" "-DOUT=${kit_archive}"
                "-DINPUTS=${inputs}" -P "${merge_script}"
        DEPENDS ${kit_libraries} "${merge_script}"
        COMMENT "Merging the player kit's libraries" VERBATIM)
    add_custom_target(mkdd_kit ALL DEPENDS "${kit_archive}")
    # What SDL3 links on macOS (its CMakeLists.txt, sdl_link_dependency), and
    # iconv (SDL_iconv). The rest is the C++ library, which clang++ adds.
    set(kit_system_libraries
        -Wl,-framework,Cocoa -Wl,-framework,IOKit -Wl,-framework,ForceFeedback -Wl,-framework,Carbon
        -Wl,-framework,CoreAudio -Wl,-framework,AudioToolbox -Wl,-framework,AVFoundation -Wl,-framework,CoreMedia
        -Wl,-framework,CoreVideo -Wl,-framework,CoreBluetooth -Wl,-framework,CoreGraphics -Wl,-framework,Foundation
        -Wl,-framework,GameController -Wl,-framework,Metal -Wl,-framework,QuartzCore
        -Wl,-weak_framework,UniformTypeIdentifiers -Wl,-weak_framework,CoreHaptics -liconv)
    string(JOIN " " kit_system_text ${kit_system_libraries})
    # Read by the launcher (tools/player-kit/launcher/build.cpp): `name = value`
    # lines, $kit the kit's folder; `<name>.<arch>` follows `<name>` for the
    # Mac's own processor. The game is compiled for the player's Mac only: its
    # processor's architecture and its CPU (Apple clang's -mcpu=native on
    # Apple silicon, -march=native on Intel), and for the macOS it runs
    # (clang's default, the SDK's). The main thread's stack is the system's
    # (8 MB), as the mkdd target's.
    # -fvisibility=hidden: the runtime's variables (the poll flag every loop reads) are addressed directly, not
    # through the table a dynamic library could change.
    file(WRITE "${CMAKE_BINARY_DIR}/kit/build-flags.txt"
        "# Written by CMake for the player kit (QILIN_PLAYER_KIT), macOS: universal.\n"
        "cxxflags = -O2 -DNDEBUG -std=c++23 -w ${lifted_text} -fvisibility=hidden -I$kit/include -I$kit/sound\n"
        "native.arm64 = -arch arm64 -mcpu=native\n"
        "native.x86_64 = -arch x86_64 -march=native -fomit-frame-pointer\n"
        "ldflags = -O2\n"
        "ldflags.arm64 = -arch arm64\n"
        "ldflags.x86_64 = -arch x86_64\n"
        "libs = $kit/lib/libmkdd_kit.a ${kit_system_text}\n")
    # The kit's archive linked with stand-ins for the lifted code (the game's,
    # and the DSP microcode's empty table), for both processors
    # (CMAKE_OSX_ARCHITECTURES): it's complete.
    add_executable(mkdd_kit_link_check ${CMAKE_SOURCE_DIR}/tools/player-kit/link_check.cpp ${CMAKE_SOURCE_DIR}/mkdd/src/dsp_no_ucode.cpp)
    target_include_directories(mkdd_kit_link_check PRIVATE ${CMAKE_SOURCE_DIR}/runtime/include ${CMAKE_SOURCE_DIR}/mkdd/src)
    target_link_libraries(mkdd_kit_link_check PRIVATE "${kit_archive}" ${kit_system_libraries})
    add_dependencies(mkdd_kit_link_check mkdd_kit)
    install(TARGETS qilin qilin_disc_tool qilin-dsp RUNTIME DESTINATION kit COMPONENT mkdd)
    install(FILES "${kit_archive}" DESTINATION kit/lib COMPONENT mkdd)
    install(FILES "${CMAKE_BINARY_DIR}/kit/build-flags.txt" DESTINATION kit COMPONENT mkdd)
endfunction()
