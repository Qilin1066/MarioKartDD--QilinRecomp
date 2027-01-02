#include "menu_text.hpp"

#include <array>
#include <atomic>
#include <cstddef>
#include <iterator>
#include <unordered_map>

namespace mkdd {
namespace {

constexpr size_t kLanguages = std::size(kMenuLanguages);
static_assert(std::size(kMenuLanguageNames) == kLanguages);
constexpr const char* kPhrases[][kLanguages] = {
#include "menu_phrases.inc"
};

// What other parts say in English with their numbers and names already in it (the card's, the network's and the
// settings' reasons, which the log keeps as they are): each with {0} to {5} for those. The one a text fits says what it
// is in the player's language (reason). The longer of two that fit first.
constexpr const char* kReasons[] = {
    "another program has it open",
    "it can't be read (no right to, or a damaged disk): move it out of the folder",
    "it is {0} bytes, shorter than the entry",
    "it can't be read",
    "its entry names no game, or no blocks",
    "its entry says {0} blocks, {1} bytes with the entry, but it is {2} bytes",
    "as a {0} it would have a {1}-byte header and a 64-byte entry, but it is {2} bytes",
    "as a {0} its entry names no game",
    "as a {0} its entry says {1} blocks (a card has 251)",
    "as a {0} with the {1} blocks its entry says it would be {2} bytes, but it is {3}",
    "it can't be looked at ({0})",
    "it is {0} bytes, more than a whole card holds",
    "its entry says {0} blocks, more than a whole card holds",
    "the current save changed or couldn't be read: refresh the card and try again",
    "{0} can't be read ({1})",
    "the save it would replace couldn't be kept in save-backups ({0})",
    "there is no free name for it in {0}",
    "it couldn't be kept in save-backups first ({0}): not deleted",
    "the network can't be started (error {0})",
    "the local network's group can't be joined ({0}): only the peers are reached",
    "the peer {0} can't be found",
    "no UDP socket: {0}",
    "UDP port {0}, the local network's group {1}",
    "UDP port {0} can't be used: {1}",
    "neither the local network's group nor a peer: no other console can be reached",
    "the peer {0} has no port from 1 to 65535 after its colon",
    "a peer needs a name or an address before its port",
    "the peer {0} is an IPv6 address: the adapter's network is IPv4",
    "at most 16 peers (the game's LAN has eight consoles)",
    "the Broadband Adapter is fitted; the game hasn't started its network yet",
    "no network: {0}",
    "{0}: {1} frames sent, {2} received, {3} given to the game, {4} dropped. It is on {5}",
    "it isn't here",
    "it is here but can't be used: {0}",
    "saving is off this run, so the file as it was at the start isn't lost (the log's first settings lines say why)",
    "The settings couldn't be saved to {0} ({1}): they last until the game closes. Change one again to retry.",
    "The settings can't be written to {0} ({1}): what you change lasts until the game closes.",
    "{0} can't be read: playing with defaults, and changes won't be saved",
    "that save's card isn't in: put it in (Memory cards) and restore again",
    "Cancel the unfinished restore before choosing another backup.",
    "The last start didn't get as far as the game's first picture, so this one leaves other programs' overlays (Steam's, OBS's, RivaTuner's...) out of the game. If it works now, one of those was the cause.",
};

std::atomic<unsigned> g_language{0};

// A text's row, by its English. Made at the first need of it.
const char* const* row(std::string_view english) {
    static const std::unordered_map<std::string_view, const char* const*> rows = [] {
        std::unordered_map<std::string_view, const char* const*> made;
        made.reserve(std::size(kPhrases));
        for (const auto& phrase : kPhrases) made.emplace(phrase[0], phrase);
        return made;
    }();
    const auto at = rows.find(english);
    return at == rows.end() ? nullptr : at->second;
}

// Whether `text` is `pattern` with something in its places, and what.
bool fits(std::string_view pattern, std::string_view text, std::array<std::string_view, 6>& is) {
    size_t open = pattern.find('{');
    if (!text.starts_with(pattern.substr(0, open))) return false;
    if (open == std::string_view::npos) return text.size() == pattern.size();
    text.remove_prefix(open);
    for (;;) {
        const auto place = size_t(pattern[open + 1] - '0');
        pattern.remove_prefix(open + 3);
        open = pattern.find('{');
        const std::string_view next = pattern.substr(0, open);
        const bool last = open == std::string_view::npos;
        const size_t at = last ? (text.size() >= next.size() && text.ends_with(next) ? text.size() - next.size() : std::string_view::npos) : text.find(next);
        if (at == std::string_view::npos || at == 0) return false;
        is[place] = text.substr(0, at);
        if (last) return true;
        text.remove_prefix(at + next.size());
    }
}

}  // namespace

std::string reason(std::string_view english) {
    const unsigned language = g_language.load(std::memory_order_relaxed);
    if (!language) return std::string(english);
    if (const char* const* whole = row(english)) return whole[language];  // (one with nothing in its places)
    for (const char* const pattern : kReasons) {
        std::array<std::string_view, 6> is;
        if (!fits(pattern, english, is)) continue;
        std::string out;
        for (std::string_view rest = tr(pattern); !rest.empty();) {
            if (rest.size() >= 3 && rest[0] == '{' && rest[2] == '}') out += reason(is[size_t(rest[1] - '0')]), rest.remove_prefix(3);
            else out += rest.front(), rest.remove_prefix(1);
        }
        return out;
    }
    // Several, one after the other (the network's).
    if (const size_t at = english.find("; "); at != std::string_view::npos && at + 2 < english.size())
        return reason(english.substr(0, at)) + "; " + reason(english.substr(at + 2));
    return std::string(english);
}

void speak(std::string_view language) {
    unsigned found = 0;
    if (language.size() == 2 || (language.size() > 2 && (language[2] == '-' || language[2] == '_' || language[2] == '.')))
        for (unsigned i = 1; i < kLanguages; ++i)
            if ((language[0] | 0x20) == kMenuLanguages[i][0] && (language[1] | 0x20) == kMenuLanguages[i][1]) found = i;
    g_language.store(found, std::memory_order_relaxed);
}

std::string_view spoken() { return kMenuLanguages[g_language.load(std::memory_order_relaxed)]; }

const char* tr(const char* english) {
    const unsigned language = g_language.load(std::memory_order_relaxed);
    if (!language || !english) return english;
    const char* const* found = row(english);
    return found ? found[language] : english;
}

const char* label(const char* english) {
    const unsigned language = g_language.load(std::memory_order_relaxed);
    if (!english) return english;
    static std::unordered_map<std::string_view, std::string> made[kLanguages];  // (by the table's own texts, which stay)
    const std::string_view whole = english, said = whole.substr(0, whole.find("##"));
    const char* const* found = said.empty() ? nullptr : row(said);
    if (!found) return english;
    // Give English the same widget identity as the translations, including when the player changes language mid-menu.
    if (said.size() == whole.size()) {
        std::string& text = made[language][found[0]];
        if (text.empty()) text = std::string(found[language]) + "###" + found[0];
        return text.c_str();
    }
    // One label of several with the same text ("Add##reset"): a few, used at once by the widget.
    static std::string marked;
    marked = std::string(found[language]) + "###" + english;
    return marked.c_str();
}

std::string filled(const char* english, std::string_view first, std::string_view second) {
    std::string out;
    for (std::string_view rest = tr(english); !rest.empty();) {
        if (rest.starts_with("{0}") || rest.starts_with("{1}")) {
            out += rest[1] == '0' ? first : second;
            rest.remove_prefix(3);
        } else {
            out += rest.front();
            rest.remove_prefix(1);
        }
    }
    return out;
}

}  // namespace mkdd
