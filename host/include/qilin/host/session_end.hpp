// Windows ending the session. It ended the program on the spot: a save still being written, the settings
// and the pipeline cache lost with it. (Ctrl+C and the console window's close come another way: main.cpp.)
#pragma once

#include <chrono>

namespace qilin::host {

// Windows: signing out, restarting and shutting down, which the system tells a program that has
// windows by a message to them, and not through its console (SetConsoleCtrlHandler's documentation);
// SDL doesn't take that message. A window that is never shown takes it here, on a thread of its own:
// it calls `ask` (from that thread: it only raises the program's flag for quitting), and the system is
// held until quit_done(), at most `limit` (it ends a program that hasn't answered after five seconds). A sign-out the player or another program cancels
// changes nothing. Where the window can't be made, a line on stderr says so. Nothing on the other systems.
//
// Once, on any thread, AFTER the program's own window is made: SDL sets the program's DPI awareness as
// its video starts, and Windows doesn't take that once the program has a window.
void watch_session_end(void (*ask)(), std::chrono::milliseconds limit = std::chrono::milliseconds(4800));
// The program is ending and its saves and settings are on the disk: the system is let go, and the window
// and its thread end (waited for, a second at most). Last before the program ends; a program that ends
// without it (std::_Exit, a crash) is fine too.
void quit_done();
// That window (an HWND), or null (tests).
void* session_window();

}  // namespace qilin::host
