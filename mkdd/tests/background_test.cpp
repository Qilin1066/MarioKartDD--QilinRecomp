// What an app sent to the background does with its game (background.hpp), against a made-up game that
// saves, parks and stops.
#include <cstdint>
#include <cstdio>
#include <string>
#include <utility>

#include "background.hpp"
#include "banner.hpp"

namespace {
int failures = 0;
void check(bool ok, const char* what) {
    std::printf("%s %s\n", ok ? "ok" : "FAIL", what);
    if (!ok) ++failures;
}

// Looked at every 10 ms, as the main loop does. The game parks 20 ms after it is asked, and its save goes
// on only while it runs.
struct World {
    mkdd::Background background;
    uint64_t ms = 5000;
    int64_t save_left = 0;  // ms of the game's time
    bool away = false, menu = false, asked = false, parks = true;
    uint64_t asked_at = 0;
    std::string did;  // each act as it came

    bool parked() const { return menu || (asked && parks && ms - asked_at >= 20); }
    void pass() {
        const bool running = !parked();
        const mkdd::Background::Act a = background.look({away, save_left > 0, !running, ms});
        const auto say = [&](bool on, const char* what) {
            if (on) did += (did.empty() ? "" : " ") + std::string(what);
        };
        say(a.enter, "enter"), say(a.go_on, "go-on"), say(a.park, "park"), say(a.finish, "finish"), say(a.over, "over"), say(a.back, "back"),
            say(a.dropped, "dropped");
        if (a.park) asked = true, asked_at = ms;
        if (a.finish) save_left = 0;  // (card_finish_now)
        if (a.back) asked = false;
        if (running && !asked && save_left > 0) save_left -= 10;
        ms += 10;
    }
    void run(uint64_t n) {
        for (const uint64_t end = ms + n; ms < end;) pass();
    }
    std::string take() { return std::exchange(did, {}); }
};
}  // namespace

int main() {
    {
        mkdd::Banner banner;
        banner.say("Saving settings", 100, 10);
        banner.enqueue("Screenshot saved");
        banner.enqueue("Report couldn't be saved");
        check(!banner.show_next(105, 10) && std::string(banner.note(105)) == "Saving settings",
              "file completion notices wait for the visible notice");
        check(banner.show_next(110, 10) && std::string(banner.note(110)) == "Screenshot saved" &&
                  !banner.show_next(115, 10) && banner.show_next(120, 10) &&
                  std::string(banner.note(120)) == "Report couldn't be saved",
              "multiple file results are shown in order, including failures");
    }
    {
        using Pause = mkdd::SoundPause;
        Pause sound;
        std::string applied;
        const auto sync = [&] { sound.sync([&](bool paused) { applied += paused ? "pause " : "resume "; }); };
        sound.set(Pause::menu, true);
        sync();
        sound.set(Pause::focus, true);
        sound.set(Pause::menu, false);
        sync();
        sound.set(Pause::background, true);
        sound.set(Pause::graphics, true);
        sync();
        sound.set(Pause::focus, false);
        sound.set(Pause::graphics, false);
        sync();
        check(applied == "pause ", "changing or clearing overlapping pause reasons keeps the device paused");
        sound.set(Pause::background, false);
        sync();
        check(applied == "pause resume ", "the device resumes once the last reason clears");
        sound.set(Pause::shutdown, true);
        sound.set(Pause::menu, false);
        sync();
        check(applied == "pause resume pause ", "menu activity cannot unpause the device during shutdown");
    }
    {
        World w;
        w.run(100);
        check(w.take().empty() && !w.background.going_on(), "in front: nothing to do");
        w.away = true, w.pass();
        check(w.take() == "enter park" && !w.background.going_on(), "no save under way: the game is asked to park at once");
        w.run(5000);
        check(w.take() == "finish over", "and once it has, its files are written, once");
        w.away = false, w.run(100);
        check(w.take() == "back", "in front again it goes on, with every picture it had");
    }
    {
        World w;
        w.save_left = 800;
        w.away = true, w.pass();
        check(w.take() == "enter go-on" && w.background.going_on(), "a save under way: the game goes on");
        w.run(700);
        check(w.take().empty() && w.background.going_on(), "until the save's end");
        w.run(200);
        check(w.take() == "park finish over" && w.save_left <= 0 && !w.background.going_on(), "and then parks");
        w.away = false, w.pass();
        check(w.take() == "back dropped", "in front again, the frames dropped are told of");
        w.away = true, w.pass(), w.away = false, w.pass();
        check(w.take() == "enter park back", "and not a second time");
    }
    {
        World w;
        w.save_left = 60'000;
        const uint64_t from = w.ms;
        w.away = true;
        while (w.background.going_on() || w.ms == from) w.pass();
        check(w.ms - from >= mkdd::Background::kMostMs && w.ms - from <= mkdd::Background::kMostMs + 20 && w.take() == "enter go-on park",
              "a save longer than the limit: parked at the limit");
        w.run(100);
        check(w.take() == "finish over" && w.save_left == 0, "and what is under way is made whole there");
    }
    {
        World w;
        w.save_left = 2000;
        w.away = true, w.run(500), w.away = false, w.run(100);
        check(w.take() == "enter go-on back dropped" && !w.asked && w.save_left > 0, "back in the middle of the save: it was never parked and goes on");
        w.away = true, w.run(1000);
        check(w.take() == "enter go-on" && w.background.going_on(), "left once more: the whole time again");
    }
    {
        World w;
        w.menu = true, w.save_left = 500;
        w.away = true, w.pass();
        check(w.take() == "enter park finish over" && w.save_left == 0, "the menu open, the game parked in mid-save: the change under way is made at once");
        w.away = false, w.pass();
        check(w.take() == "back", "and nothing was dropped");
    }
    {
        World w;
        w.save_left = 500;
        w.away = true, w.run(100), w.menu = true, w.run(50);
        check(w.take() == "enter go-on park finish over", "the menu's own pause comes while the save goes on: no wait for a game that stands still");
    }
    {
        World w;
        w.parks = false;
        w.away = true, w.run(mkdd::Background::kParkMs + 100);
        check(w.take() == "enter park over", "a game that doesn't park isn't waited for");
        w.parks = true, w.run(100);
        check(w.take() == "finish", "though its files are written if it does later");
    }
    {
        World w;
        w.save_left = 60'000;
        w.away = true, w.run(100), w.ms += 3'600'000, w.pass();
        check(w.take() == "enter go-on park", "stopped by the system for an hour meanwhile: the time is up");
    }
    {
        mkdd::Banner b;
        check(!b.any(0), "nothing said, nothing shown");
        b.say("the save wasn't written", 1000, 20'000), b.pause("paused");
        check(std::string(b.note(5000)) == "the save wasn't written" && std::string(b.paused()) == "paused", "a pause beside another word, which stays");
        b.pause("");
        check(std::string(b.note(5000)) == "the save wasn't written" && !*b.paused() && b.any(5000), "the game goes on: the word is still there");
        check(!b.any(21'000), "... for its time");
        b.pause("paused");
        check(b.any(uint64_t{1} << 50), "a pause is said for as long as it lasts");
    }
    std::printf("%s\n", failures ? "FAILED" : "all passed");
    return failures ? 1 : 0;
}
