#pragma once
#include <cstddef>
#include <filesystem>
#include <memory>
#include <optional>
#include <string_view>

namespace qilin::host::cache_file {
// Unique temporary, checked write/flush/sync/close, then atomic replacement.
bool write(const std::filesystem::path& path, std::string_view bytes);
// Removes what programs that ended while writing `path` left beside it: its temporaries, by their names,
// and only those over an hour old (a younger one may be another running game's). Writing does it too.
void clear_abandoned(const std::filesystem::path& path);
// As write, the bytes' length and a hash of them in front: a driver's pipeline cache, which a driver
// takes on trust but for its header, so that a damaged one could stop the game at every start.
// Nothing is written where the file holds just that already.
bool write_sealed(const std::filesystem::path& path, std::string_view bytes);
// What write_sealed was given, out of the whole file's bytes; those of a file without the seal (an
// earlier version's) as they are; none if they aren't what was written.
std::optional<std::string_view> unsealed(std::string_view file);
// The whole file read at once and its seal looked at, once: what was sealed, or all of a file without the seal; nothing
// where the file isn't there, is damaged, or there is no memory for it (`size`, the file's own, says which: 0 if not there).
struct Contents {
    std::unique_ptr<char[]> file;
    std::string_view bytes;  // in `file`
    size_t size = 0;
};
Contents read_sealed(const std::filesystem::path& path);
// Replace a whole journal plus the new batch; caller serializes updates.
bool append(const std::filesystem::path& path, std::string_view bytes);
}
