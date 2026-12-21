// Exercise the real bridge on synthetic guest memory, with no Android or disc.
#include <cstdio>
#include "builds.hpp"
#include "android_touch.hpp"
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
    return failures ? 1 : 0;
}
