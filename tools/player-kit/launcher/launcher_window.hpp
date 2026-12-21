#pragma once

#include <SDL3/SDL_error.h>
#include <SDL3/SDL_render.h>
#include <SDL3/SDL_video.h>

#include <expected>
#include <string>

namespace qilin::launcher {

struct LauncherWindow {
    SDL_Window* window;
    SDL_Renderer* renderer;
};

inline std::expected<LauncherWindow, std::string> create_launcher_window(int width, int height, SDL_WindowFlags flags) {
    const auto attempt = [&](SDL_WindowFlags extra, const char* driver) -> std::expected<LauncherWindow, std::string> {
        SDL_Window* window = SDL_CreateWindow("QilinRecomp", width, height, flags | extra | SDL_WINDOW_RESIZABLE);
        if (!window) return std::unexpected(std::string(SDL_GetError()));
        if (SDL_Renderer* renderer = SDL_CreateRenderer(window, driver)) return LauncherWindow{window, renderer};
        const std::string error = SDL_GetError();
        SDL_DestroyWindow(window);
        return std::unexpected(error);
    };
    const auto preferred = attempt(SDL_WINDOW_VULKAN, nullptr);
    if (preferred) return preferred;
    // A Vulkan window can be created even when its renderer cannot. A
    // fresh ordinary window with an explicit software driver can still draw
    // the UI when SDL_RENDER_DRIVER points to an unavailable driver.
    const auto fallback = attempt(0, "software");
    if (fallback) return fallback;
    return std::unexpected("The Vulkan window could not start (" + preferred.error() +
                           "). The software window could not start (" + fallback.error() + ").");
}

}  // namespace qilin::launcher
