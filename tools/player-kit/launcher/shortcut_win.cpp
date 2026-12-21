// A shortcut to the launcher on the player's desktop (shortcut.hpp).
#include "shortcut.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <objbase.h>
#include <shlobj.h>
#include <shobjidl.h>

#include <iterator>
#include <system_error>

#include "kit_text.hpp"
#include "platform.hpp"
#include "process.hpp"

namespace qilin::launcher {

namespace fs = std::filesystem;

namespace {

// COM for this thread while it lives (apartment-threaded, as the shell wants).
// A thread whose COM something else (SDL, a dialog) already started
// multithreaded says RPC_E_CHANGED_MODE: COM is there all the same, and only
// what this one started is ended.
struct Com {
    bool ok;
    bool started;
    Com() {
        const HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        started = SUCCEEDED(hr);
        ok = started || hr == RPC_E_CHANGED_MODE;
    }
    Com(const Com&) = delete;
    Com& operator=(const Com&) = delete;
    ~Com() {
        if (started) CoUninitialize();
    }
};

template <typename T>
struct Ref {
    T* p = nullptr;
    Ref() = default;
    Ref(const Ref&) = delete;
    Ref& operator=(const Ref&) = delete;
    ~Ref() {
        if (p) p->Release();
    }
};

std::string hresult(HRESULT hr) { return system_message(static_cast<unsigned long>(hr)); }

// Where an existing shortcut points, and its arguments ("" if it can't be read).
struct Target {
    fs::path path;
    std::wstring arguments;
};
Target target_of(const fs::path& link) {
    const Com com;
    Ref<IShellLinkW> shell;
    Ref<IPersistFile> file;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_IShellLinkW, reinterpret_cast<void**>(&shell.p))) ||
        FAILED(shell.p->QueryInterface(IID_IPersistFile, reinterpret_cast<void**>(&file.p))) || FAILED(file.p->Load(link.c_str(), STGM_READ)))
        return {};
    wchar_t path[MAX_PATH * 4] = {};
    if (FAILED(shell.p->GetPath(path, static_cast<int>(std::size(path)), nullptr, SLGP_RAWPATH))) return {};
    wchar_t arguments[1024] = {};
    if (FAILED(shell.p->GetArguments(arguments, static_cast<int>(std::size(arguments))))) arguments[0] = L'\0';
    return {fs::path(path), arguments};
}

// A game of several is started by name (the launcher's --game); a download
// of one game needs none.
std::wstring arguments_for(const Kit& kit) {
    return kit.one_of_several() ? L"--game " + quote_argument(widen(kit.game)) : std::wstring();
}

fs::path desktop_folder() {
    PWSTR desktop = nullptr;
    fs::path out;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Desktop, 0, nullptr, &desktop)) && desktop) out = desktop;
    CoTaskMemFree(desktop);
    return out;
}

std::wstring shortened(std::wstring text, size_t limit) {
    if (text.size() > limit) {
        text.resize(limit);
        // Leave a complete character if the cut falls between a surrogate pair.
        if (!text.empty() && text.back() >= 0xD800 && text.back() <= 0xDBFF) text.pop_back();
    }
    return text;
}

struct ShortcutLocation {
    fs::path path;
    bool present = false;
};

ShortcutLocation shortcut_location(const Kit& kit, const fs::path& desktop) {
    constexpr std::wstring_view extension = L".lnk";
    // Keep the complete path within the limit accepted by the shell link APIs.
    const auto prefix_length = desktop.native().size() + 1;
    if (prefix_length + extension.size() + 1 >= MAX_PATH) return {};
    const size_t limit = MAX_PATH - prefix_length - extension.size() - 1;
    const std::wstring title = widen(shortcut_file_name(kit.title, kit.game));
    const std::wstring alternate = L" (" + shortened(widen(kit.game), limit / 2) + L")";
    ShortcutLocation free;
    for (const std::wstring_view suffix : {std::wstring_view{}, std::wstring_view(alternate)}) {
        if (suffix.size() >= limit) continue;
        const auto name_limit = limit - suffix.size();
        std::wstring name = shortened(title, name_limit);
        while (!name.empty() && (name.back() == L'.' || name.back() == L' ')) name.pop_back();
        if (!portable_plain_name(narrow(name))) name = shortened(L"QilinRecomp", name_limit);
        name += suffix;
        name += extension;
        const fs::path path = desktop / name;
        std::error_code ec;
        const auto status = fs::symlink_status(path, ec);
        if (status.type() == fs::file_type::not_found) {
            if (free.path.empty()) free.path = path;
        } else if (!ec && fs::is_regular_file(path, ec)) {
            const Target target = target_of(path);
            if (!target.path.empty() && target.arguments == arguments_for(kit) && fs::equivalent(target.path, kit.launcher, ec))
                return {path, true};
        }
    }
    return free;
}

}  // namespace

const char* shortcut_label() { return "Add a desktop shortcut"; }

fs::path desktop_shortcut(const Kit& kit) {
    const auto desktop = desktop_folder();
    return desktop.empty() ? fs::path() : shortcut_location(kit, desktop).path;
}

bool has_desktop_shortcut(const Kit& kit) {
    const auto desktop = desktop_folder();
    return !desktop.empty() && shortcut_location(kit, desktop).present;
}

std::expected<void, std::string> make_desktop_shortcut(const Kit& kit) {
    const auto desktop = desktop_folder();
    if (desktop.empty()) return std::unexpected(std::string("Windows names no desktop folder"));
    const auto location = shortcut_location(kit, desktop);
    if (location.present) return {};
    if (location.path.empty()) return std::unexpected(std::string("no available shortcut name on the desktop"));
    const Com com;
    if (!com.ok) return std::unexpected(std::string("the shell can't be reached"));
    Ref<IShellLinkW> shell;
    HRESULT hr = CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_IShellLinkW, reinterpret_cast<void**>(&shell.p));
    if (FAILED(hr)) return std::unexpected(hresult(hr));
    // Each part checked: a shortcut saved without its target or folder would start nothing.
    hr = shell.p->SetPath(kit.launcher.c_str());
    if (SUCCEEDED(hr) && kit.one_of_several()) hr = shell.p->SetArguments(arguments_for(kit).c_str());
    if (SUCCEEDED(hr)) hr = shell.p->SetWorkingDirectory(kit.top.c_str());
    if (SUCCEEDED(hr)) hr = shell.p->SetIconLocation(kit.launcher.c_str(), 0);
    if (SUCCEEDED(hr)) hr = shell.p->SetDescription(shortened(widen("Play " + kit.title), MAX_PATH - 1).c_str());
    if (FAILED(hr)) return std::unexpected(hresult(hr));
    Ref<IPersistFile> file;
    hr = shell.p->QueryInterface(IID_IPersistFile, reinterpret_cast<void**>(&file.p));
    if (FAILED(hr)) return std::unexpected(hresult(hr));

    // Save privately, then publish only if the name is still available.
    wchar_t temporary[MAX_PATH] = {};
    if (!GetTempFileNameW(desktop.c_str(), L"QLN", 0, temporary)) return std::unexpected(system_message(GetLastError()));
    hr = file.p->Save(temporary, FALSE);
    auto published = SUCCEEDED(hr) ? publish_new_file(temporary, location.path)
                                   : std::expected<bool, std::string>(std::unexpected(hresult(hr)));
    if (published && !*published) {
        const auto retry = shortcut_location(kit, desktop);
        if (retry.present) published = true;
        else if (!retry.path.empty()) published = publish_new_file(temporary, retry.path);
    }
    DeleteFileW(temporary);
    if (!published) return std::unexpected(published.error());
    if (!*published) return std::unexpected(std::string("no available shortcut name on the desktop"));
    return {};
}

}  // namespace qilin::launcher
