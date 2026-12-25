// Which of the computer's graphics cards draws (the settings' `gpu`): by name, as
// their order changes with a driver, a dock or a cable. No Vulkan here, so
// the tests need no card.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace qilin::host {

struct Card {
    std::string name;               // as its driver gives it
    std::array<uint8_t, 16> id{};   // its own (deviceUUID): two of one make have two
    int score = 0;                  // the better the higher; 0: it can't draw the game
    std::string label{};            // what the player chooses it by (label_cards)
};

// Two alike are "X" and "X (2)". One listed twice (its driver installed twice)
// is one card: both entries have its label.
inline void label_cards(std::vector<Card>& cards) {
    for (size_t i = 0; i < cards.size(); ++i) {
        Card& c = cards[i];
        c.label.clear();
        int alike = 1;
        for (size_t k = 0; k < i && c.label.empty(); ++k) {
            if (cards[k].name != c.name) continue;
            if (cards[k].id == c.id) c.label = cards[k].label;
            else if (cards[k].label == (alike == 1 ? c.name : c.name + " (" + std::to_string(alike) + ")")) ++alike;
        }
        if (c.label.empty()) c.label = alike == 1 ? c.name : c.name + " (" + std::to_string(alike) + ")";
    }
}

// The one labelled `wanted` where it can draw, else the best (of equals the
// first); -1: none can.
inline int choose_card(const std::vector<Card>& cards, std::string_view wanted) {
    int best = -1;
    for (const bool any : {false, true}) {
        if (!any && wanted.empty()) continue;
        for (size_t i = 0; i < cards.size(); ++i)
            if (cards[i].score > 0 && (any || cards[i].label == wanted) && (best < 0 || cards[i].score > cards[size_t(best)].score)) best = int(i);
        if (best >= 0) break;
    }
    return best;
}

}  // namespace qilin::host
