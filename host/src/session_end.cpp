// Windows ending the session (session_end.hpp; from Toy Commander's).
#include "qilin/host/session_end.hpp"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <atomic>
#include <cstdio>
#endif

namespace qilin::host {

#if defined(_WIN32)
namespace {
// ---- The session's end ----
constexpr wchar_t kSessionClass[] = L"QilinSessionEnd";
std::atomic<void (*)()> g_ask{nullptr};
std::atomic<HWND> g_session_window{nullptr};
std::atomic<HANDLE> g_session_thread{nullptr};
std::atomic<HANDLE> g_let_go{nullptr};  // an event: quit_done was called (made once, never closed)
std::atomic<DWORD> g_session_limit{0};

LRESULT CALLBACK session_message(HWND window, UINT message, WPARAM w, LPARAM l) {
    switch (message) {
    case WM_QUERYENDSESSION: return TRUE;  // (another program may still refuse: nothing is done yet)
    case WM_ENDSESSION:
        if (w) {
            if (const auto ask = g_ask.load()) ask();
            // The system may end the process as soon as this returns. The program's loop does the
            // quitting; this thread holds nothing it could want.
            WaitForSingleObject(g_let_go.load(), g_session_limit.load());
        }
        return 0;
    case WM_CLOSE: return 0;  // (the program's own window gets one too, and answers it)
    default: return DefWindowProcW(window, message, w, l);
    }
}

void no_session_window(const char* what, DWORD error) {
    std::fprintf(stderr, "signing out of Windows won't be noticed: %s (error %lu)\n", what, static_cast<unsigned long>(error));
}

DWORD WINAPI session_thread(void*) {
    const HINSTANCE program = GetModuleHandleW(nullptr);
    WNDCLASSW kind{};
    kind.lpfnWndProc = session_message;
    kind.hInstance = program;
    kind.lpszClassName = kSessionClass;
    if (!RegisterClassW(&kind)) return no_session_window("no window class", GetLastError()), 0;
    // A top-level window (a message-only one doesn't get these messages), never shown: no place in the
    // taskbar, no focus.
    const HWND window = CreateWindowExW(0, kSessionClass, L"", WS_POPUP, 0, 0, 0, 0, nullptr, nullptr, program, nullptr);
    if (!window) {
        no_session_window("no window", GetLastError());
        UnregisterClassW(kSessionClass, program);
        return 0;
    }
    g_session_window = window;
    const HANDLE let_go = g_let_go.load();
    while (MsgWaitForMultipleObjectsEx(1, &let_go, INFINITE, QS_ALLINPUT, MWMO_INPUTAVAILABLE) == WAIT_OBJECT_0 + 1) {
        MSG message;
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&message);
    }
    g_session_window = nullptr;
    DestroyWindow(window);
    UnregisterClassW(kSessionClass, program);
    return 0;
}
}  // namespace
#endif

#if defined(_WIN32)
void watch_session_end(void (*ask)(), std::chrono::milliseconds limit) {
    if (g_session_thread.load()) return;
    g_ask = ask;
    if (!g_let_go.load()) g_let_go = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!g_let_go.load()) return no_session_window("no event", GetLastError());
    ResetEvent(g_let_go.load());
    g_session_limit = static_cast<DWORD>(limit.count());
    g_session_thread = CreateThread(nullptr, 0, session_thread, nullptr, 0, nullptr);
    if (!g_session_thread.load()) no_session_window("no thread", GetLastError());
}

void quit_done() {
    const HANDLE thread = g_session_thread.exchange(nullptr);
    if (!thread) return;
    SetEvent(g_let_go.load());
    if (GetThreadId(thread) != GetCurrentThreadId() && WaitForSingleObject(thread, 1000) == WAIT_OBJECT_0) CloseHandle(thread);
    else g_session_thread = thread;  // (still there: not a second one beside it)
}

void* session_window() { return g_session_window.load(); }
#else
void watch_session_end(void (*)(), std::chrono::milliseconds) {}
void quit_done() {}
void* session_window() { return nullptr; }
#endif

}  // namespace qilin::host
