# Shared by macOS packaging and iOS smoke checks. The caller defines fail().
ios_kit_layout() (
    kit_path=$1
    expected_sdk=$2
    case $expected_sdk in
        iphoneos) target=arm64-apple-ios16.0 ;;
        iphonesimulator) target=arm64-apple-ios16.0-simulator ;;
        *) fail "Unknown iOS kit SDK: $expected_sdk" ;;
    esac
    for f in "lib/lib${game}_ios_kit.a" include/qilin/rt/system.hpp include/dsp_core.hpp build-flags.txt README-ios.txt VERSION \
             xcode/QilinGame.xcodeproj/project.pbxproj xcode/QilinGame.xcodeproj/xcshareddata/xcschemes/QilinGame.xcscheme \
             xcode/Info.plist xcode/Game.xcconfig xcode/QilinGame.xcconfig xcode/app.c \
             xcode/Assets.xcassets/Contents.json xcode/Assets.xcassets/AppIcon.appiconset/Contents.json \
             xcode/Assets.xcassets/AppIcon.appiconset/AppIcon.png; do
        [ -f "$kit_path/$f" ] && [ -s "$kit_path/$f" ] || fail "Missing or empty iOS kit file: $kit_path/$f"
    done

    flags_file="$kit_path/build-flags.txt"
    sdk=$(smoke_flag_value sdk "$flags_file") || fail "Missing SDK in $flags_file"
    [ "$sdk" = "$expected_sdk" ] || fail "Expected iOS kit SDK $expected_sdk in $flags_file, found $sdk"
    flags=$(smoke_flag_value cxxflags "$flags_file") || fail "Missing compiler flags in $flags_file"
    printf '%s\n' "$flags" | LC_ALL=C awk -v target="$target" '$1 != "-target" || $2 != target { exit 1 }' ||
        fail "Expected compiler target $target in $flags_file"
    if LC_ALL=C grep -qE '^[[:space:]]*native(\.[^=[:space:]]+)?[[:space:]]*=' "$flags_file"; then
        fail "Unexpected native compiler flags in $flags_file"
    fi

    plutil -lint "$kit_path/xcode/Info.plist" >/dev/null || fail "Invalid iOS kit Info.plist: $kit_path"
    archs=$(lipo -archs "$kit_path/lib/lib${game}_ios_kit.a") || fail "Could not inspect the iOS runtime archive: $kit_path"
    [ "$archs" = arm64 ] || fail "The iOS runtime archive must contain only arm64: $kit_path"
)
