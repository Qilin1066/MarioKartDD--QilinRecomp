// Starting the program again, for the game's reset (OSRestart, os.cpp): a new
// process with the original command line replaces this one. The game's state,
// threads, window and sound go with the old process; saves are already on disk
// (NAND writes are synchronous).
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX  // MinGW defines it already
#define NOMINMAX
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <unistd.h>
#endif

#include "fiber.hpp"
#include "os.hpp"
#include "qilin/path.hpp"
#include "qilin/rt/file.hpp"
#include "qilin/rt/report.hpp"
#include "qilin/rt/system.hpp"
#if defined(QILIN_IOS)
#include "qilin/host/ios.hpp"
#endif
#if defined(QILIN_ANDROID)
#include <SDL3/SDL_system.h>
#endif

namespace mkdd {
namespace {
#if !defined(QILIN_IOS) && !defined(QILIN_ANDROID)
std::filesystem::path g_launch_directory;
#endif
#if !defined(_WIN32) && !defined(QILIN_IOS) && !defined(QILIN_ANDROID)
std::vector<std::string> g_args;  // argv, with argv[0] made absolute if it was a path
#endif
}

void set_command_line(int argc, char** argv) {
#if !defined(QILIN_IOS) && !defined(QILIN_ANDROID)
    // Relative arguments and environment paths belong to the original launch directory.
    std::error_code ec;
    g_launch_directory = std::filesystem::current_path(ec);
#endif
#if !defined(_WIN32) && !defined(QILIN_IOS) && !defined(QILIN_ANDROID)
    g_args.assign(argv, argv + argc);
    // A relative path to the program would break if anything changed folder;
    // a bare name is found on PATH again.
    if (!g_args.empty() && g_args[0].find_first_of("/\\") != std::string::npos)
        g_args[0] = qilin::utf8_path(std::filesystem::absolute(qilin::native_path(g_args[0])));
#else
    (void)argc;
    (void)argv;
#endif
}

void restart_program() {
    before_exit();  // the pipeline cache, for the program started next
#if defined(QILIN_ANDROID)
    // An app can't start its process again; the launcher (LauncherActivity, in its own
    // process) sees this file when it comes back in front as the game's process ends, and opens
    // the game again: the reset (or a save restore) lands in the game, not on the launcher.
    // (Asked of Java, which looks at the stack it is called on: not on a guest thread's own.)
    const char* files = nullptr;
    on_thread_stack([](void* path) { *static_cast<const char**>(path) = SDL_GetAndroidInternalStoragePath(); }, &files);
    std::error_code error = std::make_error_code(std::errc::no_such_file_or_directory);
    if (files && *files && qilin::rt::write_file_atomically(qilin::native_path(files) / "restart-game", "the game's reset\n", &error)) {
        qilin::rt::log("reset: closing the game's Android process; the launcher opens it again");
    } else {
        qilin::rt::log("reset: cannot request another launch (%s); closing to the launcher", error.message().c_str());
    }
    qilin::rt::flush_log();
    std::fflush(nullptr);
    std::_Exit(0);
#elif defined(QILIN_IOS)
    // An app can't start itself again: the game's reset, or a save restore
    // (whose request is written already, and done at the next start), closes
    // it, and the player opens it again.
    qilin::rt::log("reset: an iPad app can't start itself again: closing, to be opened again");
    qilin::host::ios::tell("Mario Kart: Double Dash!!",
                           "The game starts again when you next open it: it closes now. Open it again from the Home Screen.");
    qilin::rt::flush_log();
    std::fflush(nullptr);
    std::_Exit(0);  // the other threads are still at work: no static destructors
#elif defined(_WIN32)
    // The command line exactly as this process got it: arguments with spaces
    // (game folders often have them) stay quoted as the user quoted them.
    STARTUPINFOW si{};
    si.cb = sizeof si;
    PROCESS_INFORMATION pi{};
    std::wstring line = GetCommandLineW();
    std::wstring executable(32768, L'\0');
    const auto length = GetModuleFileNameW(nullptr, executable.data(), static_cast<DWORD>(executable.size()));
    if (!length || length >= executable.size())
        qilin::rt::fatal(nullptr, "reset: cannot resolve the running executable (error %lu)", GetLastError());
    executable.resize(length);
    // (A path past MAX_PATH starts only in its long form; a network folder has its own.)
    if (executable.size() >= MAX_PATH && !executable.starts_with(L"\\\\?\\"))
        executable = executable.starts_with(L"\\\\") ? L"\\\\?\\UNC\\" + executable.substr(2) : L"\\\\?\\" + executable;
    const wchar_t* directory = g_launch_directory.empty() ? nullptr : g_launch_directory.c_str();
    // The same output as this process: the launcher sends the game's to run.log and run-errors.log,
    // and everything after a reset (its fatal message too) was lost. Only those handles are inherited.
    HANDLE std_handles[3] = {GetStdHandle(STD_INPUT_HANDLE), GetStdHandle(STD_OUTPUT_HANDLE), GetStdHandle(STD_ERROR_HANDLE)};
    HANDLE inherit[3];
    DWORD inherit_count = 0;
    for (HANDLE h : std_handles) {
        DWORD flags = 0;
        if (h && h != INVALID_HANDLE_VALUE && GetHandleInformation(h, &flags) &&
            SetHandleInformation(h, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT)) {
            bool seen = false;
            for (DWORD k = 0; k < inherit_count; ++k) seen = seen || inherit[k] == h;
            if (!seen) inherit[inherit_count++] = h;
        }
    }
    STARTUPINFOEXW six{};
    six.StartupInfo.cb = sizeof six;
    std::vector<unsigned char> attributes;
    SIZE_T attributes_size = 0;
    bool with_handles = false;
    if (inherit_count) {
        InitializeProcThreadAttributeList(nullptr, 1, 0, &attributes_size);
        attributes.resize(attributes_size);
        auto* list = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attributes.data());
        if (InitializeProcThreadAttributeList(list, 1, 0, &attributes_size)) {
            if (UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherit, inherit_count * sizeof(HANDLE), nullptr, nullptr)) {
                six.lpAttributeList = list;
                six.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
                six.StartupInfo.hStdInput = std_handles[0];
                six.StartupInfo.hStdOutput = std_handles[1];
                six.StartupInfo.hStdError = std_handles[2];
                with_handles = true;
            }
        }
    }
    // The data folder's lock goes first: the new process starts before this one ends, and
    // waits for the lock (main.cpp).
    if (g_before_restart) g_before_restart();
    qilin::rt::flush_log();
    std::fflush(nullptr);
    // (Without the output where it can't be passed on, an old Windows' console handles: a game that starts
    // again and isn't logged is better than one that doesn't. CreateProcessW may write into its line.)
    std::wstring again = line;
    const bool started =
        (with_handles && CreateProcessW(executable.c_str(), line.data(), nullptr, nullptr, TRUE, EXTENDED_STARTUPINFO_PRESENT, nullptr,
                                        directory, &six.StartupInfo, &pi)) ||
        CreateProcessW(executable.c_str(), again.data(), nullptr, nullptr, FALSE, 0, nullptr, directory, &si, &pi);
    if (six.lpAttributeList) DeleteProcThreadAttributeList(six.lpAttributeList);
    if (!started)
        qilin::rt::fatal(nullptr, "reset: cannot start the program again (error %lu)", GetLastError());
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    std::_Exit(0);
#else
    if (g_args.empty()) qilin::rt::fatal(nullptr, "reset: the command line wasn't recorded");
    qilin::rt::flush_log();
    std::fflush(nullptr);
    std::vector<char*> argv;
    for (std::string& a : g_args) argv.push_back(a.data());
    argv.push_back(nullptr);
    if (!g_launch_directory.empty() && chdir(g_launch_directory.c_str()) != 0)
        qilin::rt::fatal(nullptr, "reset: cannot return to the launch directory (%s)", std::strerror(errno));
    execvp(argv[0], argv.data());  // returns only on failure
    // With the system's reason: the program moved or deleted since it started (an update), or no
    // longer executable, is something the player can put right.
    qilin::rt::fatal(nullptr, "reset: cannot start %s again (%s)", argv[0], std::strerror(errno));
#endif
}

}  // namespace mkdd
