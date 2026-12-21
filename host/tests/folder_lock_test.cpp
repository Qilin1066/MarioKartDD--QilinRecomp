// The data folder's lock (host/include/qilin/host/paths.hpp): taken once, refused to a second
// taker while held (the second open of the lock file is what another copy of the game would
// make), given up for a restart and taken again.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <random>
#include <string>

#include "qilin/host/paths.hpp"

namespace {
int g_failures = 0;
void check(bool ok, const char* what) {
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) ++g_failures;
}
}  // namespace

int main(int argc, char** argv) {
    namespace fs = std::filesystem;
    fs::path root = fs::temp_directory_path() / ("mkdd_folder_lock_test-" + std::to_string(std::random_device{}()));
    if (!fs::create_directory(root)) return 1;
    fs::path dir = root, disk_path = root;
#if defined(_WIN32)
    if (argc == 2 && std::strcmp(argv[1], "--long") == 0) {
        const fs::path deep = fs::path(std::string(130, 'a')) / std::string(130, 'b');
        dir /= deep;
        disk_path = fs::path(L"\\\\?\\" + root.native()) / deep;
    }
    _wputenv_s(L"MKDD_SAVE_DIR", dir.c_str());
#else
    (void)argc;
    (void)argv;
    setenv("MKDD_SAVE_DIR", dir.c_str(), 1);
#endif
    check(qilin::host::user_folder() == dir, "the folder is MKDD_SAVE_DIR's");
    check(qilin::host::lock_user_folder(0), "the first taker gets the lock");
    check(fs::exists(disk_path / "mkdd.lock"), "the lock is mkdd.lock in the folder");
    check(!qilin::host::lock_user_folder(0), "a second taker is refused while it's held");
    check(!qilin::host::lock_user_folder(200), "and still refused after waiting");
    qilin::host::unlock_user_folder();
#if defined(_WIN32)
    check(!fs::exists(disk_path / "mkdd.lock"), "let go, mkdd.lock is gone (none left behind after a run)");
    root = fs::path(L"\\\\?\\" + root.native());
#endif
    check(qilin::host::lock_user_folder(0), "once let go (a restart), it can be taken again");
    qilin::host::unlock_user_folder();
    std::error_code ec;
    fs::remove_all(root, ec);
    std::puts(g_failures ? "FAILED" : "all passed");
    return g_failures ? 1 : 0;
}
