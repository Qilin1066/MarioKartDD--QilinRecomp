// window_watch.hpp: the log's word on pictures that don't arrive, and how long a refusal is waited out;
// card_choice.hpp: which graphics card draws, and two alike told apart.
#include "qilin/host/card_choice.hpp"
#include "qilin/host/window_watch.hpp"

#include <cstdio>

namespace {
int failures = 0;
void check(bool ok, const char* what) {
    std::printf("%s %s\n", ok ? "ok" : "FAIL", what);
    if (!ok) ++failures;
}
}  // namespace

int main() {
    using namespace qilin::host;
    using namespace std::chrono_literals;
    const auto t0 = std::chrono::steady_clock::now();
    {
        const auto saved = keep_window_on_display({-500, 700}, -1280, 10, 1280, 730, 900, 550);
        check(saved.x == -900 && saved.y == 190, "a restored window is shifted inside the work area of a smaller left-hand display");
        const auto at = keep_window_on_display({20, 50}, 0, 32, 700, 500, 320, 240);
        check(at.x == 20 && at.y == 50, "an accessible saved position stays where it was");
        const auto tiny = keep_window_on_display({300, 450}, 0, 10, 200, 150, 320, 240);
        check(tiny.x == 0 && tiny.y == 10, "a work area smaller than the minimum keeps the top left of the window accessible");
    }
    {
        FailingFor f;
        bool counted = true;
        for (int i = 0; i <= 10; ++i) counted = counted && f.failed(t0 + i * 1s) == i * 1s;
        check(counted, "refused for ten seconds");
        check(f.failed(t0 + 1h) == 0s, "a break starts the time anew");
        f.failed(t0 + 1h + 1s);
        f.worked();
        check(f.failed(t0 + 1h + 2s) == 0s, "and so does one that worked");
    }
    {
        ShowWatch w;
        check(w.missed(t0, "a").empty() && w.missed(t0 + 2s, "a").empty(), "a short gap says nothing");
        check(w.shown(t0 + 2500ms).empty(), "nor its end");
        w.missed(t0 + 10s, "why");
        check(w.missed(t0 + 13s, "why") == "no picture has reached the window for 3 s: why", "three seconds are said, with why");
        check(w.missed(t0 + 14s, "why").empty(), "once");
        check(w.shown(t0 + 15s) == "pictures reach the window again, after 5.0 s", "and the end");
        w.idle();
        check(!w.remake(t0 + 60s), "nothing missing: the images aren't made again");
        w.missed(t0 + 100s, "b");
        check(!w.remake(t0 + 101s) && w.remake(t0 + 102s) && !w.remake(t0 + 105s) && w.remake(t0 + 106s), "made again after 2 s, then 4 s");
        std::string said;
        for (int i = 0; i < 25; ++i) said += w.made_again(t0 + 200s + i * 100ms, "c");
        check(said.find("20 times in 5 s") != std::string::npos && said.find("20 times", said.find("20 times") + 1) == std::string::npos,
              "images refused as soon as they are made: said once");
    }
    {
        std::vector<Card> cards(4);
        cards[0].name = "A", cards[0].score = 3;
        cards[1].name = "B", cards[1].id[0] = 1, cards[1].score = 4;
        cards[2].name = "B", cards[2].id[0] = 2, cards[2].score = 4;
        cards[3].name = "B", cards[3].id[0] = 1, cards[3].score = 4;
        label_cards(cards);
        check(cards[0].label == "A" && cards[1].label == "B" && cards[2].label == "B (2)" && cards[3].label == "B",
              "two cards alike have a label each, one listed twice a single one");
        check(choose_card(cards, "") == 1 && choose_card(cards, "A") == 0 && choose_card(cards, "B (2)") == 2, "the best one, or the one asked for");
        cards[2].score = 0;
        check(choose_card(cards, "B (2)") == 1 && choose_card(cards, "C") == 1, "one that can't draw, or isn't here: the best one");
        for (Card& card : cards) card.score = 0;
        check(choose_card(cards, "A") == -1, "none can draw: none");
    }
    return failures ? 1 : 0;
}
