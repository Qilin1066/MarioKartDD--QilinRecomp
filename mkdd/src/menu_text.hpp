// The menu's and banners' texts in the player's language: German, French, Spanish, Italian, Dutch and
// Portuguese beside English (menu_phrases.inc). A text without a line there stays as it is.
#pragma once

#include <string>
#include <string_view>

#if defined(__GNUC__) || defined(__clang__)
#define MKDD_SAME_PLACES __attribute__((format_arg(1)))  // (a format's translation has its places: menu_text_test.py)
#else
#define MKDD_SAME_PLACES
#endif

namespace mkdd {

inline constexpr const char* kMenuLanguages[] = {"en", "de", "fr", "es", "it", "nl", "pt"};
inline constexpr const char* kMenuLanguageNames[] = {"English", "Deutsch", "Français", "Español", "Italiano", "Nederlands", "Português"};

// The language spoken from now on: a system's name for it ("de", "de_AT", "pt-BR"); English for others.
void speak(std::string_view language);
std::string_view spoken();

// The text in that language, for any thread. (Costs English nothing: one read.)
const char* tr(const char* english) MKDD_SAME_PLACES;
// A widget's label: its identity stays the English one, so the menu's state outlives a change of language.
// The menu's thread only.
const char* label(const char* english);
// The same with {0} and {1} filled in.
std::string filled(const char* english, std::string_view first, std::string_view second = {});
// A reason another part gave, its numbers and names already in it ("UDP port 26510 can't be used: ..."), in that
// language; one it doesn't know stays as it is.
std::string reason(std::string_view english);

}  // namespace mkdd
