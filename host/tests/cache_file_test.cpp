#include "qilin/host/cache_file.hpp"

#include <array>
#include <condition_variable>
#include <mutex>
#include <cstdio>
#include <fstream>
#include <string>
#include <chrono>
#include <iterator>
#include <thread>
#include <vector>
#ifdef _WIN32
#include <process.h>
#else
#include <unistd.h>
#endif

namespace {
int failures = 0;
void check(bool ok, const char* message) {
    if (!ok) { std::fprintf(stderr, "FAIL: %s\n", message); ++failures; }
}
std::string read(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}
}

int main() {
    namespace fs = std::filesystem;
    namespace cache = qilin::host::cache_file;
    // Named by the process too: the clock alone (100 ns steps on Windows, one clock for every process)
    // gave two copies started together, as parallel CTest runs do, the same folder.
#ifdef _WIN32
    const int pid = _getpid();
#else
    const int pid = static_cast<int>(getpid());
#endif
    const auto root = fs::temp_directory_path() / ("qilin-cache-file-" + std::to_string(pid) + "-" +
                                                   std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::error_code ec;
    if (!fs::create_directory(root, ec)) return 1;
    const auto path = root / fs::path(u8"cache-\u00e9-\u4fdd\u5b58.bin"), blocked = root / "blocked";
    check(cache::write(path, "old") && cache::write(path, "new") && read(path) == "new", "replace a cache completely");
    {
        // A link is written where it points (skipped where this account can't make one: Windows without developer mode).
        const auto link = root / "link.bin", target = root / "elsewhere.bin";
        std::error_code no;
        check(cache::write(target, "old"), "the link's target");
        fs::create_symlink(target, link, no);
        if (!no)
            check(cache::write(link, "new") && fs::is_symlink(fs::symlink_status(link)) && read(target) == "new",
                  "a cache that is a link is replaced where it points, and stays a link");
        fs::remove(link, no);
        fs::remove(target, no);
    }
    check(cache::append(path, "tail") && read(path) == "newtail", "append a whole key batch");
    auto bad_name = path.native();
    bad_name.push_back(fs::path::value_type{});
    bad_name += fs::path("ignored").native();
    const fs::path bad_path(bad_name);
    check(!cache::write(bad_path, "bad") && read(path) == "newtail",
          "a cache destination with an embedded NUL does not replace the file before it");
    check(cache::write(path, "newtail"), "restore the fixture before checking append");
    check(!cache::append(bad_path, "bad") && read(path) == "newtail",
          "a journal path with an embedded NUL does not append to the file before it");
    check(cache::write(path, "newtail"), "restore the fixture after checking invalid paths");
    check(fs::create_directory(blocked), "create blocked destination");
    check(!cache::write(blocked, "bad") && !cache::append(blocked, "bad") && fs::is_directory(blocked),
          "failed writes preserve their destination");
    check(!cache::write(root / "missing" / "cache", "bad") && read(path) == "newtail", "missing parent does not alter another cache");
    check(fs::remove(blocked), "remove blocked destination");
    check(cache::append(blocked, "retry") && read(blocked) == "retry", "failed destinations can be retried");
    std::string journal(2 * 65536 + 31, '\0');
    for (size_t i = 0; i < journal.size(); ++i) journal[i] = static_cast<char>(i % 251);
    check(cache::write(path, journal) && cache::append(path, "batch") && read(path) == journal + "batch",
          "a journal spanning multiple blocks is copied without changing binary data");
    {
        // The same bytes again aren't written again (the file keeps its time); others are, of the same length
        // too, and so is a file damaged since, whose seal is right.
        const fs::path sealed = root / "sealed.bin";
        const std::string pipelines(200000, 'p');
        std::string changed = pipelines;
        changed[150000] = 'q';
        const auto set_old = [&] {
            const auto old = fs::file_time_type::clock::now() - std::chrono::hours(5);
            fs::last_write_time(sealed, old);
            return fs::last_write_time(sealed);
        };
        const auto holds = [&](const std::string& bytes) { return cache::unsealed(read(sealed)) == std::string_view(bytes); };
        check(cache::write_sealed(sealed, pipelines) && holds(pipelines), "a sealed file is written");
        auto old = set_old();
        check(cache::write_sealed(sealed, pipelines) && fs::last_write_time(sealed) == old, "the same bytes aren't written again");
        check(cache::write_sealed(sealed, changed) && fs::last_write_time(sealed) != old && holds(changed), "others of that length are");
        std::fstream(sealed, std::ios::binary | std::ios::in | std::ios::out).seekp(100000).put('x');
        old = set_old();
        check(cache::write_sealed(sealed, changed) && fs::last_write_time(sealed) != old && holds(changed), "a damaged file is written again");
        fs::remove(sealed, ec);
    }
    const std::string first(10000, 'a'), second(10000, 'b');
    bool first_ok = false, second_ok = false;
    std::thread a([&] { first_ok = cache::write(path, first); });
    std::thread b([&] { second_ok = cache::write(path, second); });
    a.join(); b.join();
    const auto result = read(path);
    check(first_ok && second_ok && (result == first || result == second), "concurrent replacements use separate temporaries");
    {
        const auto parallel = root / "parallel-journal.bin";
        constexpr size_t writers = 6, batches = 4, bytes_per_batch = 4096;
        std::array<bool, writers> ok{};
        std::array<size_t, batches> ready{};
        std::mutex start_mutex;
        std::condition_variable start;
        std::vector<std::thread> threads;
        for (size_t i = 0; i < writers; ++i) {
            threads.emplace_back([&, i] {
                const std::string batch(bytes_per_batch, static_cast<char>('a' + i));
                ok[i] = true;
                for (size_t j = 0; j < batches; ++j) {
                    {
                        std::unique_lock lock(start_mutex);
                        if (++ready[j] == writers) start.notify_all();
                        else start.wait(lock, [&] { return ready[j] == writers; });
                    }
                    ok[i] = cache::append(parallel, batch) && ok[i];
                }
            });
        }
        for (auto& thread : threads) thread.join();
        const auto combined = read(parallel);
        std::array<size_t, writers> seen{};
        bool complete = combined.size() == writers * batches * bytes_per_batch;
        for (size_t offset = 0; complete && offset < combined.size(); offset += bytes_per_batch) {
            const auto id = static_cast<size_t>(combined[offset] - 'a');
            if (id >= writers || combined.compare(offset, bytes_per_batch,
                                                    std::string(bytes_per_batch, combined[offset])) != 0) {
                complete = false;
                break;
            }
            ++seen[id];
        }
        for (size_t i = 0; i < writers; ++i) complete = complete && ok[i] && seen[i] == batches;
        check(complete, "simultaneous appenders each publish all of their complete batches");
        fs::remove(parallel, ec);
    }
#ifdef _WIN32
    {
        const auto long_root = fs::path(L"\\\\?\\" + root.native());
        std::vector<fs::path> folders;
        fs::path current = long_root;
        for (int i = 0; i < 5; ++i) {
            current /= std::string(48, 'd');
            if (!fs::create_directory(current, ec)) break;
            folders.push_back(current);
        }
        const auto cache_path = current / "journal.bin";
        const fs::path ordinary(cache_path.native().substr(4));
        check(folders.size() == 5 && ordinary.native().size() > 260, "create a cache fixture beyond the Windows path limit");
        check(folders.size() == 5 && cache::write(ordinary, "long") &&
                  cache::append(ordinary, " path") && read(cache_path) == "long path",
              "cache replacement and append accept a long Windows path without a verbatim prefix");
        fs::remove(cache_path, ec);
        for (auto it = folders.rbegin(); it != folders.rend(); ++it) fs::remove(*it, ec);
    }
#endif
    // Those a program left by ending while it wrote: gone with the next write once old, and nothing else.
    const auto left = [&](const fs::path& name, int hours) {
        std::ofstream(root / name) << "left";
        fs::last_write_time(root / name, fs::file_time_type::clock::now() - std::chrono::hours(hours));
    };
    left(".qilin.tmp.cache.123.0", 2), left(".qilin.tmp.cache.123.1", 0);
    const char* const others[] = {".qilin.tmp.cache.123", ".qilin.tmp.cache.123.1.bin", ".qilin.tmp.cache.a.1", "save.gci", "pipelines.bin.tmp"};
    for (const char* name : others) left(name, 2);
    check(cache::write(path, "again"), "write beside what another program left");
    check(!fs::exists(root / ".qilin.tmp.cache.123.0"), "an old temporary is removed");
    check(fs::exists(root / ".qilin.tmp.cache.123.1"), "a young one, perhaps being written, stays");
    for (const char* name : others) check(fs::exists(root / name) && fs::remove(root / name), "a file of another name stays, however old");
    // The same without a write, and those named as they once were: once a day old, their program ended.
    // (400000004: no program's number.)
    left("pipelines.bin.tmp.400000004.0", 25), left("pipelines.bin.tmp.400000004.1", 2), left("pipelines.bin.tmp.bak", 25), left("save.gci.tmp.400000004.0", 25);
    left(".qilin.tmp.cache.124.0", 2);
    cache::clear_abandoned(path);
    check(!fs::exists(root / "pipelines.bin.tmp.400000004.0") && !fs::exists(root / ".qilin.tmp.cache.124.0"), "old temporaries are cleared, by either name");
    for (const char* name : {"pipelines.bin.tmp.400000004.1", "pipelines.bin.tmp.bak", "save.gci.tmp.400000004.0"})
        check(fs::exists(root / name) && fs::remove(root / name), "a young one and other files stay");
    fs::remove(root / ".qilin.tmp.cache.123.1", ec);
    // The seal: a driver's pipeline cache given back only as it was written.
    check(cache::write_sealed(path, "pipelines") && cache::unsealed(read(path)) == "pipelines", "a sealed file gives back its bytes");
    {
        std::string damaged = read(path);
        damaged.back() = static_cast<char>(damaged.back() ^ 1);
        const std::string cut = read(path).substr(0, damaged.size() - 1);
        check(!cache::unsealed(damaged) && !cache::unsealed(cut) && !cache::unsealed(cut.substr(0, 20)), "a changed or cut one gives nothing");
        const auto whole = cache::read_sealed(path);
        check(whole.bytes == "pipelines" && whole.size == 9 + 32, "a sealed file read whole");
        check(cache::read_sealed(root / "not there").size == 0, "one that isn't there");
        const auto other = root / "damaged";
        std::ofstream(other, std::ios::binary) << damaged;
        const auto spoilt = cache::read_sealed(other);
        check(spoilt.bytes.empty() && spoilt.size == damaged.size(), "a damaged one gives nothing, but says it is there");
        fs::remove(other, ec);
        check(cache::unsealed("an earlier version's") == "an earlier version's" && cache::unsealed("") == "", "one without the seal is taken as it is");
    }
    {
        const auto old = fs::file_time_type::clock::now() - std::chrono::hours(5);
        fs::last_write_time(path, old, ec);
        const auto before = fs::last_write_time(path);
        check(cache::write_sealed(path, "pipelines") && fs::last_write_time(path) == before, "the same bytes aren't written again");
        check(cache::write_sealed(path, "pipelineS") && fs::last_write_time(path) != before && cache::unsealed(read(path)) == "pipelineS",
              "others of the same length are");
        std::string damaged = read(path);
        damaged.back() = 'x';
        std::ofstream(path, std::ios::binary).write(damaged.data(), static_cast<std::streamsize>(damaged.size()));
        check(cache::write_sealed(path, "pipelineS") && cache::unsealed(read(path)) == "pipelineS", "one damaged since is written again");
    }
    {
        // The older versions' temporaries: gone with the next write once a day old and their program ended,
        // and nothing else. (4000000 and more: no program's number.)
        const auto leave = [&](const std::string& name, int hours) {
            std::ofstream(root / name) << "left";
            fs::last_write_time(root / name, fs::file_time_type::clock::now() - std::chrono::hours(hours));
            return root / name;
        };
        const auto gone = leave("pipelines.bin.tmp.400000004.0", 25), gone_keys = leave("pipelines.keys.tmp.400000004.12", 25);
        const std::filesystem::path stay[] = {
            leave("pipelines.bin.tmp.400000004.1", 23), leave("pipelines.bin.tmp." + std::to_string(pid) + ".0", 25), leave("pipelines.bin", 999),
            leave("pipelines.keys", 999), leave("pipelines.bin.tmp.400000004", 25),
            leave("pipelines.bin.tmp.a.0", 25), leave("pipelines.bin.tmp.400000004.0.bin", 25), leave("save.gci.tmp.400000004.0", 25),
            leave("pipelines.bin.tmp.4000000040.0", 25)};
        check(cache::write(path, "beside") && !fs::exists(gone) && !fs::exists(gone_keys), "an older version's temporaries are removed");
        for (const auto& file : stay) check(fs::exists(file) && fs::remove(file), "a young one, a running program's and other files stay");
    }
    for (const auto& entry : fs::directory_iterator(root))
        check(entry.path().filename().native().find(fs::path(".tmp.").native()) == fs::path::string_type::npos, "no temporary files remain");
    fs::remove(path, ec);
    fs::remove(blocked, ec);
    fs::remove(root, ec);
    return failures ? 1 : 0;
}
