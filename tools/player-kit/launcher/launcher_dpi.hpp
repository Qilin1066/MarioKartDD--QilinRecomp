#pragma once

#include <algorithm>
#include <cmath>
#include <limits>

#include "imgui.h"

namespace qilin::launcher {

// SDL's window display scale is relative to pixels. ImGui lays out the
// controls in window coordinates and already handles framebuffer density.
inline float launcher_logical_scale(float display_scale, float pixel_density, float fallback) {
    if (!std::isfinite(pixel_density) || pixel_density <= 0.0f) return fallback;
    const float logical = display_scale / pixel_density;
    return std::isfinite(logical) && logical > 0.5f ? logical : fallback;
}

inline void apply_launcher_scale(ImGuiStyle& style, const ImGuiStyle& unscaled, float logical) {
    style = unscaled;
    style.ScaleAllSizes(logical);
    style.FontScaleDpi = logical;
}

struct LauncherExtent {
    int width;
    int height;
};

inline LauncherExtent launcher_extent(int width, int height, float scale, LauncherExtent work_area) {
    const double factor = std::isfinite(scale) && scale > 0.0f ? scale : 1.0;
    const auto axis = [factor](int nominal, int available) {
        // Leave room for the window frame and title bar on a small work area.
        const int limit = available > 0 ? available - available / 10 : std::numeric_limits<int>::max();
        return static_cast<int>(std::clamp(nominal * factor, 1.0, static_cast<double>(limit)));
    };
    return {axis(width, work_area.width), axis(height, work_area.height)};
}

}  // namespace qilin::launcher
