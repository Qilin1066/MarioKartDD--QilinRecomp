// Checking the player's data (input.hpp).
#include "input.hpp"

#include <algorithm>
#include <chrono>
#include <optional>
#include <set>
#include <system_error>

#include "disc_files.hpp"
#include "disc_image.hpp"
#include "hash.hpp"
#include "json.hpp"
#include "kit_text.hpp"
#include "platform.hpp"
#include "process.hpp"

namespace qilin::launcher {

namespace fs = std::filesystem;

std::expected<fs::path, std::string> absolute_input_path(const fs::path& input) {
    if (input.empty() || input.is_absolute()) return input;
    std::error_code ec;
    auto resolved = fs::absolute(input, ec);
    if (ec) return std::unexpected("Can't resolve " + show(input) + " (" + ec.message() + ")");
    return resolved;
}

std::optional<fs::path> input_folder_for(const Kit& kit, const fs::path& chosen) {
    if (kit.input_inside.empty() || chosen.empty()) return std::nullopt;
    std::error_code ec;
    fs::path at = fs::absolute(chosen, ec);
    if (ec) return std::nullopt;
    at = at.lexically_normal();
    if (!at.has_filename()) at = at.parent_path();  // (a folder named with its trailing separator)
    const auto exists = [](const fs::path& p) {
        std::error_code e;
        return fs::exists(long_path(p), e);
    };
    // (ASCII case is ignored: SYS, Main.dol.)
    const auto same = [](std::string a, std::string_view b) {
        if (a.size() != b.size()) return false;
        for (std::size_t i = 0; i < a.size(); ++i) {
            const auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; };
            if (lower(a[i]) != lower(b[i])) return false;
        }
        return true;
    };
    // Normalize kit paths before matching them against the selected path's components.
    // Use native separators before passing a joined path to long_path.
    const auto relative = [](const std::string& inside) {
        auto out = from_utf8(inside).lexically_normal();
        out.make_preferred();
        return out;
    };
    for (const std::string& inside : kit.input_inside)
        if (exists(at / relative(inside))) return std::nullopt;  // the game folder itself
    for (const std::string& inside_text : kit.input_inside) {
        const fs::path inside = relative(inside_text);
        std::vector<std::string> parts;
        for (const auto& part : inside) parts.push_back(show(part));
        for (std::size_t k = parts.size(); k >= 1; --k) {
            fs::path folder = at;
            bool match = true;
            for (std::size_t i = k; i-- > 0 && match;) {
                match = folder.has_filename() && same(show(folder.filename()), parts[i]);
                folder = folder.parent_path();
            }
            if (!match || folder.empty()) continue;
            if (exists(folder / inside)) return folder;
            if (k == parts.size() && fs::is_regular_file(long_path(at), ec)) return folder;
        }
    }
    return std::nullopt;
}

bool input_name_ok(const Kit& kit, const fs::path& path) {
    if (kit.input_extensions.empty()) return true;
    std::string ext = show(path.extension());
    if (ext.starts_with('.')) ext.erase(0, 1);
    for (char& c : ext)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    for (const std::string& e : kit.input_extensions)
        if (e == ext) return true;
    return false;
}

namespace {

// What identify's answer depends on: its command, the recompiler's own file and every file of the
// input, including tracks named by CUE and GDI sheets, by file_stamp (identity, size, write and change time). Nothing
// when a stamp is missing (a drive without change times), a file changed in the last two seconds
// (the times' resolution: an edit in the same tick could hide), or a folder too large to list cheaply.
std::optional<std::string> identify_fingerprint(const std::vector<std::string>& words, const fs::path& qilin, const fs::path& input) {
    std::string out = "identify-cache 2\n";
    const auto field = [&](std::string_view value) {
        out += std::to_string(value.size()) + ':';
        out += value;
    };
    field(std::to_string(words.size()));
    for (const std::string& w : words) field(w);
    const auto now = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    const auto add = [&](const fs::path& file, const std::string& name) {
        const auto stamp = file_stamp(file);
        if (!stamp || stamp->newest + 2 >= now) return false;
        field(name);
        field(stamp->key);
        return true;
    };
    if (!add(qilin, "qilin")) return std::nullopt;
    std::error_code ec;
    const auto native = long_path(input);
    const auto status = fs::status(native, ec);
    if (ec) return std::nullopt;
    if (fs::is_regular_file(status)) {
        if (!add(input, ".")) return std::nullopt;
        const auto extensions = split_extensions(show(input.extension()));
        if (extensions.size() == 1 && (extensions.front() == "cue" || extensions.front() == "gdi")) {
            const auto text = read_file(input, 1 << 20);
            if (!text) return std::nullopt;
            const auto files = disc_files(show(input.filename()), *text, DiscFileMode::local_paths);
            if (!files) return std::nullopt;
            for (size_t i = 1; i < files->size(); ++i) {
                const auto track = resolve_disc_track_reference(native.parent_path(), (*files)[i]);
                if (!track || !add(*track, show(*track))) return std::nullopt;
            }
        }
        return out;
    }
    if (!fs::is_directory(status)) return std::nullopt;
    std::vector<std::pair<std::string, fs::path>> files;
    size_t entries = 0;
    for (auto it = fs::recursive_directory_iterator(native, ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
        if (entries++ >= 200000) return std::nullopt;
        const auto entry = it->symlink_status(ec);
        if (ec) return std::nullopt;
        if (fs::is_regular_file(entry))
            files.emplace_back(show(it->path().lexically_relative(native)), it->path());
        else if (!fs::is_directory(entry))
            return std::nullopt;  // the recompiler may follow links that this traversal skips
    }
    if (ec) return std::nullopt;
    std::sort(files.begin(), files.end());
    for (const auto& [name, path] : files)
        if (!add(path, name)) return std::nullopt;
    return out;
}

// The answer kept for a fingerprint: its digest, then ok, code, title, id, version and message, a line each.
std::optional<InputCheck> cached_answer(const fs::path& file, const std::string& digest) {
    const auto text = read_file(file, 64 * 1024);
    if (!text) return std::nullopt;
    std::vector<std::string> lines;
    for (std::string_view rest = *text; !rest.empty();) {
        const std::size_t end = rest.find('\n');
        lines.emplace_back(rest.substr(0, end));
        rest = end == std::string_view::npos ? std::string_view() : rest.substr(end + 1);
    }
    if (lines.size() != 7 || lines[0] != digest || (lines[2] != "0" && lines[2] != "3")) return std::nullopt;
    InputCheck out;
    out.ok = lines[1] == "1";
    out.code = lines[2] == "0" ? 0 : 3;
    if (out.ok != (out.code == 0)) return std::nullopt;
    out.title = lines[3];
    out.id = lines[4];
    out.version = lines[5];
    out.message = lines[6];
    return out;
}

std::string one_line(std::string text) {
    for (char& c : text)
        if (c == '\n' || c == '\r') c = ' ';
    return text;
}

}  // namespace

InputCheck check_input(const Kit& kit, const fs::path& selected) {
    InputCheck out;
    const auto fail = [&](std::string message) {
        out.ok = false;
        out.message = std::move(message);
        return out;
    };
    std::error_code ec;
    // Identify runs from work/, so pass the same path the launcher inspected.
    const auto resolved = absolute_input_path(selected);
    if (!resolved) return fail(resolved.error() + ". Choose your " + kit.input_noun + " again.");
    const auto& input = *resolved;
    const fs::file_status status = fs::status(long_path(input), ec);
    // Missing, or there but out of reach (no permission, a drive gone): each said as it is.
    if (ec && ec != std::errc::no_such_file_or_directory && ec != std::errc::not_a_directory)
        return fail("Can't open " + show(input) + " (" + ec.message() + "). Choose your " + kit.input_noun + " again.");
    if (!fs::exists(status)) return fail("Can't find " + show(input) + ". Choose your " + kit.input_noun + " again.");
    if (fs::is_directory(status)) {
        if (kit.input == InputKind::File) return fail("That's a folder, not your " + kit.input_noun + ". " + kit.input_hint);
    } else if (kit.disc_images.empty() || !is_disc_image(kit, input)) {  // (a Dolphin image goes to identify: refused_image)
        if (kit.input == InputKind::Folder) return fail("That's a file, not a folder. " + kit.input_hint);
        if (!fs::is_regular_file(status)) return fail("That's not your " + kit.input_noun + ". " + kit.input_hint);
        if (!input_name_ok(kit, input)) {
            // Named: "That's a .rvz file", so a player with another kind of image knows what to change.
            std::string ext = show(input.extension());
            for (char& c : ext)
                if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
            if (ext.size() < 2) return fail("That's not your " + kit.input_noun + ". " + kit.input_hint);
            return fail("That's a " + ext + " file, and this download reads " + list_extensions(kit.input_extensions) + " files. " + kit.input_hint);
        }
    }

    // The recompiler's answer.
    const fs::path logs = kit.work / "logs";
    fs::create_directories(long_path(logs), ec);
    if (ec) return fail("Can't make the folder " + show(logs) + ": " + ec.message() + ".");
    const auto words = expand_command(kit, kit.identify, input);
    if (!words)
        return fail(show(kit.game_file().lexically_relative(kit.top)) + "'s identify can't be used (" + words.error() + "). Unpack the download again.");
    Command c = tool(from_utf8(words->front()), {words->begin() + 1, words->end()}, kit.work, logs / "identify.json");
    if (c.exe.is_relative()) c.exe = kit.kit / c.exe;
    // A definite answer (the build, or another one) for the same input, unchanged, and the same
    // recompiler is used again: identify can read a whole ROM set or disc (seconds at every start).
    const fs::path cache = logs / "identify-cache.txt";
    const auto fingerprint = identify_fingerprint(*words, c.exe, input);
    const std::string digest = fingerprint ? sha256_hex(*fingerprint) : std::string();
    if (fingerprint)
        if (auto kept = cached_answer(cache, digest)) return *kept;
    c.err = logs / "identify-errors.txt";
    const auto code = run(c);
    const std::string checking = "Checking " + kit.the_input() + " failed";
    if (!code) return fail(checking + ": the recompiler didn't start (" + code.error() + ").");
    const auto text = read_file(c.out, 1 << 20);
    if (!text) return fail(checking + ": " + text.error() + ".");
    const auto doc = json::parse(*text);
    const auto first_error = [&] {
        const std::string errors = tail(c.err, 3);
        return errors.empty() ? std::string() : ": " + std::string(trim(errors.substr(0, errors.find('\n'))));
    };
    if (!doc || !doc->is_object() || !doc->find("ok") || !doc->find("ok")->is_bool())
        return fail(checking + " (the recompiler gave no answer, " + describe_exit(*code) + ")" + first_error() + ".");
    for (const char* field : {"title", "id", "version", "message"}) {
        const auto* value = doc->find(field);
        if (value && !value->is_string()) return fail(checking + " (the recompiler returned an invalid " + field + ").");
    }
    const bool ok = doc->bool_or("ok", false);
    // Both must agree: a tool that says ok but fails (or the reverse) is broken.
    if (ok != (*code == 0) || (*code != 0 && *code != 2 && *code != 3))
        return fail(checking + " (the recompiler's answer and its " + describe_exit(*code) + " disagree)" + first_error() + ".");
    out.title = std::string(doc->string_or("title", ""));
    out.id = std::string(doc->string_or("id", ""));
    out.version = std::string(doc->string_or("version", ""));
    out.message = std::string(doc->string_or("message", ""));
    out.ok = ok;
    out.code = *code;
    if (out.message.empty()) {
        if (ok) out.message = "This is " + (out.title.empty() ? kit.build : out.title) + ": the right " + kit.input_noun + ".";
        else if (*code == 3) out.message = "This isn't " + kit.the_input() + " this download needs: it is for " + kit.wanted() + ".";
        else out.message = "Can't read " + kit.the_input() + ". This download is for " + kit.wanted() + ".";
    }
    if (fingerprint && (*code == 0 || *code == 3) && identify_fingerprint(*words, c.exe, input) == fingerprint)
        (void)write_file(cache, digest + "\n" + (ok ? "1" : "0") + "\n" + std::to_string(*code) + "\n" + one_line(out.title) + "\n" +
                                    one_line(out.id) + "\n" + one_line(out.version) + "\n" + one_line(out.message));
    else
        fs::remove(long_path(cache), ec);
    return out;
}

std::string not_any_of(const std::vector<Kit>& kits, const InputCheck& what, std::string_view kind) {
    std::string it = what.title;
    if (!what.id.empty()) it += ", " + what.id;
    if (!what.version.empty()) it += " version " + what.version;
    if (!kind.empty()) it += ", " + std::string(kind);
    // The game of the same name (before its region: "Wii Sports" of "Wii
    // Sports (Europe)"), if exactly one is: then only it is named.
    const auto name = [](std::string_view s) { return std::string(trim(s.substr(0, s.find(" (")))); };
    std::vector<std::string> wanted, same;
    for (const Kit& k : kits) {
        wanted.push_back(k.wanted());
        if (!name(what.title).empty() && (name(k.build) == name(what.title) || name(k.title) == name(what.title))) same.push_back(k.wanted());
    }
    if (same.size() == 1) wanted = same;
    std::string list;
    for (std::size_t i = 0; i < wanted.size(); ++i) {
        if (i) list += i + 1 < wanted.size() ? "; " : wanted.size() > 2 ? "; or " : " or ";
        list += wanted[i];
    }
    return "This is " + it + ". This download is for " + list + ".";
}

// The answer of the one kit for the same game as `title` (its name before its region), when that
// kit refused it (exit 3) with words of its own: they say what this copy is and what it needs (its
// main.dol's hashes, the plan it lacks), which the general "This download is for ..." would lose.
const InputCheck* same_game_refusal(const std::vector<Kit>& kits, const std::vector<int>& order, const std::vector<InputCheck>& answers,
                                    std::string_view title) {
    const auto name = [](std::string_view s) { return std::string(trim(s.substr(0, s.find(" (")))); };
    if (name(title).empty()) return nullptr;
    const InputCheck* found = nullptr;
    for (std::size_t j = 0; j < answers.size() && j < order.size(); ++j) {
        const Kit& k = kits[static_cast<std::size_t>(order[j])];
        if (name(k.build) != name(title) && name(k.title) != name(title)) continue;
        if (found) return nullptr;  // two kits of that game: neither speaks for it
        found = &answers[j];
    }
    return found && found->code == 3 && !found->message.empty() ? found : nullptr;
}

Routed identify_input(const std::vector<Kit>& kits, const fs::path& input, int preferred) {
    Routed out;
    if (kits.empty()) return out;
    std::vector<int> order;
    const int count = static_cast<int>(kits.size());
    if (preferred >= 0 && preferred < count) order.push_back(preferred);
    for (int i = 0; i < count; ++i)
        if (i != preferred) order.push_back(i);
    std::vector<InputCheck> answers;
    for (const int i : order) {
        InputCheck check = check_input(kits[static_cast<std::size_t>(i)], input);
        if (check.ok) {
            out.game = i;
            out.check = std::move(check);
            return out;
        }
        answers.push_back(std::move(check));
    }
    out.check = answers.front();
    if (kits.size() == 1 || (preferred >= 0 && preferred < count)) return out;
    // Dropped onto a list of games: what it is, if any answer knows, and
    // which game it would have to be.
    const auto known = std::find_if(answers.begin(), answers.end(), [](const InputCheck& c) { return !c.title.empty(); });
    if (known == answers.end()) return out;
    if (const InputCheck* own = same_game_refusal(kits, order, answers, known->title)) {
        out.check = *own;
        return out;
    }
    out.check = *known;
    out.check.message = not_any_of(kits, *known);
    return out;
}

std::size_t preparation_kit(const std::vector<Kit>& kits, const fs::path& input, int preferred) {
    if (kits.size() < 2) return 0;
    const std::size_t selected = preferred >= 0 && static_cast<std::size_t>(preferred) < kits.size() ? static_cast<std::size_t>(preferred) : 0;
    const auto converts = [&](const Kit& kit) { return is_disc_image(kit, input) || input_folder_for(kit, input).has_value(); };
    const Kit& requested = kits[selected];
    std::error_code ec;
    if (converts(requested) || (requested.input != InputKind::Folder && input_name_ok(requested, input) &&
                                fs::is_regular_file(long_path(input), ec))) return selected;
    for (std::size_t i = 0; i < kits.size(); ++i)
        if (i != selected && converts(kits[i])) return i;
    // A Dolphin installation is also a valid selection for a kit that uses it.
    if (requested.disc_images.empty()) {
        const auto uses_dolphin = std::ranges::find_if(kits, [](const Kit& kit) { return !kit.disc_images.empty(); });
        if (uses_dolphin != kits.end() && dolphin_at(input)) return static_cast<std::size_t>(uses_dolphin - kits.begin());
    }
    return selected;
}

std::optional<InputCheck> refused_image(const std::vector<Kit>& kits, const fs::path& image, int preferred) {
    if (std::none_of(kits.begin(), kits.end(), [&](const Kit& kit) {
            return !kit.disc_images.empty() && is_disc_image(kit, image);
        })) return std::nullopt;
    std::vector<int> order;
    const int count = static_cast<int>(kits.size());
    const auto accepts_format = [&](int i) {
        const Kit& kit = kits[static_cast<std::size_t>(i)];
        return is_disc_image(kit, image) || (kit.input != InputKind::Folder && input_name_ok(kit, image));
    };
    if (preferred >= 0 && preferred < count && accepts_format(preferred)) order.push_back(preferred);
    for (int i = 0; i < count; ++i)
        if (i != preferred && accepts_format(i)) order.push_back(i);
    if (order.empty()) return std::nullopt;
    std::vector<InputCheck> answers;
    for (const int i : order) {
        InputCheck check = check_input(kits[static_cast<std::size_t>(i)], image);
        if (check.code != 3) return std::nullopt;  // its game, or a header identify can't read
        answers.push_back(std::move(check));
    }
    if (kits.size() == 1) return answers.front();
    const auto known = std::find_if(answers.begin(), answers.end(), [](const InputCheck& c) { return !c.title.empty(); });
    if (known == answers.end()) return answers.front();
    if (const InputCheck* own = same_game_refusal(kits, order, answers, known->title)) return *own;
    InputCheck out = *known;
    std::string ext = show(image.extension());
    for (char& c : ext)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    out.message = not_any_of(kits, *known, ext.size() > 1 ? "a " + ext + " image" : std::string());
    return out;
}

std::expected<std::vector<LibraryDisc>, std::string> scan_library(const Kit& kit, const fs::path& folder) {
    if (folder.empty()) return std::unexpected(std::string("Choose a folder to scan for discs."));
    std::error_code ec;
    const fs::path root = fs::absolute(folder, ec);
    if (ec) return std::unexpected("Can't open " + show(folder) + " (" + ec.message() + ").");
    if (!fs::is_directory(long_path(root), ec))
        return std::unexpected("Can't scan " + show(root) + " as a directory" + (ec ? " (" + ec.message() + ")." : "."));
    const fs::path logs = kit.work / "logs";
    fs::create_directories(long_path(logs), ec);
    if (ec) return std::unexpected("Can't make " + show(logs) + " (" + ec.message() + ").");

    Command command = tool(kit.qilin(), {"library", show(root), "--json"}, kit.work, logs / "library.json");
    command.err = logs / "library-errors.txt";
    const auto code = run(command);
    if (!code) return std::unexpected("The disc scan couldn't start (" + code.error() + ").");
    const auto text = read_file(command.out, 16 * 1024 * 1024);
    const auto answer = json::parse(text ? std::string_view(*text) : std::string_view{});
    if (*code != 0) {
        const std::string_view message = answer ? answer->string_or("message", "") : std::string_view{};
        if (!message.empty()) return std::unexpected(std::string(message));
        const std::string errors = tail(command.err, 1);
        if (!trim(errors).empty()) return std::unexpected(std::string(trim(errors)));
        return std::unexpected("Scanning the folder failed (" + describe_exit(*code) + ").");
    }

    const auto invalid = std::unexpected(std::string("The recompiler returned an invalid disc list. See ") + show(command.out) + ".");
    if (!answer || !answer->is_object()) return invalid;
    const json::Value* discs = answer->find("discs");
    const json::Value* message = answer->find("message");
    if (!discs || !discs->is_array() || !message || !message->is_string()) return invalid;

    std::vector<LibraryDisc> found;
    found.reserve(discs->items.size());
    std::set<std::pair<std::string, fs::path>> seen;
    for (const json::Value& disc : discs->items) {
        const std::string_view game = disc.string_or("game", "");
        const std::string_view name = disc.string_or("path", "");
        if (!portable_plain_name(game) || name.empty() || name.find('\0') != std::string_view::npos) return invalid;
        fs::path path = from_utf8(name);
        if (!path.is_absolute()) return invalid;
        path = path.lexically_normal().make_preferred();
        if (seen.emplace(game, path).second)
            found.push_back({std::string(game), std::move(path)});
    }
    return found;
}

}  // namespace qilin::launcher
