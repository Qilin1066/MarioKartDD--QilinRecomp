#pragma once

#include <string>
#include <string_view>

#include "imgui.h"
#include "kit_text.hpp"

namespace qilin::launcher {

// ImGui's resize callback keeps the string and its editable storage in sync.
inline bool player_path_input(std::string& path) {
    const auto resize = [](ImGuiInputTextCallbackData* data) {
        auto& text = *static_cast<std::string*>(data->UserData);
        text.resize(static_cast<std::size_t>(data->BufTextLen));
        data->Buf = text.data();
        return 0;
    };
    return ImGui::InputText("##path", path.data(), path.capacity() + 1,
                            ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_CallbackResize, resize, &path);
}

inline std::string_view pasted_path(std::string_view value) {
    value = trim(value);
    if (value.size() > 1 && (value.front() == '\'' || value.front() == '"') && value.back() == value.front())
        value = value.substr(1, value.size() - 2);
    return value;
}

inline bool scanned_copy_button(int index, const std::string& path) {
    ImGui::PushID(index);
    const bool selected = ImGui::SmallButton("Use this copy");
    ImGui::SameLine();
    ImGui::PushTextWrapPos();
    ImGui::TextUnformatted(path.c_str());
    ImGui::PopTextWrapPos();
    ImGui::PopID();
    return selected;
}

}  // namespace qilin::launcher
