#pragma once
#include "input.hpp"
#include "touch.hpp"
namespace mkdd::android_touch {
TouchRace race_now();  // the race as the game has it now (the guest's thread; on every system)
void apply(GcPad& pad);  // guest thread at PADRead
void update_ui(bool settings, bool blocked);  // main thread
bool take_menu_request();
bool manual_held();
bool configured();  // touch controls are in use
void set_input(int buttons, int x, int y);
void cancel_input();
void configure(bool touch);
void set_resumed(bool resumed);
bool settings_open();
bool driving();
void request_menu();
// What the app's own screen is told of (PhoneRules.java's bits: the menu, driving, pictures between
// frames, a low delay wanted, hot, LAN play, a game of 50 frames a second, and from kUiNumber on the
// player's own number of pictures a second, 0: none). Main thread: all but the first two.
enum Ui : int { kUiMenu = 1, kUiDriving = 2, kUiBetween = 4, kUiQuick = 8, kUiHot = 16, kUiLan = 32, kUiFifty = 64, kUiNumber = 256 };
void set_wishes(bool between, bool quick, bool hot, bool lan = false, bool fifty = false, unsigned number = 0);
int ui_state();
// Waits until the state isn't `known`, or wake_ui is called (or `most_ms` have passed; -1: however long).
int wait_ui_state(int known, int most_ms = -1);
void wake_ui();
}
