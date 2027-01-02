// The player's lap times. The game itself keeps only a time trial's best five; here every race driven to its end is a
// line of race-times.csv in the data folder (the date, the course, the class, the player, the place, the whole time and
// each lap), and each lap can be told against the best of that course and class as it is finished.
// The game's thread looks at the race (watch, from PADRead); the main thread takes what happened (take).
#pragma once

#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace mkdd::laps {

struct Event {
    unsigned player = 0;      // 0-3
    unsigned course = 0, level = 0;
    unsigned lap = 0;         // the lap just finished, from 1; 0: the race is over
    uint32_t ms = 0;          // that lap's time, or the whole race's
    unsigned place = 0;       // over: the place it ended in
    unsigned players = 1;
    std::vector<uint32_t> laps;  // over: each lap's
};

// What a player's race looks like now, as the game has it.
struct Seen {
    unsigned course = 0, level = 0, laps = 0, lap = 0, place = 0, players = 1;  // lap: those finished
    bool over = false;
    uint32_t total = 0;
    std::vector<uint32_t> times{};
};
// One player's race from look to look: what has happened since the last.
class Follow {
public:
    std::vector<Event> look(unsigned player, const Seen& now);
    void away() { lap_ = 0, over_ = false, whole_ = false; }  // no race: the next one starts afresh

private:
    unsigned lap_ = 0;
    bool over_ = false;
    bool whole_ = false;  // seen from its first lap on
};

void watch();                // the game's thread, each time it reads the controllers
std::vector<Event> take();   // the main thread

const char* course_name(unsigned id);  // "" for none that laps are driven on
const char* level_name(unsigned level);  // "50cc" ... "Mirror"
std::string time_text(uint32_t ms);      // "1:02.345"
uint32_t time_read(std::string_view text);  // 0 if it isn't one

// The file's lines, and the best of each course and class among them.
class Book {
public:
    void read(std::string_view text);
    void add(const Event& race);
    void add_lap(const Event& lap);
    uint32_t best_lap(unsigned course, unsigned level) const;
    uint32_t best_race(unsigned course, unsigned level, size_t laps) const;
    struct Row {
        unsigned course, level;
        uint32_t lap, race;
        unsigned races;
    };
    std::vector<Row> rows() const;  // by the game's order of courses

private:
    struct Best {
        uint32_t lap = 0;
        std::map<size_t, uint32_t> race;  // by the number of laps
        unsigned races = 0;
    };
    std::map<std::pair<unsigned, unsigned>, Best> best_;
};
std::string line_of(const Event& race, std::string_view date);
std::filesystem::path book_file(const std::filesystem::path& folder);
Book load_book(const std::filesystem::path& folder);
void append(const std::filesystem::path& folder, const Event& race);  // on the file thread

}  // namespace mkdd::laps
