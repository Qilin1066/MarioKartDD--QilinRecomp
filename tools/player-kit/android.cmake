# Android's runtime contains no lifted game code. Players link their own
# lifted sources with it using android/build-apk.py and the Android NDK.
function(qilin_player_kit_android)
    set(archive "${CMAKE_BINARY_DIR}/android-kit/lib/libmkdd_android_kit.a")
    set(merge_script "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/merge.cmake")
    set(mri "CREATE \"${archive}\"\n")
    foreach(library IN LISTS kit_libraries)
        string(APPEND mri "ADDLIB \"$<TARGET_FILE:${library}>\"\n")
    endforeach()
    string(APPEND mri "SAVE\nEND\n")
    file(GENERATE OUTPUT "${CMAKE_BINARY_DIR}/android-kit/merge.mri" CONTENT "${mri}")
    add_custom_command(OUTPUT "${archive}"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${CMAKE_BINARY_DIR}/android-kit/lib"
        COMMAND "${CMAKE_COMMAND}" "-DAR=${CMAKE_AR}" "-DMRI=${CMAKE_BINARY_DIR}/android-kit/merge.mri"
                "-DOUT=${archive}" -P "${merge_script}"
        DEPENDS ${kit_libraries} "${CMAKE_BINARY_DIR}/android-kit/merge.mri" "${merge_script}" VERBATIM)
    add_custom_target(mkdd_android_kit DEPENDS "${archive}")
    # Whole-archive keeps SDL's JNI entry points as well as SDL_main. The
    # Java activity loads this single library, not a separate SDL library.
    add_library(mkdd_android_link_check SHARED tools/player-kit/link_check.cpp mkdd/src/dsp_no_ucode.cpp)
    target_include_directories(mkdd_android_link_check PRIVATE runtime/include mkdd/src)
    target_link_libraries(mkdd_android_link_check PRIVATE "-Wl,--whole-archive" "${archive}" "-Wl,--no-whole-archive"
                          SDL3::SDL3-static)
    target_link_options(mkdd_android_link_check PRIVATE -Wl,-Bsymbolic -Wl,--no-undefined -Wl,-z,max-page-size=16384)
    add_dependencies(mkdd_android_link_check mkdd_android_kit)
endfunction()
