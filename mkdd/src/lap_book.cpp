#include "lap_book.hpp"

#include <algorithm>
#include <cstdio>
#include <ctime>
#include <iterator>
#include <mutex>

#include "build.hpp"
#include "qilin/host/file_worker.hpp"
#include "qilin/path.hpp"
#include "qilin/rt/file.hpp"
#include "qilin/rt/report.hpp"
#include "qilin/rt/system.hpp"

namespace mkdd::laps {

namespace rt = qilin::rt;

namespace {

// The game's numbers for the courses (ResMgr::getCrsArcName's, 801CE3C0), in the order of its cups.
struct Course {
    unsigned id;
    const char* name;
};
constexpr Course kCourses[] = {
    {0x24, "Luigi Circuit"}, {0x22, "Peach Beach"}, {0x21, "Baby Park"}, {0x32, "Dry Dry Desert"},
    {0x28, "Mushroom Bridge"}, {0x25, "Mario Circuit"}, {0x23, "Daisy Cruiser"}, {0x2A, "Waluigi Stadium"},
    {0x33, "Sherbet Land"}, {0x29, "Mushroom City"}, {0x26, "Yoshi Circuit"}, {0x2D, "DK Mountain"},
    {0x2B, "Wario Colosseum"}, {0x2C, "Dino Dino Jungle"}, {0x2F, "Bowser's Castle"}, {0x31, "Rainbow Road"}};
constexpr const char* kLevels[] = {"50cc", "100cc", "150cc", "Mirror"};
constexpr uint32_t kLongest = 5'999'999;  // 99:59.999, the game's own end (KartChecker::incTime)

bool in_ram(uint32_t a, uint32_t size) { return a >= 0x80000000u && a <= 0x81800000u - size; }

std::mutex g_mutex;
std::vector<Event> g_events;  // (g_mutex)

// KartChecker (801856F4, 80186868): a race with laps, how many, and what has been driven of them.
bool seen_of(uint32_t race, uint32_t info, unsigned player, Seen& out) {
    const uint32_t checker = rt::peek32(race + 0x48 + 4 * player);
    if (!in_ram(checker, 0xC0) || !(rt::peek16(checker) & 1)) return false;
    out.laps = rt::peek32(checker + 0x0C);
    const int lap = static_cast<int32_t>(rt::peek32(checker + 0x2C));
    const uint32_t times = rt::peek32(checker + 0x14);
    if (out.laps == 0 || out.laps > 20 || !in_ram(times, 4 * 20)) return false;
    out.lap = unsigned(std::clamp(lap, 0, int(out.laps)));
    out.times.clear();
    for (unsigned i = 0; i < out.lap; ++i) out.times.push_back(rt::peek32(times + 4 * i));
    out.over = *rt::guest_ptr(checker + 0x29) != 0;
    out.total = rt::peek32(checker + 0x84);
    out.place = rt::peek32(checker + 0x88);
    out.level = rt::peek32(info + 0x10);
    return true;
}

}  // namespace

std::vector<Event> Follow::look(unsigned player, const Seen& now) {
    std::vector<Event> out;
    if (now.lap < lap_ || (over_ && !now.over)) away();  // (started again)
    if (now.lap == 0) whole_ = true;
    Event e;
    e.player = player, e.course = now.course, e.level = now.level, e.players = now.players;
    for (; lap_ < now.lap; ++lap_) {
        // (A lap the game itself filled in, for who was not home when the others were, is no time driven.)
        const uint32_t ms = lap_ < now.times.size() ? now.times[lap_] : 0;
        if (!whole_ || ms == 0 || ms >= kLongest) {
            whole_ = false;
            continue;
        }
        e.lap = lap_ + 1, e.ms = ms;
        out.push_back(e);
    }
    if (now.over && !over_) {
        over_ = true;
        if (whole_ && now.lap == now.laps && now.total != 0 && now.total < kLongest) {
            e.lap = 0, e.ms = now.total, e.place = now.place, e.laps = now.times;
            out.push_back(e);
        }
    }
    return out;
}

void watch() {
    static Follow follow[4];
    struct Places {
        const qilin::Build* build = nullptr;
        uint32_t manager = 0;
    };
    static Places places;
    const auto& build = build::current();
    if (places.build != &build) places = {&build, build::at("sRaceManager__7RaceMgr")};
    const uint32_t race = rt::peek32(places.manager);
    const uint32_t info = in_ram(race, 0x80) ? rt::peek32(race + 0x38) : 0;
    const uint32_t course = in_ram(race, 0x80) ? rt::peek32(race + 0x44) : 0;
    const uint32_t mode = in_ram(info, 0x180) ? rt::peek32(info + 8) : 0;
    // Driven by the players themselves: no demonstration, no replay, no award scene.
    const bool ours = mode >= 1 && mode <= 7 && in_ram(course, 4) && rt::peek32(info + 0x28) == 0 && !(rt::peek16(race + 0x2C) & 1);
    const unsigned players = ours ? std::min<unsigned>(rt::peek16(info + 0x1E), 4) : 0;
    Seen now;
    for (unsigned i = 0; i < 4; ++i) {
        if (i >= players || !seen_of(race, info, i, now)) {
            follow[i].away();
            continue;
        }
        now.course = rt::peek32(course), now.players = players;
        if (!*course_name(now.course)) continue;
        if (std::vector<Event> events = follow[i].look(i, now); !events.empty()) {
            const std::lock_guard lock(g_mutex);
            std::move(events.begin(), events.end(), std::back_inserter(g_events));
        }
    }
}

std::vector<Event> take() {
    const std::lock_guard lock(g_mutex);
    return std::exchange(g_events, {});
}

const char* course_name(unsigned id) {
    for (const Course& c : kCourses)
        if (c.id == id) return c.name;
    return "";
}
const char* level_name(unsigned level) { return level < std::size(kLevels) ? kLevels[level] : ""; }

std::string time_text(uint32_t ms) {
    char text[32];
    std::snprintf(text, sizeof text, "%u:%02u.%03u", ms / 60000, ms / 1000 % 60, ms % 1000);
    return text;
}
uint32_t time_read(std::string_view text) {
    unsigned parts[3] = {}, at = 0, digits = 0;
    for (const char c : text) {
        if (c >= '0' && c <= '9') {
            if (++digits > 3) return 0;
            parts[at] = parts[at] * 10 + unsigned(c - '0');
        } else if (((at == 0 && c == ':') || (at == 1 && c == '.')) && digits != 0) {
            ++at, digits = 0;
        } else return 0;
    }
    return at == 2 && digits == 3 && parts[1] < 60 ? parts[0] * 60000 + parts[1] * 1000 + parts[2] : 0;
}

void Book::add_lap(const Event& lap) {
    uint32_t& best = best_[{lap.course, lap.level}].lap;
    if (lap.ms != 0 && (best == 0 || lap.ms < best)) best = lap.ms;
}
void Book::add(const Event& race) {
    Event lap = race;
    for (const uint32_t ms : race.laps) lap.ms = ms, add_lap(lap);
    Best& of = best_[{race.course, race.level}];
    uint32_t& best = of.race[race.laps.size()];
    if (race.ms != 0 && (best == 0 || race.ms < best)) best = race.ms;
    ++of.races;
}
uint32_t Book::best_lap(unsigned course, unsigned level) const {
    const auto at = best_.find({course, level});
    return at == best_.end() ? 0 : at->second.lap;
}
uint32_t Book::best_race(unsigned course, unsigned level, size_t laps) const {
    const auto at = best_.find({course, level});
    if (at == best_.end()) return 0;
    const auto race = at->second.race.find(laps);
    return race == at->second.race.end() ? 0 : race->second;
}
std::vector<Book::Row> Book::rows() const {
    std::vector<Row> out;
    for (const Course& c : kCourses)
        for (unsigned level = 0; level < std::size(kLevels); ++level) {
            const auto at = best_.find({c.id, level});
            if (at == best_.end() || at->second.races == 0) continue;
            // (The course's own number of laps is the one most races had: the longest, if they differ.)
            out.push_back({c.id, level, at->second.lap, at->second.race.empty() ? 0 : at->second.race.rbegin()->second, at->second.races});
        }
    return out;
}

// date,course,class,player,place,time,lap 1,lap 2,...
std::string line_of(const Event& race, std::string_view date) {
    std::string out(date);
    out += "," + std::string(course_name(race.course)) + "," + level_name(race.level) + "," + std::to_string(race.player + 1) + "," + std::to_string(race.place) +
           "," + time_text(race.ms);
    for (const uint32_t ms : race.laps) out += "," + time_text(ms);
    return out + "\n";
}
void Book::read(std::string_view text) {
    while (!text.empty()) {
        const size_t end = std::min(text.find('\n'), text.size());
        std::string_view line = text.substr(0, end);
        text.remove_prefix(std::min(end + 1, text.size()));
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        std::vector<std::string_view> parts;
        for (;;) {
            const size_t comma = line.find(',');
            parts.push_back(line.substr(0, comma));
            if (comma == std::string_view::npos) break;
            line.remove_prefix(comma + 1);
        }
        if (parts.size() < 7) continue;
        Event race;
        race.level = unsigned(std::size(kLevels));
        for (const Course& c : kCourses)
            if (parts[1] == c.name) race.course = c.id;
        for (unsigned i = 0; i < std::size(kLevels); ++i)
            if (parts[2] == kLevels[i]) race.level = i;
        race.ms = time_read(parts[5]);
        for (size_t i = 6; i < parts.size(); ++i) race.laps.push_back(time_read(parts[i]));
        // (A line that isn't one, the title's or one edited by hand, is passed over.)
        if (race.course == 0 || race.level == std::size(kLevels) || race.ms == 0 || std::count(race.laps.begin(), race.laps.end(), 0u) != 0) continue;
        add(race);
    }
}

std::filesystem::path book_file(const std::filesystem::path& folder) { return folder / "race-times.csv"; }
Book load_book(const std::filesystem::path& folder) {
    Book book;
    if (std::string text; rt::read_file(book_file(folder), text)) book.read(text);
    return book;
}
void append(const std::filesystem::path& folder, const Event& race) {
    char date[32] = "";
    const std::time_t now = std::time(nullptr);
    std::tm local{};
#if defined(_WIN32)
    localtime_s(&local, &now);
#else
    localtime_r(&now, &local);
#endif
    std::strftime(date, sizeof date, "%Y-%m-%d %H:%M", &local);
    qilin::host::file_writes().post([file = book_file(folder), line = line_of(race, date)]() -> std::string {
        std::error_code ec;
        const bool first = !std::filesystem::exists(file, ec);
        std::FILE* f = rt::open_file(file, "ab");
        const std::string text = (first ? "date,course,class,player,place,time,laps\n" : "") + line;
        const bool kept = f && std::fwrite(text.data(), 1, text.size(), f) == text.size();
        if (f && std::fclose(f) == 0 && kept) return {};
        rt::log("the race's times can't be added to %s", qilin::utf8_path(file).c_str());
        return {};
    });
}

}  // namespace mkdd::laps
