#!/bin/sh
# zig-libraries.sh <c++ compiler: zig's wrapper> <destination folder>
# Takes zig's C++ library and its compiler runtime, as zig builds them for a program, into libc++.a,
# libc++abi.a, libunwind.a and libcompiler_rt.a.
# zig carries them as source and compiles them into its cache for the first program it links: about 90
# seconds of processor time and 1.5 GB of memory on a player's computer (several times that on a
# Raspberry Pi) before the game's first link. With these in the kit (build-flags.txt: -nostdlib++
# -rtlib=none) it assembles only the C library's stand-ins, about one second, and the kit leaves the
# sources out (trim-zig.sh).
set -eu
unset CDPATH
if [ "$#" -ne 2 ] || [ -z "$1" ] || [ -z "$2" ]; then
    echo "Usage: zig-libraries.sh <zig's c++ wrapper> <destination>" >&2
    exit 2
fi
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
cat > "$work/program.cpp" <<'EOF'
#include <string>
int main(int count, char** words) { try { return std::string(words[0]).at(1000) + count; } catch (...) { return 0; } }
EOF
"$1" -O2 -std=c++23 -c "$work/program.cpp" -o "$work/program.o"
ZIG_VERBOSE_LINK=1 "$1" -O2 "$work/program.o" -o "$work/program" > "$work/link.txt" 2>&1 ||
    { cat "$work/link.txt" >&2; echo "zig-libraries.sh: zig can't link a program" >&2; exit 1; }
mkdir -p "$2"
for library in libc++.a libc++abi.a libunwind.a libcompiler_rt.a; do
    path=$(tr ' ' '\n' < "$work/link.txt" | grep -F "/$library" | sed -n '1p') || true
    [ -n "$path" ] && [ -s "$path" ] ||
        { cat "$work/link.txt" >&2; echo "zig-libraries.sh: $library isn't in what zig links (a zig cache in a folder with a space?)" >&2; exit 1; }
    cp "$path" "$2/$library"
done
# The program again, with these and nothing of zig's: what the player's link does.
"$1" -O2 -nostdlib++ -rtlib=none "$work/program.o" "$2/libc++.a" "$2/libc++abi.a" "$2/libunwind.a" "$2/libcompiler_rt.a" -o "$work/again"
"$work/again" || { echo "zig-libraries.sh: a program linked with the kit's libraries doesn't run" >&2; exit 1; }
