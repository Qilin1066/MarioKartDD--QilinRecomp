// Dear ImGui's widgets with their words in the player's language (menu_text.hpp), for menu.cpp alone. What has
// no line in the table (a device's or file's name) shows as it is.
#pragma once

#include <algorithm>
#include <cfloat>
#include <cstdarg>
#include <cstring>
#include <string>
#include <vector>

#include <imgui.h>
#include <imgui_internal.h>

#include "menu_text.hpp"

namespace mkdd::ui {

// Played by touch: every button as tall as a finger needs it (menu.cpp, scale_style).
inline bool g_fingers = false;

// A widget `width` wide that was to stand beside the one before it goes to the next line where it doesn't fit: past the
// window's edge it was out of reach. (Not in a window that takes its size from what is in it.)
inline void flow(float width) {
    const ImGuiWindow* w = ImGui::GetCurrentWindow();
    if (w->DC.IsSameLine && !(w->Flags & ImGuiWindowFlags_AlwaysAutoResize) && width > ImGui::GetContentRegionAvail().x) ImGui::NewLine();
}
inline float shown_width(const char* made) { return ImGui::CalcTextSize(made, nullptr, true).x; }
// A label's identity without its words, for a widget whose words stand elsewhere.
inline const char* unworded(const char* made) {
    static std::string id;
    const char* mark = std::strstr(made, "##");
    id = std::string("###") + (mark ? mark + std::strspn(mark, "#") : made);
    return id.c_str();
}
// The label of a slider, list or text box, which stands to its right: above it instead, and the widget the whole width,
// where the words would run past the window's edge.
inline const char* beside(const char* text) {
    const char* made = label(text);
    const float words = shown_width(made);
    if (words <= 0 || ImGui::CalcItemWidth() + ImGui::GetStyle().ItemInnerSpacing.x + words <= ImGui::GetContentRegionAvail().x) return made;
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextUnformatted(made, ImGui::FindRenderedTextEnd(made));
    ImGui::PopTextWrapPos();
    ImGui::SetNextItemWidth(-FLT_MIN);
    return unworded(made);
}

// A button already worded.
inline bool plain_button(const char* made, bool small) {
    flow(shown_width(made) + 2 * ImGui::GetStyle().FramePadding.x);
    return small && !g_fingers ? ImGui::SmallButton(made) : ImGui::Button(made);
}
inline bool Button(const char* text) { return plain_button(label(text), false); }
inline bool SmallButton(const char* text) { return plain_button(label(text), true); }
inline bool Checkbox(const char* text, bool* on) {
    const char* made = label(text);
    const float box = ImGui::GetFrameHeight() + ImGui::GetStyle().ItemInnerSpacing.x, words = shown_width(made);
    flow(box + words);
    if (box + words <= ImGui::GetContentRegionAvail().x || ImGui::GetCurrentWindow()->Flags & ImGuiWindowFlags_AlwaysAutoResize) return ImGui::Checkbox(made, on);
    // Too long for one line: the words wrapped beside the box, and pressed like it.
    bool changed = ImGui::Checkbox(unworded(made), on);
    ImGui::SameLine(0.0f, ImGui::GetStyle().ItemInnerSpacing.x);
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextUnformatted(made, ImGui::FindRenderedTextEnd(made));
    ImGui::PopTextWrapPos();
    if (ImGui::IsItemClicked()) *on = !*on, changed = true;
    return changed;
}
inline bool RadioButton(const char* text, bool on) {
    const char* made = label(text);
    flow(ImGui::GetFrameHeight() + ImGui::GetStyle().ItemInnerSpacing.x + shown_width(made));
    return ImGui::RadioButton(made, on);
}
inline bool RadioButton(const char* text, int* value, int of) {
    const bool pressed = RadioButton(text, *value == of);
    if (pressed) *value = of;
    return pressed;
}
// A question's text, wrapped within the screen (its window takes its size from it).
inline void Question(const char* text) {
    ImGui::PushTextWrapPos(std::min(ImGui::GetFontSize() * 36.0f, ImGui::GetIO().DisplaySize.x * 0.85f));
    ImGui::TextUnformatted(tr(text));
    ImGui::PopTextWrapPos();
}
inline void SeparatorText(const char* text) { ImGui::SeparatorText(label(text)); }
inline void TextUnformatted(const char* text) { ImGui::TextUnformatted(tr(text)); }
inline ImVec2 CalcTextSize(const char* text) { return ImGui::CalcTextSize(tr(text)); }
inline bool SliderInt(const char* text, int* v, int lo, int hi, const char* format, ImGuiSliderFlags flags) {
    return ImGui::SliderInt(beside(text), v, lo, hi, format, flags);
}
inline bool SliderFloat(const char* text, float* v, float lo, float hi, const char* format, ImGuiSliderFlags flags) {
    return ImGui::SliderFloat(beside(text), v, lo, hi, tr(format), flags);
}
inline bool Combo(const char* text, int* current, const char* const items[], int count) {
    bool changed = false;
    if (ImGui::BeginCombo(beside(text), *current >= 0 && *current < count ? tr(items[*current]) : "")) {
        for (int i = 0; i < count; ++i) {
            if (ImGui::Selectable(label(items[i]), i == *current) && i != *current) *current = i, changed = true;
            if (i == *current) ImGui::SetItemDefaultFocus();
        }
        ImGui::EndCombo();
    }
    return changed;
}
inline bool BeginCombo(const char* text, const char* preview) { return ImGui::BeginCombo(beside(text), tr(preview)); }
inline bool Selectable(const char* text, bool chosen) { return ImGui::Selectable(label(text), chosen); }
inline bool InputText(const char* text, char* buffer, size_t size) { return ImGui::InputText(beside(text), buffer, size); }
inline bool InputInt(const char* text, int* v, int step, int fast) { return ImGui::InputInt(beside(text), v, step, fast); }
inline void TableSetupColumn(const char* text, ImGuiTableColumnFlags flags, float width) { ImGui::TableSetupColumn(label(text), flags, width); }
inline void OpenPopup(const char* text) { ImGui::OpenPopup(label(text)); }
inline bool IsPopupOpen(const char* text) { return ImGui::IsPopupOpen(label(text)); }
inline bool BeginPopupModal(const char* text, bool* open, ImGuiWindowFlags flags) {
    if (!ImGui::BeginPopupModal(label(text), open, flags)) return false;
    ImGui::SetNavCursorVisible(true);  // (the first answer is highlighted whatever opened it: a hidden highlight takes no key and no button)
    return true;
}
inline bool BeginTabItem(const char* text, ImGuiTabItemFlags flags) { return ImGui::BeginTabItem(label(text), nullptr, flags); }
inline bool InputInt2(const char* text, int (&v)[2]) { return ImGui::InputInt2(label(text), v); }
inline bool TreeNode(const char* text) { return ImGui::TreeNode(label(text)); }

inline void SetTooltip(const char* text) { ImGui::SetTooltip("%s", tr(text)); }

inline void Text(const char* format, ...) IM_FMTARGS(1);
inline void TextWrapped(const char* format, ...) IM_FMTARGS(1);
inline void TextDisabled(const char* format, ...) IM_FMTARGS(1);
inline void TextColored(const ImVec4& colour, const char* format, ...) IM_FMTARGS(2);
inline bool TreeNode(const char* id, const char* format, ...) IM_FMTARGS(2);

inline void Text(const char* format, ...) {
    va_list args;
    va_start(args, format);
    ImGui::TextV(tr(format), args);
    va_end(args);
}
inline void TextWrapped(const char* format, ...) {
    va_list args;
    va_start(args, format);
    ImGui::TextWrappedV(tr(format), args);
    va_end(args);
}
inline void TextColored(const ImVec4& colour, const char* format, ...) {
    va_list args;
    va_start(args, format);
    ImGui::PushStyleColor(ImGuiCol_Text, colour);
    ImGui::TextWrappedV(tr(format), args);
    ImGui::PopStyleColor();
    va_end(args);
}
// Explanations: wrapped in the room there is (they ran past the edge of a phone's or handheld's screen, and other
// languages are longer), on a line of their own where little is left beside the widget before them.
inline void TextDisabled(const char* format, ...) {
    va_list args;
    va_start(args, format);
    if (ImGui::GetContentRegionAvail().x < 14.0f * ImGui::GetFontSize() &&
        ImGui::GetCursorPosX() > ImGui::GetCursorStartPos().x + 1.0f && ImGui::TableGetColumnCount() == 0)
        ImGui::NewLine();
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyle().Colors[ImGuiCol_TextDisabled]);
    ImGui::TextWrappedV(tr(format), args);
    ImGui::PopStyleColor();
    va_end(args);
}
inline bool TreeNode(const char* id, const char* format, ...) {
    va_list args;
    va_start(args, format);
    const bool open = ImGui::TreeNodeV(id, tr(format), args);
    va_end(args);
    return open;
}

}  // namespace mkdd::ui
