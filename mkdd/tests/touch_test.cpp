// Exercise the real bridge on synthetic guest memory, with no Android or disc.
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>
#include "builds.hpp"
#include "android_touch.hpp"
#include "phone.hpp"
#include "tuning.hpp"
#include "touch_layout.hpp"
#include "qilin/rt/system.hpp"
namespace rt = qilin::rt;
namespace touch = mkdd::android_touch;
using namespace mkdd;
int failures = 0;
void check(bool ok, const char* what) { if (!ok) ++failures; std::printf("%s %s\n", ok ? "ok" : "FAIL", what); }
int main() {
    qilin::set_running_build(*qilin::build_named("GM4E01"));  // the natives' places: the supported build's (builds.hpp)
    const rt::FunctionEntry functions[] = {{0x80004000, [](rt::Cpu&) {}}};
    rt::init({functions,{}});
    constexpr uint32_t race=0x80400000, director=0x80401000, info=0x80402000;
    rt::poke32(0x803CB7E8, race); rt::poke32(race+0x18,director); rt::poke32(race+0x38,info);
    rt::poke32(director+0xc,17); rt::poke32(info+8,2);
    touch::configure(true); touch::set_resumed(true); touch::update_ui(false,false);
    const auto sample=[] { GcPad p{true,0,0,0,0,0,0,0}; touch::apply(p); return p; };
    check(sample().buttons == kGcA && touch::driving(),"auto-acceleration holds A in an active race/countdown and hides menu confirmation");
    touch::set_input(kGcB|kGcR,-100,75);
    auto p=sample();
    check(p.buttons == (kGcB|kGcR) && p.r == 255 && p.stick_x == -100 && p.stick_y == 75,
          "B releases A while steering and drifting simultaneously");
    touch::set_input(0,0,0);
    check(sample().buttons == kGcA,"releasing B presses A at the player's chosen start timing");
    touch::set_input(kGcB|kGcR,-100,75);
    touch::set_input(0,0,0);
    p=sample();
    check(!touch::manual_held() && p.buttons == (kGcB|kGcR) && p.r == 255 && p.stick_x == 0 && p.stick_y == 0,
          "a completed tap reaches the next guest read without restoring a released stick");
    check(sample().buttons == kGcA,"a completed tap is reported only once");
    touch::set_input(kGcB|kGcStart,65,-45);
    touch::cancel_input();
    p=sample();
    check(!touch::manual_held() && p.buttons == kGcA && p.stick_x == 0 && p.stick_y == 0,
          "canceling a gesture drops unsampled presses and steering while automatic acceleration continues");
    touch::set_input(kGcR,0,0);
    touch::set_input(0,0,0);
    check(sample().buttons == (kGcA|kGcR),"ordinary releases still preserve a new tap after cancellation");
    touch::set_input(kGcStart,0,0);
    check(sample().buttons == (kGcStart|kGcA),"touch Start reaches the game during a race");
    rt::poke8(0x803CB6DC,1);
    check(sample().buttons == kGcStart,"touch Start reaches the pause menu without auto A");
    rt::poke8(0x803CB6DC,0);
    touch::set_input(0,0,0);
    for (unsigned phase=0;phase<20;++phase) {
        rt::poke32(director+0xc,phase);
        check((sample().buttons == kGcA) == (phase == 17),"auto A is absent from course previews, results and transitions");
    }
    rt::poke32(director+0xc,17);
    rt::poke8(0x803CB6DC,1); check(sample().buttons == 0,"the game's pause menu does not receive automatic A"); rt::poke8(0x803CB6DC,0);
    rt::poke16(race+0x2c,1); check(sample().buttons == 0,"a replay does not receive automatic A"); rt::poke16(race+0x2c,0);
    rt::poke32(info+0x28,1); check(sample().buttons == 0,"attract-mode demos do not receive automatic A"); rt::poke32(info+0x28,0);
    rt::poke8(director+0x2a,1); check(sample().buttons == 0,"finished races do not receive automatic A"); rt::poke8(director+0x2a,0);
    rt::poke32(info+8,8); check(sample().buttons == 0,"the award scene is not treated as driving"); rt::poke32(info+8,2);
    check(sample().buttons == kGcA && touch::driving(),"driving UI is active before opening Settings");
    touch::set_input(kGcB,0,0); touch::set_input(0,0,0);
    touch::request_menu();
    check(!touch::driving(),"requesting Settings clears the driving UI before the next guest read");
    touch::update_ui(false,false);
    check(sample().buttons == 0,"a pending Settings request remains blocked until the main thread handles it");
    check(touch::take_menu_request() && !touch::take_menu_request() && sample().buttons == 0,"touching Settings queues one toggle and immediately releases driving input");
    touch::update_ui(true,true);
    check(touch::settings_open() && sample().buttons == 0,"F1 menu input is isolated from the driving controls");
    touch::update_ui(false,true); check(sample().buttons == 0,"closing settings still waits for held controls to release");
    touch::set_input(kGcB,0,0);
    check(touch::manual_held(),"a held touch remains visible to the menu's release gate");
    touch::set_input(0,0,0);
    touch::update_ui(false,false);
    check(sample().buttons == kGcA,"taps from before or during Settings cannot reach the race afterward");
    touch::set_input(kGcX,70,-50); touch::set_resumed(false);
    check(!touch::manual_held() && sample().buttons == 0,"backgrounding releases buttons and suppresses auto A");
    check(!touch::driving(),"backgrounding clears the driving UI without a guest read");
    touch::set_input(kGcB,0,0); touch::set_input(0,0,0);
    touch::set_resumed(true);
    check(sample().buttons == kGcA,"foregrounding resumes automatic A without stale manual buttons");
    touch::set_input(kGcB,0,0); touch::set_input(0,0,0);
    touch::update_ui(false,true);
    check(!touch::driving() && sample().buttons == 0,"blocking input clears the driving UI immediately");
    touch::update_ui(false,false);
    check(sample().buttons == kGcA,"blocking input discards pending presses");
    touch::configure(true); rt::poke32(director+0xc,0); touch::set_input(kGcA|kGcB|kGcR,500,-500);
    p=sample();
    check(p.buttons == (kGcA|kGcB|kGcR) && p.r == 255 && p.stick_x == 100 && p.stick_y == -100 && !touch::driving(),"game menu confirmation and back keep normal input semantics; sticks remain clamped");
    rt::poke32(director+0xc,17); touch::configure(false); touch::set_input(kGcB,100,100);
    p={true,kGcX,12,34,0,0,0,0}; touch::apply(p);
    check(p.buttons == kGcX && p.stick_x == 12 && p.stick_y == 34,"disabling touch leaves a physical controller unchanged");
    touch::request_menu(); check(touch::take_menu_request(),"Settings remains available with touch driving disabled");
    touch::configure(true); touch::update_ui(false,false); touch::set_input(0,0,0);
    rt::poke32(0x803CB7E8,0); check(sample().buttons == 0,"the title and character menus do not receive automatic A");
    touch::set_input(kGcA,0,0); check(sample().buttons == kGcA,"manual A still confirms selections in game menus");
    rt::poke32(0x803CB7E8,0xffffffff); touch::set_input(0,0,0);
    check(sample().buttons == 0,"an invalid or changing race pointer safely disables automatic A");
    const auto* pal = qilin::build_named("GM4P01");
    check(pal != nullptr, "the PAL build is available");
    if (pal) {
        qilin::set_running_build(*pal);
        rt::poke32(pal->address("sRaceManager__7RaceMgr"), race);
        rt::poke8(pal->address("mIsPause__12PauseManager"), 0);
        check(sample().buttons == kGcA, "a different build refreshes the cached guest addresses");
    }
    {   // The controls SDL's fingers press (touch_layout.hpp).
        using L = TouchLayout;
        L l;
        l.arrange(40, 0, 1840, 1056, 3, 100, "");
        const auto x = [&l](unsigned c) { return l.at(c).x; };
        const auto y = [&l](unsigned c) { return l.at(c).y; };
        for (unsigned a = 0; a < L::kControls; ++a) {
            const auto& c = l.at(a);
            check(c.radius > 0 && c.x - c.radius >= 40 && c.x + c.radius <= 1880 && c.y - c.radius >= 0 && c.y + c.radius <= 1056 && l.find(c.x, c.y) == a, "each control is inside the usable screen");
            for (unsigned b = 0; b < a; ++b)
                check(std::hypot(x(a) - x(b), y(a) - y(b)) > c.radius + l.at(b).radius, "and none lies over another");
        }
        check(l.down(7, x(L::kSteer) + l.at(L::kSteer).radius / 2, y(L::kSteer)) && l.stick_x() == 50 && l.stick_y() == 0 && l.buttons() == 0, "half to the right");
        check(l.move(7, x(L::kSteer), -5000) && l.stick_x() == 0 && l.stick_y() == 100 && !l.down(8, x(L::kSteer), y(L::kSteer)), "far up is all the way; one finger steers");
        check(l.down(9, x(L::kDrift), y(L::kDrift)) && l.down(10, x(L::kItem), y(L::kItem)) && l.buttons() == (kGcR | kGcX), "drift and item together");
        check(l.move(9, 960, 300) && l.buttons() == kGcX && l.move(9, x(L::kDrift), y(L::kDrift)) && l.buttons() == (kGcR | kGcX), "a thumb off the control lets it go, back on presses it");
        check(l.up(7) == L::kSteer && l.stick_y() == 0 && l.up(9) == L::kDrift && l.up(9) == L::kControls && l.buttons() == kGcX, "lifted");
        check(l.down(11, x(L::kConfirm), y(L::kConfirm)) && l.buttons() == (kGcX | kGcA) && l.driving(true) && !l.driving(true) && l.buttons() == kGcX && !l.down(12, x(L::kConfirm), y(L::kConfirm)), "on track there is no A to press");
        check(l.down(13, x(L::kMenu), y(L::kMenu)) && l.buttons() == kGcX && l.pressed(L::kMenu) && !l.down(14, 960, 300), "the menu's presses nothing of the game's");
        l.clear();
        for (uint64_t f = 0; f < 40; ++f) l.down(f, x(L::kItem), y(L::kItem));
        for (uint64_t f = 0; f < 40; ++f) l.up(f);
        check(l.buttons() == 0 && !l.held(L::kItem), "more fingers than there are hands for");
        std::string places = l.places_with("", L::kDrift, 960, 528);
        places = l.places_with(places, L::kMenu, -900, 9000);
        check(places == "Drift=0.5000,0.5000;Menu=0.0000,1.0000;" && L::good_places(places) && l.places_with(places, L::kMenu, 40, 1056) == places, "places are parts of the screen");
        const float usual = x(L::kItem);
        l.arrange(40, 0, 1840, 1056, 3, 100, places);
        check(std::abs(x(L::kDrift) - 960) < 1 && std::abs(y(L::kDrift) - 528) < 1 && x(L::kMenu) == 40 + l.at(L::kMenu).radius && x(L::kItem) == usual, "and kept inside it");
        for (const char* bad : {"Drift", "Drift=", "Drift=1.1,0", "Drift=0.5", "Drift=0.5,", "Drift=-1,0", "Drift=0.5,0.5x", "Kart=0.5,0.5", "=0,0", "Drift=0.1234567,0"}) {
            check(!L::good_places(bad), "a place that doesn't read");
            l.arrange(0, 0, 1000, 500, 1, 100, bad);
            check(l.at(L::kDrift).x > 800, "is the usual one");
        }
        l.arrange(0, 0, 0, 0, 1, 100, places);
        check(l.scale() == 0 && !l.down(1, 0, 0), "no screen, no controls");
    }
    // The app's own screen, told when something changed: its thread waits instead of asking 30 times a second.
    touch::update_ui(false, false);
    const int state = touch::ui_state();
    check(touch::wait_ui_state(state, 1) == state, "nothing changed: the wait only ends by itself");
    check(touch::wait_ui_state(state ^ touch::kUiMenu, 60000) == state, "another state than the one known: at once");
    int told = -1;
    std::thread waiting([&] { told = touch::wait_ui_state(state, 60000); });
    touch::set_wishes(true, false, true);
    waiting.join();
    check(told == (state | touch::kUiBetween | touch::kUiHot), "a change ends the wait");
    touch::set_wishes(false, false, false, true);
    check((touch::ui_state() & touch::kUiLan) != 0, "LAN play is told to the app's screen, which keeps the Wi-Fi quick for it");
    touch::set_wishes(true, true, false, false, true, 1000);
    check((touch::ui_state() & ~(touch::kUiMenu | touch::kUiDriving)) == touch::kUiBetween + touch::kUiQuick + touch::kUiFifty + 1000 * touch::kUiNumber,
          "a game of 50 frames a second and the player's own number of pictures are told, for the display's rate");
    touch::set_wishes(false, true, false, false, false, 90);
    check(touch::ui_state() / touch::kUiNumber == 0, "the number only with pictures between frames");
    touch::set_wishes(false, false, false);
    std::atomic<bool> over{false};
    std::thread leaving([&] { touch::wait_ui_state(state, 60000); over = true; });
    while (!over) touch::wake_ui(), std::this_thread::yield();
    leaving.join();
    check(true, "and so does the screen going away");
    // What a hot phone leaves out (phone.hpp).
    using namespace mkdd::phone;
    check(!hot_after(false, 2) && hot_after(false, 3) && hot_after(true, 2) && !hot_after(true, 1), "hot from severe on, until light again");
    check(fewer_pictures(true, false, 120, 59.94) && !fewer_pictures(true, false, 90, 59.94) && fewer_pictures(false, true, 90, 59.94) &&
              !fewer_pictures(false, false, 120, 59.94) && fewer_pictures(true, false, 0, 59.94),
          "a hot phone draws at most 30 pictures a second more than the game's frames; one saving its battery none");
    // What holds the picture back (tuning.hpp).
    check(what_limits(60, 59.94, 14, 3, 5) == Limit::none && what_limits(45, 59.94, 21, 3, 5) == Limit::graphics &&
              what_limits(40, 59.94, 6, 9, 23) == Limit::processor && what_limits(30, 59.94, 9, 5, 5) == Limit::none && what_limits(0, 59.94, 0, 0, 0) == Limit::none,
          "the readout's word on what is slow");
    return failures ? 1 : 0;
}
