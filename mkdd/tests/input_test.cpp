// The controller ports (mkdd/src/input.cpp): a player's bindings applied to
// a controller and the keyboard give the GameCube controller expected, the
// ports hold what is put in them, and scripts read and play back.
#include <array>
#include <chrono>
#include <clocale>
#include <cmath>
#include <cstdio>
#include <limits>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "input.hpp"
#include "driving.hpp"
#include "input_map.hpp"
#include "touch.hpp"
#include "lap_book.hpp"
#include "late_merge.hpp"
#include "qilin/host/rumble.hpp"
#include "settings.hpp"
#include "qilin/rt/options.hpp"

namespace {

int g_failures = 0;
void check(bool ok, const char* what) {
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) ++g_failures;
}

// A player's bindings with each key given a code: its place in `keys`.
mkdd::BoundControls bind_player(const mkdd::Player& p, std::vector<std::string>& keys) {
    mkdd::BoundControls b;
    for (unsigned c = 0; c < mkdd::kControlCount; ++c)
        for (const mkdd::Binding& in : p.controls[c]) {
            int code = -1;
            if (in.kind == mkdd::Binding::kKey) {
                code = int(keys.size());
                keys.push_back(in.key);
            }
            if (in.kind != mkdd::Binding::kPad) b.has_keys = true;
            b.controls[c].push_back({in.kind, in.pad, code});
        }
    return b;
}

}  // namespace

// The help with the driving (driving.hpp).
void test_driving() {
    namespace driving = mkdd::driving;
    namespace host = qilin::host;
    using mkdd::GcPad;
    const auto given = [](GcPad pad, bool race, uint32_t frame) { driving::apply(1, pad, race, frame); return pad; };
    driving::set_help(1, {true, 0, false, 0});
    check(given({true, 0, 0, 0, 0, 0, 0, 0}, true, 1).buttons == mkdd::kGcA && given({true, 0, 0, 0, 0, 0, 0, 0}, false, 2).buttons == 0,
          "a kart that accelerates by itself does so in a race, and A is the menus' own");
    check(given({true, mkdd::kGcB | mkdd::kGcA, 0, 0, 0, 0, 0, 0}, true, 3).buttons == mkdd::kGcB && given({true, mkdd::kGcZ, -40, 0, 0, 0, 0, 0}, true, 4).stick_x == -40,
          "B brakes, and the rest is as played");
    GcPad other{true, 0, 0, 0, 0, 0, 0, 0};
    driving::apply(0, other, true, 1);
    check(other.buttons == 0, "another player's kart waits for A");

    driving::set_help(1, {false, 200, true, 0});
    const GcPad full{true, 0, 100, 0, 0, 0, 0, 0}, back{true, 0, -100, 0, 0, 0, 0, 0};
    (void)given(GcPad{true, 0, 0, 0, 0, 0, 0, 0}, true, 99);  // (the game asks every frame)
    const int first = given(full, true, 100).stick_x, third = given(full, true, 102).stick_x;
    int last = 0;
    for (uint32_t f = 103; f < 115; ++f) last = given(full, true, f).stick_x;
    check(first >= 15 && first < 35 && third > first && third < 60 && last == 100, "a key turns the stick over a moment, and gets all the way");
    check(given(back, true, 115).stick_x > -35 && given(back, true, 115).stick_x < 0, "the other way starts at the middle");
    check(given(full, false, 200).stick_x == 100, "in a menu a key is all the way at once");
    driving::set_help(1, {false, 200, false, 0});
    check(given(full, true, 201).stick_x == 100, "a stick is never held back");

    // Tilted: gravity as the accelerometer reads it, 9.8 up; the left side down has it to the right.
    const auto leaned = [](float degrees, unsigned all) { const float a = degrees / 57.29578f; return driving::tilt_of(9.8f * std::sin(a), 9.8f * std::cos(a), 0, all); };
    check(leaned(0, 35) == 0 && leaned(1.5f, 35) == 0 && leaned(35, 35) == -1 && leaned(-35, 35) == 1 && leaned(-80, 35) == 1, "tilted left steers left, and flat is the middle");
    check(std::abs(leaned(-18.5f, 35) - 0.5f) < 0.02f && driving::tilt_of(9.8f * 0.5f, 0, 9.8f * 0.866f, 30) < -0.99f, "half way is half, and a wheel's hold is the same as flat");
    check(driving::tilt_of(30, 0, 0, 35) == 0 && driving::tilt_of(0, 0, 0, 35) == 0, "shaken or falling it steers nothing");
    driving::set_help(1, {false, 0, false, -0.5f});
    check(given({true, 0, 10, 0, 0, 0, 0, 0}, true, 300).stick_x == -58 && given({true, 0, 90, 0, 0, 0, 0, 0}, true, 301).stick_x == 90 && given({true, 0, 0, 0, 0, 0, 0, 0}, false, 302).stick_x == 0,
          "the tilt is a stick of its own in a race, the stick itself before it, and nothing in a menu");
    float at = 0;
    for (int i = 0; i < 20; ++i) at = driving::settled(at, 1.0f, 16'000'000);
    check(driving::settled(0, 1.0f, 16'000'000) < 0.6f && at > 0.99f && driving::settled(0.01f, 0, 16'000'000) == 0, "a tremble is evened out, and the middle is the middle");
    driving::set_help(1, {});

    // Who steers: a key or the D-pad, or a stick.
    mkdd::BoundControls b;
    b.controls[mkdd::kCtlStickLeft] = {{mkdd::Binding::kPad, host::kPadLSLeft, -1}, {mkdd::Binding::kKey, 0, 3}, {mkdd::Binding::kPad, host::kPadLeft, -1}};
    std::array<bool, 8> down{};
    mkdd::KeySource keys{down.data(), int(down.size())};
    host::PadState pad;
    pad.connected = true;
    const bool rest = driving::steered_by_keys(b, pad, keys);
    down[3] = true;
    const bool key = driving::steered_by_keys(b, pad, keys);
    pad.buttons = host::kPadLSLeft;
    const bool stick = driving::steered_by_keys(b, pad, keys);
    down[3] = false, pad.buttons = host::kPadLeft;
    check(!rest && key && !stick && driving::steered_by_keys(b, pad, keys), "a key or the D-pad steers gradually, a stick doesn't");

    // The opening film: Start in its first showing, then never again until the console starts anew.
    driving::OpeningSkip skip;
    const auto presses = [&](uint32_t application, uint32_t from, uint32_t fields) {
        int n = 0;
        for (uint32_t f = from; f < from + fields; ++f) n += skip.press(true, application, f);
        return n;
    };
    check(presses(4, 0, 300) == 0 && presses(12, 300, 60) > 0 && presses(5, 360, 100) == 0 && presses(12, 460, 600) == 0, "the opening film is passed by once, and seen when it comes again at the title");
    check(presses(4, 1060, 10) == 0 && presses(12, 1070, 60) > 0, "after the console's reset it is passed by again");
    driving::OpeningSkip off;
    check(!off.press(false, 12, 40) && !off.press(false, 12, 41), "unless it is to be seen");
}

// The lap times (lap_book.hpp): what of a race is told and kept, and the file read back.
void test_laps() {
    namespace laps = mkdd::laps;
    laps::Follow follow;
    laps::Seen s;
    s.course = 0x21, s.level = 2, s.laps = 3;
    check(follow.look(0, s).empty(), "nothing at the start");
    s.lap = 1, s.times = {31'250};
    auto first = follow.look(0, s);
    check(first.size() == 1 && first[0].lap == 1 && first[0].ms == 31'250 && follow.look(0, s).empty(), "a lap is told once");
    s.lap = 2, s.times = {31'250, 30'100};
    (void)follow.look(0, s);
    s.lap = 3, s.times = {31'250, 30'100, 29'900}, s.over = true, s.total = 91'250, s.place = 2;
    const auto end = follow.look(0, s);
    check(end.size() == 2 && end[0].lap == 3 && end[1].lap == 0 && end[1].ms == 91'250 && end[1].laps.size() == 3 && end[1].place == 2 && follow.look(0, s).empty(), "the last lap and the race, once");
    s = {.course = 0x21, .level = 2, .laps = 3};
    (void)follow.look(0, s);
    s.lap = 1, s.times = {30'000};
    check(follow.look(0, s).size() == 1, "a race started again is another");
    s.lap = 3, s.times = {30'000, 5'999'999, 5'999'999}, s.over = true, s.total = 5'999'999;
    check(follow.look(0, s).empty(), "laps nobody drove are none");
    laps::Follow late;
    s.lap = 2, s.over = false, s.times = {30'000, 30'000};
    check(late.look(0, s).empty(), "a race not seen from its start isn't kept");

    check(laps::time_text(91'250) == "1:31.250" && laps::time_read("1:31.250") == 91'250 && laps::time_read("0:05.007") == 5'007, "a time is written and read back");
    check(!laps::time_read("1:31.25") && !laps::time_read("1:61.250") && !laps::time_read("") && !laps::time_read("lap") && !laps::time_read("1:2:3.000"), "what isn't one is none");
    std::string text = "date,course,class,player,place,time,laps\r\n" + laps::line_of(end[1], "2027-01-02 13:05");
    check(text.ends_with("2027-01-02 13:05,Baby Park,150cc,1,2,1:31.250,0:31.250,0:30.100,0:29.900\n"), "a race is one line");
    text += "nonsense\n2027-01-02 14:00,Baby Park,150cc,1,1,1:30.000,0:30.000,0:30.000,0:30.000\n2027-01-02 14:00,Baby Park,Mirror,1,1,1:40.000,0:30.000,0:40.000,0:30.000";
    laps::Book book;
    book.read(text);
    check(book.best_lap(0x21, 2) == 29'900 && book.best_race(0x21, 2, 3) == 90'000 && book.best_race(0x21, 2, 7) == 0 && book.best_lap(0x21, 0) == 0, "the best of a course and class, not of the best race alone");
    const auto rows = book.rows();
    check(rows.size() == 2 && rows[0].races == 2 && rows[0].race == 90'000 && rows[1].level == 3 && rows[1].lap == 30'000, "a row for each course and class driven");
    for (unsigned id = 0; id < 0x50; ++id)
        if (*laps::course_name(id)) check(id >= 0x21 && id <= 0x33, "only the sixteen courses");
}

int main() {
    test_driving();
    test_laps();
    {
        mkdd::LetGo l;
        check(!l.look(true, 5), "nothing to let go: the game has all");
        l.ask();
        const bool held = l.look(true, 100) && l.look(true, 900), last = l.look(false, 950);
        check(held && last && !l.look(true, 960), "the press that closed the menu isn't the game's");
        l.ask();
        check(l.look(true, 1000) && l.look(true, 2400) && l.look(true, 2500) && !l.look(true, 2510), "a stick that never rests is played with after a moment");
        l.ask(), (void)l.look(true, 3000), l.ask();
        check(l.look(true, 9000) && l.waiting(), "the moment begins when the menu has closed");
        l.ask();
        check(l.look(true, 0) && l.waiting() && l.look(true, 1499) && l.waiting() &&
                  l.look(true, 1500) && !l.waiting(),
              "the release timeout can start at tick zero");
    }
    namespace host = qilin::host;
    using mkdd::GcPad;
    {
        host::RumbleOutput rumble;
        std::vector<uint16_t> sent;
        const auto send = [&](uint16_t low, uint16_t) { sent.push_back(low); return true; };
        rumble.update(90, 500, 500, send);
        rumble.preview(100, 900, send);
        rumble.update(101, 0, 0, send, true);
        rumble.update(599, 0, 0, send, true);
        check(sent == std::vector<uint16_t>{500, 900}, "menu polling lets the rumble test play for its full duration");
        rumble.update(600, 0, 0, send, true);
        check(sent == std::vector<uint16_t>{500, 900, 0}, "the menu stops the rumble test at its deadline");
        rumble.preview(700, 800, send);
        rumble.update(701, 0, 0, send);
        check(sent == std::vector<uint16_t>{500, 900, 0, 800, 0}, "leaving the menu or losing focus can cancel the rumble test immediately");
    }
    check(mkdd::wheel_held({true, 0, 64, 0}) && mkdd::wheel_held({true, -20}) &&
              mkdd::wheel_held({true, 0, 0, 0, false, true}) && !mkdd::wheel_held({true, 2, 3, 4}),
          "the menu release gate sees real wheel controls while ignoring resting hardware jitter");
    {
        const mkdd::Settings usual = mkdd::default_settings();
        std::vector<std::string> none;
        const auto play = [&](mkdd::PadShape shape, bool dpad, uint32_t buttons, float rt = 0) {
            mkdd::BoundControls b = bind_player(usual.players[1], none);
            mkdd::fit_controls(b, shape, dpad);
            host::PadState p;
            p.connected = true, p.buttons = buttons | (rt > 0.5f ? uint32_t(host::kPadRT) : 0u), p.rt = rt;
            uint8_t clicks = 0;
            return mkdd::map_gc_pad(b, p, {}, 15, 50, clicks);
        };
        const GcPad stickless = play({false, true, false}, false, host::kPadLeft);
        check(stickless.stick_x <= -100 && stickless.buttons == 0, "an arcade stick's lever steers");
        check(play({}, false, host::kPadLeft).buttons == mkdd::kGcLeft && play({}, true, host::kPadUp).stick_y >= 100, "a pad's own D-pad only when asked");
        const GcPad half = play({true, false, false}, false, host::kPadRB), item = play({true, false, false}, false, host::kPadLB);
        check((half.buttons & mkdd::kGcR) && half.r > 200 && item.buttons == mkdd::kGcZ, "a single Joy-Con drifts with its right shoulder button");
        {   // stick_range and stick_curve reach the game's stick; a wheel's own range stays.
            const auto steer = [&](float x, mkdd::StickFeel feel, bool wheel = false) {
                mkdd::BoundControls b = bind_player(usual.players[1], none);
                b.no_dead_zone = wheel;
                host::PadState p;
                p.connected = true, p.lx = x;
                uint8_t clicks = 0;
                return int(mkdd::map_gc_pad(b, p, {}, feel, 50, clicks).stick_x);
            };
            const int full = steer(1.0f, {15});
            check(steer(0.8f, {15}) < full && steer(0.8f, {15, 80}) == full, "a worn stick steers fully with a shorter range");
            check(steer(0.5f, {15, 100, 60}) < steer(0.5f, {15}) && steer(1.0f, {15, 100, 60}) == full, "the curve steers less near the middle, and as far at the edge");
            {
                mkdd::BoundControls b = bind_player(usual.players[1], none);
                b.controls[mkdd::kCtlGentle] = {{mkdd::Binding::kPad, host::kPadLB, -1}};
                host::PadState p;
                p.connected = true, p.lx = 1.0f, p.buttons = host::kPadLB;
                uint8_t clicks = 0;
                const int held = mkdd::map_gc_pad(b, p, {}, 15, 50, clicks).stick_x;
                check(held > full * 2 / 5 && held < full * 2 / 3, "with the half-way button held, the stick goes half as far");
            }
            check(steer(0.8f, {15, 80}, true) == steer(0.8f, {15}, true), "a wheel's range is its own");
        }
        const GcPad gas = play({true, true, true}, false, 0, 1.0f);
        check(gas.buttons == mkdd::kGcA && gas.r == 0, "a wheel's gas pedal accelerates");
        mkdd::Settings own = usual;
        own.players[1].controls[mkdd::kCtlZ] = {{mkdd::Binding::kPad, host::kPadLB, {}}};
        own.players[1].controls[mkdd::kCtlX] = {{mkdd::Binding::kPad, host::kPadRB, {}}};
        mkdd::BoundControls b = bind_player(own.players[1], none);
        mkdd::fit_controls(b, {true, false, false}, false);
        check(b.controls[mkdd::kCtlX].size() == 1 && b.controls[mkdd::kCtlR].size() == 1, "what the player bound stays");
    }
    const mkdd::Settings d = mkdd::default_settings();
    std::vector<std::string> names;
    const mkdd::BoundControls one = bind_player(d.players[0], names);
    std::vector<std::string> none;
    const mkdd::BoundControls two = bind_player(d.players[1], none);
    check(one.has_keys && !two.has_keys && none.empty(), "by default the keyboard plays the first port alone");

    std::set<std::string> down;
    mkdd::KeySource keys;
    const auto held_of = [](const std::vector<std::string>& all, const std::set<std::string>& which) {
        std::array<bool, 64> on{};
        for (size_t i = 0; i < all.size() && i < on.size(); ++i) on[i] = which.count(all[i]) != 0;
        return on;
    };
    std::array<bool, 64> codes{};
    keys.down = codes.data(), keys.count = int(codes.size());
    const auto map = [&](const mkdd::BoundControls& b, const host::PadState& pad, uint8_t* clicks = nullptr) {
        codes = held_of(names, down);
        uint8_t local = 0;
        return mkdd::map_gc_pad(b, pad, keys, d.stick_deadzone, d.trigger_threshold, clicks ? *clicks : local);
    };

    host::PadState rest;
    rest.connected = true;
    {
        const GcPad g = map(one, rest);
        check(g.buttons == 0 && g.stick_x == 0 && g.stick_y == 0 && g.c_x == 0 && g.c_y == 0 && g.l == 0 && g.r == 0,
              "a controller at rest: nothing held, both sticks at the centre");
    }
    {
        mkdd::TouchRace race;
        race.phase = mkdd::kDrivingRacePhase, race.mode = 2, race.counting = false;
        check(!mkdd::race_display_up(race), "while the cameras fly to the karts nothing of ours is over them");
        race.counting = true;
        check(mkdd::race_display_up(race), "once Lakitu counts down, it is");
    }
    {
        // A worn controller's stick rests off its centre: only that player's gets more room there.
        host::PadState worn = rest;
        worn.lx = 0.25f;
        mkdd::BoundControls more = one;
        more.more_dead_zone = 20;
        check(map(one, worn).stick_x > 0 && map(more, worn).stick_x == 0, "more dead zone for one player's worn stick");
        worn.lx = 1.0f;
        check(map(more, worn).stick_x == map(one, worn).stick_x, "and it still steers all the way");
    }
    {
        // The pad by position: an Xbox pad's A, X, B, Y are the GameCube's A, B, X, Y.
        host::PadState p = rest;
        p.buttons = host::kPadA;
        check(map(one, p).buttons == mkdd::kGcA, "pad A (bottom) is A");
        p.buttons = host::kPadX;
        check(map(one, p).buttons == mkdd::kGcB, "pad X (left) is B, as the GameCube's B is beside its A");
        p.buttons = host::kPadB;
        check(map(one, p).buttons == mkdd::kGcX, "pad B (right) is X");
        p.buttons = host::kPadY | host::kPadRB | host::kPadStart | host::kPadUp | host::kPadLeft;
        check(map(one, p).buttons == (mkdd::kGcY | mkdd::kGcZ | mkdd::kGcStart | mkdd::kGcUp | mkdd::kGcLeft),
              "Y, a shoulder button as Z, Start and the D-pad");
        p.buttons = host::kPadLB;
        check(map(one, p).buttons == mkdd::kGcZ, "the other shoulder button is Z too");
    }
    {
        // Sticks: nothing inside the dead zone; from its edge the console's own dead zone is already behind.
        host::PadState p = rest;
        p.lx = 0.10f;
        check(map(one, p).stick_x == 0, "inside the dead zone the stick is at the centre");
        p.lx = 0.16f;
        const GcPad just = map(one, p);
        check(just.stick_x > mkdd::kGcStickDead && just.stick_x <= mkdd::kGcStickDead + 2 && just.stick_y == 0,
              "just past it, just past the console's dead zone");
        p.lx = 1.0f;
        check(map(one, p).stick_x == mkdd::kGcStickFull && map(one, p).stick_y == 0, "the edge is full lock");
        p.lx = -1.0f, p.ly = 0;
        check(map(one, p).stick_x == -mkdd::kGcStickFull, "and the other way");
        p.lx = 0, p.ly = 0.575f;  // half way between the dead zone and the edge
        const GcPad half = map(one, p);
        check(half.stick_x == 0 && half.stick_y >= 56 && half.stick_y <= 59, "half the travel is half the range, up is positive");
        p.lx = 0.7071f, p.ly = -0.7071f;
        const GcPad diag = map(one, p);
        check(diag.stick_x == 71 && diag.stick_y == -71, "a diagonal at the edge keeps its direction");
        p = rest;
        p.rx = -1.0f;
        check(map(one, p).c_x == -mkdd::kGcStickFull && map(one, p).stick_x == 0, "the right stick is the C-stick");
    }
    {
        // Triggers: analogue, with the click past the threshold and its release 5 points lower.
        host::PadState p = rest;
        uint8_t clicks = 0;
        p.rt = 0.25f;
        GcPad g = map(one, p, &clicks);
        check(g.r > mkdd::kGcTriggerDead && g.r < 100 && !(g.buttons & mkdd::kGcR), "a trigger part way: analogue, no click");
        p.rt = 0.52f;
        g = map(one, p, &clicks);
        check((g.buttons & mkdd::kGcR) && clicks == 2, "past the threshold it clicks");
        p.rt = 0.47f;
        check((map(one, p, &clicks).buttons & mkdd::kGcR) != 0, "jitter under the threshold doesn't let go");
        p.rt = 0.40f;
        check(!(map(one, p, &clicks).buttons & mkdd::kGcR) && clicks == 0, "released below the hysteresis");
        p.rt = 0.47f;
        check(!(map(one, p, &clicks).buttons & mkdd::kGcR), "and jitter can't press it again");
        p.rt = 1.0f, p.lt = 1.0f;
        g = map(one, p, &clicks);
        check(g.r == mkdd::kGcTriggerFull && g.l == mkdd::kGcTriggerFull && (g.buttons & mkdd::kGcL) && (g.buttons & mkdd::kGcR),
              "both all the way: full, with their clicks");
    }
    {
        host::PadState p = rest;
        uint8_t clicks = 0;
        p.rt = 0.07f;
        const bool pressed = (mkdd::map_gc_pad(one, p, keys, d.stick_deadzone, 5, clicks).buttons & mkdd::kGcR) != 0;
        p.rt = 0.03f;
        const bool held = (mkdd::map_gc_pad(one, p, keys, d.stick_deadzone, 5, clicks).buttons & mkdd::kGcR) != 0;
        p.rt = 0.01f;
        const GcPad released = mkdd::map_gc_pad(one, p, keys, d.stick_deadzone, 5, clicks);
        check(pressed && held && !(released.buttons & mkdd::kGcR) && released.r == 0 && clicks == 0,
              "a GameCube trigger set to five percent releases at a drifting neutral position");
    }
    {
        // The keyboard: all or nothing.
        down = {"Left", "Up", "X", "Space"};
        const GcPad g = map(one, host::PadState{});
        check(g.buttons == (mkdd::kGcA | mkdd::kGcR) && g.r == mkdd::kGcTriggerFull, "keys: A, and R all the way with its click");
        check(g.stick_x == -71 && g.stick_y == 71, "two arrow keys: the stick's corner, at the edge's distance");
        down = {"Right"};
        check(map(one, host::PadState{}).stick_x == mkdd::kGcStickFull, "one arrow key: full lock");
        down = {"Left", "Right"};
        check(map(one, host::PadState{}).stick_x == 0, "opposite keys cancel");
        down = {"X"};
        check(map(two, host::PadState{}).buttons == 0, "the second port has no keys");
        host::PadState gone;  // not connected, with stale state
        gone.buttons = host::kPadA, gone.lx = 1.0f;
        down.clear();
        const GcPad off = map(one, gone);
        check(off.buttons == 0 && off.stick_x == 0, "a controller that isn't connected presses nothing");
    }
    {
        // A stick's direction or a trigger bound to a button, and a button bound to a stick.
        mkdd::Settings s = d;
        s.players[0].controls[mkdd::kCtlA] = {{mkdd::Binding::kPad, host::kPadRT, {}}};
        s.players[0].controls[mkdd::kCtlB] = {{mkdd::Binding::kPad, host::kPadRSUp, {}}};
        s.players[0].controls[mkdd::kCtlStickLeft] = {{mkdd::Binding::kPad, host::kPadLeft, {}}};
        s.players[0].controls[mkdd::kCtlX] = {{mkdd::Binding::kMouse, 0, {}}};
        std::vector<std::string> k;
        const mkdd::BoundControls b = bind_player(s.players[0], k);
        host::PadState p = rest;
        p.buttons = host::kPadRT | host::kPadRSUp | host::kPadLeft;  // as the display reports them past their thresholds
        keys.mouse = true;
        const GcPad g = map(b, p);
        keys.mouse = false;
        check((g.buttons & (mkdd::kGcA | mkdd::kGcB | mkdd::kGcX)) == (mkdd::kGcA | mkdd::kGcB | mkdd::kGcX),
              "a trigger, a stick's direction and the mouse each press a button");
        check(g.stick_x == -mkdd::kGcStickFull, "a D-pad button on the stick is full lock");
    }
    {
        // The ports.
        check(!mkdd::gc_pad(0).connected && !mkdd::gc_pad(3).connected, "before anything is set every port is empty");
        GcPad g{};
        g.connected = true, g.buttons = mkdd::kGcStart | mkdd::kGcLeft, g.stick_x = -128, g.stick_y = 127, g.c_x = -1, g.c_y = 5, g.l = 255, g.r = 1;
        mkdd::set_gc_pad(2, g);
        const GcPad r = mkdd::gc_pad(2);
        check(r.connected && r.buttons == g.buttons && r.stick_x == -128 && r.stick_y == 127 && r.c_x == -1 && r.c_y == 5 && r.l == 255 && r.r == 1,
              "a port reads back what was put in it, to the last bit");
        check(!mkdd::gc_pad(1).connected && !mkdd::gc_pad(-1).connected && !mkdd::gc_pad(4).connected, "the others, and ports there aren't, are empty");
        mkdd::gc_rumble(2, true);
        mkdd::gc_rumble(7, true);
        check(mkdd::gc_rumble_wanted(2) && !mkdd::gc_rumble_wanted(0) && !mkdd::gc_rumble_wanted(7), "rumble is per port");
        mkdd::gc_rumble(2, false);
        check(!mkdd::gc_rumble_wanted(2), "and stops");
        mkdd::gc_rumble(2, true);
        mkdd::gc_rumble(2, false);
        check(mkdd::gc_rumble_wanted(2) && mkdd::gc_rumble_wanted(2), "a knock over before the first look is felt all the same");
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
        check(!mkdd::gc_rumble_wanted(2), "for a frame, no longer");
    }
    {
        constexpr int port = 3;
        GcPad rest_pad{};
        rest_pad.connected = true;
        GcPad press = rest_pad;
        press.buttons = mkdd::kGcA | mkdd::kGcR;
        press.r = 127;
        mkdd::set_gc_pad(port, rest_pad, &rest_pad);
        mkdd::set_gc_pad(port, press, &press);
        rest_pad.stick_x = -42;
        mkdd::set_gc_pad(port, rest_pad, &rest_pad);
        check(mkdd::gc_pad(port).buttons == 0, "the non-consuming snapshot keeps the current button levels");
        const GcPad tap = mkdd::consume_gc_pad(port);
        check(tap.buttons == press.buttons && tap.r == 127 && tap.stick_x == -42,
              "the guest sees an earlier physical tap with its trigger pressure and the latest steering");
        const GcPad quiet = mkdd::consume_gc_pad(port);
        check(quiet.buttons == 0 && quiet.r == 0 && quiet.stick_x == -42, "a buffered tap is consumed exactly once");

        mkdd::set_gc_pad(port, press, &press);
        check(mkdd::consume_gc_pad(port).buttons == press.buttons, "a physical button held at the guest read is visible");
        mkdd::set_gc_pad(port, press, &press);
        mkdd::set_gc_pad(port, rest_pad, &rest_pad);
        check(mkdd::consume_gc_pad(port).buttons == 0, "a held button does not create another buffered press at each poll");

        mkdd::set_gc_pad(port, press, &press);
        mkdd::set_gc_pad(port, rest_pad);
        check(mkdd::consume_gc_pad(port).buttons == 0, "blocking gameplay input discards a pending tap");
        mkdd::set_gc_pad(port, press, &rest_pad);
        mkdd::set_gc_pad(port, rest_pad, &rest_pad);
        check(mkdd::consume_gc_pad(port).buttons == 0, "a simulated input pulse follows its own schedule");
        mkdd::set_gc_pad(port, press, &press);
        mkdd::set_gc_pad(port, GcPad{});
        const GcPad missing = mkdd::consume_gc_pad(port);
        check(!missing.connected && !missing.buttons, "an unplugged controller leaves no pending press");
    }
    {
        // Scripts.
        std::vector<mkdd::ScriptStep> script;
        std::string e;
        check(mkdd::parse_input_script("Start@12,A@14.5,Stick:-100:50@20+3,R@20+3,C:0:-128@1,LT:200@2+0.5", script, e) && script.size() == 6,
              "a script reads");
        const auto at = [&](double now) {
            GcPad g{};
            mkdd::apply_input_script(script, now, g);
            return g;
        };
        const std::string saved_locale = std::setlocale(LC_NUMERIC, nullptr);
        for (const char* locale : {"German_Germany.1252", "de_DE.UTF-8", "de_DE.utf8", "fr_FR.UTF-8"}) {
            if (!std::setlocale(LC_NUMERIC, locale) || std::string(std::localeconv()->decimal_point) != ",") continue;
            std::vector<mkdd::ScriptStep> localized;
            check(mkdd::parse_input_script("A@1.25+0.5,B@2.5", localized, e) && localized.size() == 2 &&
                  localized.front().at == 1.25 && localized.front().duration == 0.5 && localized.back().at == 2.5,
                  "input scripts keep decimal points and comma separators in a decimal-comma locale");
            check(qilin::rt::parse_finite_real(" +2.5 ") == 2.5 && !qilin::rt::parse_finite_real("2,5"),
                  "numeric runtime options use decimal points regardless of locale");
            break;
        }
        std::setlocale(LC_NUMERIC, saved_locale.c_str());
        check(at(11.9).buttons == 0 && at(12.0).buttons == mkdd::kGcStart && at(12.19).buttons == mkdd::kGcStart && at(12.2).buttons == 0,
              "a press lasts a fifth of a second from its time");
        const GcPad drift = at(21.0);
        check(drift.stick_x == -100 && drift.stick_y == 50 && (drift.buttons & mkdd::kGcR) && drift.r == 255 && at(23.0).stick_x == 0,
              "a stick and a trigger held for a duration");
        check(at(1.1).c_y == -128 && at(2.2).l == 200 && !(at(2.2).buttons & mkdd::kGcL), "the C-stick, and a trigger without its click");
        check(mkdd::parse_input_script("L@2+1,LT:70@2+2,RT:90@2+2,R@2+1", script, e),
              "overlapping analogue pulls and clicks parse");
        const GcPad overlap = at(2.5);
        check(overlap.l == 255 && overlap.r == 255 &&
                  (overlap.buttons & (mkdd::kGcL | mkdd::kGcR)) == (mkdd::kGcL | mkdd::kGcR),
              "scripted trigger clicks take priority over overlapping pulls in either order");
        const GcPad partial = at(3.5);
        check(partial.l == 70 && partial.r == 90 && partial.buttons == 0,
              "the partial pull resumes when the overlapping click ends");
        GcPad live{};
        live.buttons = mkdd::kGcL;
        live.l = 180;
        mkdd::apply_input_script(script, 3.5, live);
        check(live.l == 70 && live.buttons == mkdd::kGcL,
              "an analogue-only script can still override live trigger travel");
        check(mkdd::parse_input_script("A@5", script, e), "install an existing script");
        check(!mkdd::parse_input_script("B@2,invalid", script, e) && script.size() == 1 &&
              at(5).buttons == mkdd::kGcA && at(2).buttons == 0,
              "a malformed replacement keeps the installed script");
        const std::string embedded_nul("B@2\0garbage", 11);
        check(!mkdd::parse_input_script(embedded_nul, script, e) && at(5).buttons == mkdd::kGcA,
              "numeric fields cannot hide trailing bytes after a NUL");
        check(at(std::numeric_limits<double>::quiet_NaN()).buttons == 0,
              "an invalid clock sample cannot activate scripted input");

        check(!mkdd::parse_input_script("A@1e20+0.01", script, e),
              "a press whose end rounds to its start is rejected");
        check(mkdd::parse_input_script("A@1e16+4", script, e) && script.size() == 1,
              "a large start time still accepts a representable press");
        check(mkdd::parse_input_script("", script, e) && script.empty(), "an empty script is no presses");
        check(mkdd::parse_input_script("\xEF\xBB\xBF  A + R@1 # start, no extra step\r\n C:24:-50@2\n", script, e) &&
                  script.size() == 2 && at(1.1).buttons == (mkdd::kGcA | mkdd::kGcR) && at(2.1).c_y == -50,
              "a script file can include a BOM, comments, newlines and simultaneous buttons");
        check(!mkdd::parse_input_script("A++R@1", script, e), "an empty chord member is rejected");
        check(!mkdd::parse_input_script("Jump@3", script, e) && e.find("isn't a button") != std::string::npos, "an unknown button is named");
        check(!mkdd::parse_input_script("A", script, e) && e.find("what@seconds") != std::string::npos, "a press needs a time");
        check(!mkdd::parse_input_script("A@nan", script, e) && !mkdd::parse_input_script("A@1+inf", script, e) &&
                  !mkdd::parse_input_script("A@1e308+1e308", script, e),
              "scripted input times and their end points must be finite");
        check(!mkdd::parse_input_script("A@soon", script, e) && !mkdd::parse_input_script("A@3+", script, e) &&
                  !mkdd::parse_input_script("A@3x", script, e) && !mkdd::parse_input_script("A@-1", script, e),
              "times and durations must be numbers");
        check(!mkdd::parse_input_script("Stick:200:0@1", script, e) && !mkdd::parse_input_script("Stick:1@1", script, e) &&
                  !mkdd::parse_input_script("LT:256@1", script, e) && !mkdd::parse_input_script("Stick:1:2:3@1", script, e),
              "sticks and triggers out of range or misshapen are refused");
        check(mkdd::parse_input_script("Reset@5+1,A@5", script, e) && !mkdd::script_reset(script, 4.9) && mkdd::script_reset(script, 5.5) &&
                  !mkdd::script_reset(script, 6.0) && at(5.1).buttons == mkdd::kGcA && at(5.5).buttons == 0,
              "a script holds the reset button for its duration, apart from the controller");
    }
    {
        // The console's reset button: its inputs looked up as a player's are.
        mkdd::Settings s = d;
        std::string e;
        check(mkdd::parse_settings("[controls]\nreset = key:Backspace, pad:Back\n", s, e), "a reset binding reads");
        std::vector<std::string> reset_keys;
        mkdd::Player holder;
        holder.controls[0] = s.reset;
        const mkdd::BoundControls bound = bind_player(holder, reset_keys);
        std::set<std::string> held;
        mkdd::KeySource k;
        std::array<bool, 64> on{};
        k.down = on.data(), k.count = int(on.size());
        host::PadState pads[2];
        pads[0].connected = pads[1].connected = true;
        check(!mkdd::reset_held(bound.controls[0], pads, 2, k), "nothing pressed: not held");
        held.insert("Backspace");
        on = held_of(reset_keys, held);
        check(mkdd::reset_held(bound.controls[0], pads, 2, k), "its key holds it");
        held.clear();
        on = {};
        pads[1].buttons = host::kPadBack;
        check(mkdd::reset_held(bound.controls[0], pads, 2, k), "its pad button on any controller holds it");
        pads[1].connected = false;
        check(!mkdd::reset_held(bound.controls[0], pads, 2, k), "but not on one that isn't connected");
        pads[0].buttons = host::kPadStart;
        k.mouse = true;
        check(!mkdd::reset_held(bound.controls[0], pads, 2, k), "other inputs don't");
        check(!mkdd::reset_held(mkdd::BoundControls{}.controls[0], pads, 2, k), "unbound, nothing holds it");
    }
    {
        // PADRead's own look: what it finds pressed isn't given to the game a second time when the
        // main thread's look finds the same press after it.
        static GcPad seen{};
        mkdd::set_gc_pad(2, {true, 0, 0, 0, 0, 0, 0, 0}, nullptr);
        mkdd::set_late_look([](int port, GcPad& p) { return port == 2 ? (p = seen, true) : false; });
        seen = {true, mkdd::kGcA, 50, 0, 0, 0, 0, 0};
        const GcPad first = mkdd::consume_gc_pad(2);
        check(first.buttons == mkdd::kGcA && first.stick_x == 50, "a look at PADRead gives the game a press the main thread hasn't seen");
        const GcPad tap{true, mkdd::kGcA | mkdd::kGcB, 0, 0, 0, 0, 0, 0};
        mkdd::set_gc_pad(2, tap, &tap);
        seen = {true, 0, 0, 0, 0, 0, 0, 0};
        check(mkdd::consume_gc_pad(2).buttons == mkdd::kGcB, "the same press found later by the main thread isn't given twice; another is");
        const GcPad up{true, 0, 0, 0, 0, 0, 0, 0};
        mkdd::set_gc_pad(2, up, &up);
        mkdd::set_gc_pad(2, tap, &tap);
        check(mkdd::consume_gc_pad(2).buttons == (mkdd::kGcA | mkdd::kGcB), "the next press of the same button counts again");
        // A tap over before the main thread looks: only PADRead saw it.
        mkdd::set_gc_pad(2, up, &up);
        mkdd::consume_gc_pad(2);
        seen = {true, mkdd::kGcX, 0, 0, 0, 0, 0, 0};
        check(mkdd::consume_gc_pad(2).buttons == mkdd::kGcX, "a tap between two looks of the main thread reaches the game");
        seen = up;
        mkdd::set_gc_pad(2, up, &up);
        const GcPad again{true, mkdd::kGcX, 0, 0, 0, 0, 0, 0};
        mkdd::set_gc_pad(2, again, &again), mkdd::set_gc_pad(2, up, &up);
        check(mkdd::consume_gc_pad(2).buttons == mkdd::kGcX, "and doesn't swallow the button's next tap");
        mkdd::set_late_look(nullptr);
    }
    {
        namespace late = mkdd::late_input;
        check(late::merge_key(true, true, true) && late::merge_key(false, false, true), "a key held for the game, or pressed since, is down");
        check(!late::merge_key(false, true, true) && !late::merge_key(true, true, false),
              "a key the menu took or one let go isn't down");
        check(late::merge_key(true, false, false), "a keyboard tap buffered by the main thread survives a late look");
        const auto look = [](host::PadState p, late::RawPad then, late::RawPad now) {
            late::merge_pad(p, then, now, 50, 50);
            return p;
        };
        host::PadState p;
        p.connected = true;
        const late::RawPad idle, a{host::kPadA, {}}, b{host::kPadB, {}};
        check(look(p, idle, a).buttons == host::kPadA && look(p, a, a).buttons == 0, "a new press joins; one withheld from the game doesn't");
        p.buttons = host::kPadA | host::kPadStart;
        check(look(p, a, b).buttons == (host::kPadB | host::kPadStart), "a release and a press at once; Start stays the main thread's");
        p.buttons = host::kPadA;
        check(look(p, idle, idle).buttons == host::kPadA, "a gamepad tap buffered by the main thread survives a late look");
        p.buttons = host::kPadLSRight;
        check(look(p, idle, idle).buttons == host::kPadLSRight, "a buffered stick tap survives a late look");
        p.lx = 1.0f;
        const auto released = look(p, {0, {32767, 0, 0, 0, 0, 0}}, idle);
        check(released.lx == 0.0f && released.buttons == 0, "a held stick can still release during a late look");
        p.buttons = 0;
        p.lx = 0.0f;
        const late::RawPad full{0, {32767, 0, 0, 0, 0, 32767}};
        const host::PadState turned = look(p, idle, full);
        check(turned.lx == 1.0f && turned.rt == 1.0f && turned.buttons == (host::kPadLSRight | host::kPadRT), "sticks and triggers as they are now, and as buttons");
        check(look(p, full, full).lx == 0.0f && look(p, full, full).buttons == 0, "a stick and trigger the menu holds stay at rest");
        const late::RawPad up{0, {0, -32767, 0, 0, 0, 0}};
        check(look(p, idle, up).ly == 1.0f && (look(p, idle, up).buttons & host::kPadLSUp), "up is up");
    }
    std::printf("%s\n", g_failures ? "FAILED" : "all passed");
    return g_failures ? 1 : 0;
}
