#pragma once
#include "input.hpp"
namespace mkdd::android_touch {
void apply(GcPad& pad);  // guest thread at PADRead
void update_ui(bool settings, bool blocked);  // main thread
bool take_menu_request();
bool manual_held();
void set_input(int buttons, int x, int y);
void cancel_input();
void configure(bool touch);
void set_resumed(bool resumed);
bool settings_open();
bool driving();
void request_menu();
}
