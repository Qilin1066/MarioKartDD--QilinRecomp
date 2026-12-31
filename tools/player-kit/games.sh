# The game's details for the packaging scripts (sourced), as Toy Commander's
# and Punch-Out's games.sh. Everything game-specific in a download comes from
# here: the README templates' @NAME@ places (fill) and kit/game.txt
# (write_game_txt), which is all the launcher knows about the game
# (tools/player-kit/launcher/ADOPTING.md).
game=mkdd
REPO="Qilin1066/MarioKartDD--QilinRecomp"
TITLE="Double Dash"; PACKAGE="MarioKartDD--QilinRecomp"; EXE="Double Dash.exe"; BOOT="main.dol"
# The oldest macOS the Mac download is for (README.md; Xcode 16's command line tools need it):
# package-macos.sh writes it as the app's LSMinimumSystemVersion, so Finder says it, and check-macos.sh
# fails any binary in the app that needs a newer one. And the iOS kit's.
MACOS_MINIMUM=14.5
IOS_MINIMUM=16.0
# BUILD_TITLE and PRODUCT name the pinned build, which `qilin identify
# --build` is asked for; it also takes the European release (GM4P01 revision
# 0, by its main.dol's SHA-1: unchecked, builds.hpp), and step.2 lifts either
# with its own plan (--plans kit/plans: GM4E01/plan.tsv, GM4P01/plan.tsv). The
# game chooses its build from main.dol at start, so one kit serves both.
BUILD_TITLE="Mario Kart: Double Dash!! (USA)"; PRODUCT="GM4E01"; DISC_VERSION="0"
RELEASE="the USA release, disc GM4E01, revision 0 (the European release, GM4P01 revision 0, is taken too, experimental)"
STUDIO="Nintendo, GameCube, 2003"
# The game's full name, for the READMEs' prose; TITLE (the launcher's "Play
# Double Dash", the app, the menu entry) is the first downloads' "Play Double
# Dash", whose .bat, and whose game beside it (Double Dash.exe), the launcher
# then removes from an old folder (tidy.cpp).
FULL_TITLE="Mario Kart: Double Dash!!"
# Fills a template's @NAME@ places with the game's details.
fill() (
    export FILL_GAME="$game"
    export FILL_FULL_TITLE="$FULL_TITLE"
    export FILL_TITLE="$TITLE"
    export FILL_PACKAGE="$PACKAGE"
    export FILL_EXE="$EXE"
    export FILL_BOOT="$BOOT"
    export FILL_BUILD_TITLE="$BUILD_TITLE"
    export FILL_RELEASE="$RELEASE"
    export FILL_STUDIO="$STUDIO"
    awk '
        function subst(line,   out, i, rest, j, name) {
            out = ""
            while ((i = index(line, "@")) > 0) {
                rest = substr(line, i + 1)
                j = index(rest, "@")
                if (j == 0) break
                name = substr(rest, 1, j - 1)
                if (name ~ /^[A-Z][A-Z0-9_]*$/ && ("FILL_" name) in ENVIRON) {
                    out = out substr(line, 1, i - 1) ENVIRON["FILL_" name]
                    line = substr(rest, j + 1)
                } else {
                    out = out substr(line, 1, i)
                    line = rest
                }
            }
            return out line
        }
        { print subst($0) }
    ' "$1"
)
# Writes kit/game.txt, one name=value a line:
#   write_game_txt <file> <exe> <compiler> [<compiler_args>]
# with Windows line ends where GAME_TXT_CRLF=1. Every key is written, the
# launcher's defaults too, so the file says the whole story: the game's
# names, the data it builds from (a disc image or folder, which the game reads at
# run time too; `build` is recomp/src/dol.cpp's known build's title, which
# `qilin identify --build` checks), how it is recompiled (three steps, as
# CMakeLists.txt's mkdd target: qilin-disc takes main.dol from the disc,
# qilin lifts it with its build's library plan into 64 files, and qilin-dsp lifts
# the sound processor's microcode in it), what a compile needs, how the game
# starts (mkdd <disc>), and where releases are published (tags vX.Y.Z).
# input_extensions: every file the disc reader takes (disc/src/container.cpp;
# docs/disc.md), archives and first parts too: the launcher refuses the rest.
# recomplauncher.json lists the same (tools/tests/game_txt_test.py).
#
# compile_memory_mb: measured, not guessed. The largest of the 64 files qilin
# lift writes from the supported main.dol (1.0 to 1.4 MB of C++) peak at 340 MB
# for x86-64 and 410 MB for ARM64, all processes together, compiled with the
# kit's cxxflags by zig 0.17.1's clang 22 (2026-12-25). (Of 32 files shared out
# by the number of functions, with debug information, the largest took 1460 MB:
# a computer with 4 GB free began with one compiler.) 900 leaves room for the
# other compilers (llvm-mingw's, Apple's) and for a larger file after a lifter
# change. The whole output of the three steps (gen/) is 56 MB.
write_game_txt() {
    {
        printf 'game=%s\ntitle=%s\nexe=%s\nboot=%s\n' "$game" "$TITLE" "$2" "$BOOT"
        printf 'build=%s\nproduct=%s\ndisc_version=%s\nrelease=%s\n' "$BUILD_TITLE" "$PRODUCT" "$DISC_VERSION" "$RELEASE"
        printf 'package=%s\nrepo=%s\nrelease_tag_prefix=v\nrelease_asset_prefix=%s-\n' "$PACKAGE" "$REPO" "$PACKAGE"
        printf 'input=either\ninput_extensions=iso;gcm;ciso;gcz;rvz;wia;tgc;zip;7z;gz;xz;zst;bz2;001;part1;z01\ninput_inside=sys/main.dol\ninput_noun=disc\n'
        printf 'input_hint=Choose your GameCube disc image, its extracted folder, or sys/main.dol inside that folder.\n'
        printf 'identify={qilin} identify {input} --json --build {game:build}\n'
        printf 'step.1={tool:qilin-disc} dol {input} main.dol\n'
        printf 'step.2={qilin} lift main.dol -o {gen} --plans {kit}/plans --files 64\n'
        printf 'step.3={tool:qilin-dsp} lift main.dol -o {gen}/dsp_ucode.cpp\n'
        printf 'compile_memory_mb=900\nbuild_space_mb=2048\ncache_mb=2048\nrun_args={input}\n'
        # "Save crash report" once the game stopped with an error, with its newest F9 capture (its data folder's).
        printf 'crash_report=1\ncrash_captures=captures\n'
        # The Windows download's second program (package.sh's mkdd_arcade); elsewhere the file isn't there, nor the button.
        printf 'companion=arcade/tools/play-arcade.ps1\ncompanion_label=Play Mario Kart Arcade GP / GP 2 in Dolphin\n'
        # What the downloads before the launcher (Play Double Dash.bat and
        # kit/play.ps1, up to 0.1.6) left, and where play.ps1 remembered the
        # disc: removed, and the disc taken over (launcher 2). Not
        # work/built-with.txt: the launcher keeps its own record of the build
        # there (build.cpp), and tidying it away rebuilt the game at every start.
        printf 'old_files=Play Double Dash.bat;kit/play.ps1;kit/ninja.exe;kit/kit.ninja;work/build.ninja;work/.ninja_log;work/.ninja_deps;'
        printf 'work/disc-folder.txt.tmp;work/dsp_ucode.new;work/mkdd.exe;Double Dash.exe.new;Double Dash.exe.previous\n'
        printf 'old_input_file=work/disc-folder.txt\n'
        printf 'compiler=%s\n' "$3"
        if [ -n "${4:-}" ]; then printf 'compiler_args=%s\n' "$4"; fi
    } | if [ "${GAME_TXT_CRLF:-0}" = 1 ]; then sed 's/$/\r/'; else cat; fi > "$1"
}
