// What a player on a phone reads as the game stops by itself (main.cpp's message box): what failed in plain words, what to
// do, how to send the log, and last the line the log has, for the report. In the language the menu speaks. It was the log's
// English line alone, "Vulkan: vkCreateGraphicsPipelines failed with an unknown result (-13)".
#pragma once

#include <string>
#include <string_view>

#include "menu_text.hpp"

namespace mkdd {

enum class StopKind { graphics_lost, graphics, memory, other };
inline StopKind stop_kind(std::string_view message) {
    const auto has = [&](std::string_view part) { return message.find(part) != std::string_view::npos; };
    if (has("out of memory") || has("OUT_OF_HOST_MEMORY") || has("OUT_OF_DEVICE_MEMORY")) return StopKind::memory;
    if (has("VK_ERROR_DEVICE_LOST") || has("graphics driver has hung")) return StopKind::graphics_lost;
    return has("Vulkan") || has("no GPU here") || has("the window's") ? StopKind::graphics : StopKind::other;
}
inline std::string stop_text(std::string_view message) {
    std::string text;
    switch (stop_kind(message)) {
    case StopKind::graphics_lost:
        text = tr("The game had to stop: this device's graphics driver stopped working.");
        text += std::string("\n\n") + tr("Open the game again. A lower render resolution in its settings can help, and so can an update of the system.");
        break;
    case StopKind::graphics:
        text = tr("The game had to stop: this device's graphics driver refused something the game needs.");
        text += std::string("\n\n") + tr("Open the game again: after a start that failed it asks less of the driver.");
        break;
    case StopKind::memory:
        text = tr("The game had to stop: this device ran out of memory.");
        text += std::string("\n\n") + tr("Close your other apps, or set a lower render resolution in the game's settings, then play again.");
        break;
    case StopKind::other: text = tr("The game had to stop because of an error."); break;
    }
    text += std::string("\n\n") + tr("To report it: before you play again, tap \"Save troubleshooting log\" on the app's first screen and send the file with your report.");
    return text + "\n\n" + std::string(message);
}

}  // namespace mkdd
