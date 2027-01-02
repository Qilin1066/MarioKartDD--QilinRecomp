#include "menu_text.hpp"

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

}  // namespace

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
