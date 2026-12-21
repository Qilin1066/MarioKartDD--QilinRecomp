#pragma once

#include <filesystem>
#include <initializer_list>
#include <string>
#include <vector>

#include "imgui.h"
#include "kit.hpp"
#include "platform.hpp"

namespace qilin::launcher {

inline constexpr float kLauncherFontSize = 19.0f;

inline ImFont* first_launcher_font(ImFontAtlas& atlas, const std::vector<std::string>& candidates, bool merge = false) {
    ImFontConfig config;
    config.Flags |= ImFontFlags_NoLoadError;
    config.MergeMode = merge;
    for (const auto& name : candidates) {
        const auto path = long_path(from_utf8(name));
        std::error_code ec;
        const auto size = std::filesystem::file_size(path, ec);
        if (ec || size <= 100) continue;  // ImGui requires a nonempty font file.
        if (auto* font = atlas.AddFontFromFileTTF(show(path).c_str(), kLauncherFontSize, &config)) return font;
    }
    return nullptr;
}

#if defined(_WIN32)
inline std::vector<std::string> windows_font_candidates(const std::vector<std::filesystem::path>& folders,
                                                         std::initializer_list<const char*> names) {
    std::vector<std::string> candidates;
    for (const auto& folder : folders)
        for (const char* filename : names) candidates.push_back(show(folder / filename));
    return candidates;
}

inline void merge_windows_font_fallbacks(ImFontAtlas& atlas, const std::vector<std::filesystem::path>& folders) {
    // The primary interface font remains first. ImGui uses these installed
    // fonts for characters it lacks, including names of the player's files.
    first_launcher_font(atlas, windows_font_candidates(folders, {"YuGothR.ttc", "meiryo.ttc"}), true);
    first_launcher_font(atlas, windows_font_candidates(folders, {"msyh.ttc", "mingliub.ttc"}), true);
    first_launcher_font(atlas, windows_font_candidates(folders, {"malgun.ttf", "gulim.ttc"}), true);
}
#endif

}  // namespace qilin::launcher
