// `qilin identify <disc image> --json [--build <title>]`: what the player's
// disc image is, for the launcher (tools/player-kit/launcher), as the
// contract every project's recompiler keeps (ADOPTING.md there). One JSON
// object on standard output:
//
//   {"ok": true|false, "title": "...", "id": "...", "version": "...", "checked": true|false, "message": "..."}
//
// and the exit code: 0 when it is the supported build (`--build`'s, or any
// this port knows without it), or a build of the same game described but
// never played (builds.hpp: the European release, GM4P01, recognised by its
// main.dol's SHA-1 and taken unchecked, "checked": false), 3 when it can be
// read but isn't (another game, region or revision, or a changed main.dol:
// the message names what it is, its main.dol's hashes and what's needed), 2
// when it can't be read at all (missing, a folder, damaged, or a format the
// disc reader doesn't take, such as RAR). The message is a plain sentence
// for the player, with no paths in it.
//
// Here the input is a GameCube disc image as the disc reader takes it
// (disc/: a plain .iso or .gcm, a .ciso, a compressed .gcz, .wia or .rvz, a .tgc,
// or one of these in an archive or in parts):
// its header names the disc (ID,
// revision, title) and main.dol's SHA-256 names the build (dol.cpp's known
// builds). Only the header, the file system table and main.dol are read;
// nothing is written.
#pragma once

#include <filesystem>
#include <span>
#include <string>
#include <string_view>

#include "builds.hpp"
#include "dol.hpp"

namespace qilin {

struct Identity {
    int code = 2;  // 0, 3 or 2, as above
    bool ok = false;
    std::string title, id, version, message;
    bool checked = false;  // the pinned build (by main.dol's SHA-256); false: unchecked, or not taken
};

// `want` is a known build's title ("Mario Kart: Double Dash!! (USA)"), or
// empty for any; `builds` the pinned builds this port knows, `described`
// every build described (builds(): an unchecked one is taken by its
// main.dol's SHA-1). The tests give their own.
Identity identify(const std::filesystem::path& input, std::string_view want, std::span<const KnownBuild> builds,
                  std::span<const Build> described);
inline Identity identify(const std::filesystem::path& input, std::string_view want, std::span<const KnownBuild> builds) {
    return identify(input, want, builds, qilin::builds());
}
inline Identity identify(const std::filesystem::path& input, std::string_view want) { return identify(input, want, known_builds()); }

std::string to_json(const Identity& identity);

}  // namespace qilin
