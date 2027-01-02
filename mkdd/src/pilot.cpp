// Development: a pilot for runs without a player (pilot.hpp). A race can't be
// driven by a script of timed presses, so the first port's stick can follow a
// path instead: the positions a kart passed through, taken from the game
// itself.
//   MKDD_PILOT_RECORD=<file>[:kart]  writes the kart's position (x z, a line every 10 frames) while a
//                                    race runs: kart 1 in a Grand Prix is one of the game's own drivers
//   MKDD_PILOT=<file>[,<file>...]    steers port 1's kart (kart 0) along such a path, closed into a lap;
//                                    the script still holds A. A file whose first line is `# course <hex>`
//                                    (the ECourseID the recording's `# race` line names) is taken for that
//                                    course; one without, for the race whose start it passes near. A race
//                                    with neither follows kart 1 live, along the trail it leaves (`follow`
//                                    in place of the files: always)
//   MKDD_PILOT_STEPS=<steps>         plays port 1 by the game's state instead of the clock (menus come up
//                                    seconds earlier or later from run to run, and a race ends when it
//                                    ends); MKDD_INPUT is then ignored for that port. Steps are separated
//                                    by ';' and taken in order, each `value:presses`:
//       value    <address>[><offset>...]=<n> or !<n>, as MKDD_WATCH reads it (hexadecimal): the step
//                begins half a second after the value is (or stops being) n; or +<seconds>: that long
//                after the step before it began
//       presses  MKDD_INPUT's items without times (A, Start, Stick:0:-110 ...), comma-separated, pressed
//                one after the other; `-` for none. After the last, `*` repeats it every 2.5 s until the
//                next step begins, `~` holds it but for a moment every 2.5 s (driving, and still a press
//                for whatever screen follows the race)
//   MKDD_DEMOS=<course>/<views>:<seconds>,...  the demonstration races the title starts when nobody plays, one after
//                                    the other on the courses given (ECourseID, hexadecimal: lap_book.cpp has the
//                                    sixteen, 34 to 36, 38, 3A and 3B are the battle courses, which need `b`): the
//                                    computer drives all eight karts. views: 1 to 4 players' views, or b: a battle of
//                                    four, whose karts stand still (the game has no drivers for it)
//   MKDD_COURSE=<course>[:<laps>]    every race played is on that course, of so many laps
// (Both for GM4E01 alone: they write to the game's own tables.)
// Positions are read through the supported build's addresses (names from the disc's map):
// RaceMgr::sRaceManager, KartCtrl's instance, its kart bodies and their position.
#include "pilot.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iomanip>
#include <limits>
#include <locale>
#include <sstream>
#include <string>
#include <vector>

#include "build.hpp"
#include "input_map.hpp"
#include "later.hpp"
#include "qilin/path.hpp"
#include "qilin/rt/file.hpp"
#include "qilin/rt/options.hpp"
#include "qilin/rt/system.hpp"

namespace mkdd {
namespace rt = qilin::rt;

namespace {
constexpr uint32_t kBodies = 0xA0, kBodyPosition = 0x23C;
// The running build's RaceMgr and KartCtrl instances, and GameAudio::Parameters::sRaceCourse (the race's ECourseID).
uint32_t race_manager() { return build::at("sRaceManager__7RaceMgr"); }
uint32_t kart_ctrl() { return build::at("mCtrl__8KartCtrl"); }
uint32_t race_course() { return build::at("sRaceCourse__Q29GameAudio10Parameters"); }

bool kart_position(uint32_t kart, float& x, float& z) {
    constexpr uint32_t first = 0x80000000u, end = 0x81800000u;
    const uint32_t ctrl = rt::peek32(kart_ctrl());
    const uint64_t slot = uint64_t{ctrl} + kBodies + 4 * uint64_t{kart};
    if (rt::peek32(race_manager()) == 0 || ctrl < first || slot + 4 > end) return false;
    const uint32_t body = rt::peek32(static_cast<uint32_t>(slot));
    if (body < first || body > end - kBodyPosition - 12) return false;
    const auto f = [](uint32_t a) { return std::bit_cast<float>(rt::peek32(a)); };
    x = f(body + kBodyPosition), z = f(body + kBodyPosition + 8);
    return std::isfinite(x) && std::isfinite(z);
}
}  // namespace

namespace {
struct Step {
    std::vector<uint32_t> path;  // empty: `wait` seconds after the step before
    double wait = 0;
    uint32_t value = 0;
    bool differs = false;
    std::vector<ScriptStep> presses;
    char mode = 0;  // '*', '~' or 0
    std::string text;
};
bool holds(const Step& s, uint32_t frames) {
    if (s.path.empty()) return frames >= s.wait * 60.0;
    const uint32_t a = guest_path_address(s.path, 4);
    return a && ((rt::peek32(a) == s.value) != s.differs);
}
std::vector<Step> parse_steps(std::string text) {
    std::vector<Step> out;
    while (!text.empty()) {
        const size_t semi = text.find(';');
        const std::string item = text.substr(0, semi);
        text = semi == std::string::npos ? "" : text.substr(semi + 1);
        if (item.empty()) continue;
        const auto bad = [&](const char* why) { rt::fatal(nullptr, "MKDD_PILOT_STEPS: \"%s\": %s", item.c_str(), why); };
        const std::string_view expression(item);
        Step step;
        step.text = item;
        const size_t colon = expression.find(':');
        if (expression.starts_with('+')) {
            if (colon == expression.npos) bad("expected +seconds:presses");
            const auto wait = rt::parse_finite_real(expression.substr(1, colon - 1));
            if (!wait || *wait < 0.0) bad("expected nonnegative seconds");
            step.wait = *wait;
        } else {
            const size_t condition = expression.find_first_of("=!");
            if (condition == expression.npos || colon == expression.npos || condition >= colon)
                bad("expected address[>offset...]=value:presses, in hexadecimal");
            std::string_view path = expression.substr(0, condition);
            for (;;) {
                const size_t next = path.find('>');
                const auto part = path.substr(0, next);
                const auto value = step.path.empty() ? rt::parse_integer<uint32_t>(part, 16) : rt::parse_hex_offset(part);
                if (!value) bad("expected an address or offset in hexadecimal");
                step.path.push_back(*value);
                if (next == path.npos) break;
                path.remove_prefix(next + 1);
            }
            const auto value = rt::parse_hex_offset(expression.substr(condition + 1, colon - condition - 1));
            if (!value) bad("expected a hexadecimal value, then : and the presses");
            step.differs = expression[condition] == '!';
            step.value = *value;
        }
        std::string presses(expression.substr(colon + 1));
        if (!presses.empty() && (presses.back() == '*' || presses.back() == '~')) step.mode = presses.back(), presses.pop_back();
        if (presses != "-") {
            std::string script, error;
            for (size_t from = 0, n = 0; from <= presses.size(); ++n) {
                const size_t comma = std::min(presses.find(',', from), presses.size());
                const size_t tenths = n * 6;
                script += (n ? "," : "") + presses.substr(from, comma - from) + "@" +
                          std::to_string(tenths / 10) + "." + std::to_string(tenths % 10);
                from = comma + 1;
            }
            if (!parse_input_script(script, step.presses, error)) bad(error.c_str());
        }
        out.push_back(std::move(step));
    }
    return out;
}
}  // namespace

// With steps, the path is followed only during a step that drives (`~`): the screens after a
// race still have a kart and a held A, and backing out of "being stuck" there would press B.
bool g_driving = true;

namespace {
const bool g_demos = std::getenv("MKDD_DEMOS") != nullptr;
uint16_t g_demo_buttons = 0;  // the first port's, while the demonstrations are shown
}  // namespace
// Port 1's pad by MKDD_PILOT_STEPS.
bool pilot_pad(GcPad& pad) {
    if (g_demos) {
        pad = GcPad{true, g_demo_buttons, 0, 0, 0, 0, 0, 0};
        return true;
    }
    static const char* text = std::getenv("MKDD_PILOT_STEPS");
    if (!text) return false;
    g_driving = false;
    static const std::vector<Step> steps = parse_steps(text);
    static size_t next = 0;        // the step waited for; the one before it is being played
    static uint32_t frames = 0;    // since that one began
    pad = GcPad{true, 0, 0, 0, 0, 0, 0, 0};
    if (next < steps.size() && holds(steps[next], frames)) {
        rt::log("pilot: step %zu (%s)", next + 1, steps[next].text.c_str());
        ++next;
        frames = 0;
    }
    const double t = frames++ / 60.0 - 0.5;
    if (next == 0) return true;
    const Step& s = steps[next - 1];
    g_driving = s.mode == '~';
    if (s.presses.empty() || t < 0) return true;
    const double last = s.presses.back().at;
    if (t < last || !s.mode) {
        apply_input_script(s.presses, t, pad);
    } else {
        const double phase = std::fmod(t - last, 2.5);
        if (phase < (s.mode == '~' ? 2.2 : 0.2)) apply_input_script(s.presses, last, pad);
    }
    return true;
}

namespace {
constexpr uint32_t kApplication = 0x803CBDA0u, kScene = 0x803C9CE0u, kSequence = 0x803CBDB0u, kDemoCount = 0x803CB808u, kCourses = 0x803322E8u, kRaceInfoAt = 0x803B145Cu;
struct Demo {
    uint32_t course = 0, views = 1, frames = 0;
    bool battle = false;
};
std::vector<Demo> parse_demos(const char* text) {
    std::vector<Demo> out;
    for (std::string left = text ? text : ""; !left.empty();) {
        const size_t comma = left.find(',');
        const std::string one = left.substr(0, comma);
        left = comma == std::string::npos ? "" : left.substr(comma + 1);
        unsigned course = 0, seconds = 0;
        char views = 0;
        if (std::sscanf(one.c_str(), "%x/%c:%u", &course, &views, &seconds) != 3 || !((views >= '1' && views <= '4') || views == 'b') || seconds == 0)
            rt::fatal(nullptr, "MKDD_DEMOS: \"%s\" isn't course/views:seconds", one.c_str());
        out.push_back({course, views == 'b' ? 4u : uint32_t(views - '0'), seconds * 60, views == 'b'});
    }
    return out;
}
void set_courses(uint32_t course) {
    for (uint32_t i = 0; i < 16; ++i) rt::poke32(kCourses + 12 * i, course);
}

void demo_frame() {
    static const std::vector<Demo> demos = parse_demos(std::getenv("MKDD_DEMOS"));
    static size_t at = 0;
    static uint32_t frames = 0;
    static enum { title, loading, race } state = title;
    ++frames;
    g_demo_buttons = 0;
    if (at >= demos.size()) return;
    const Demo& d = demos[at];
    const uint32_t application = rt::peek32(kApplication);
    const uint16_t start = frames % 40 < 6 ? uint16_t(kGcStart) : uint16_t(0);
    if (state == title) {
        const uint32_t sequence = application == 0xA && rt::peek32(kScene) == 0 ? rt::peek32(kSequence) : 0;
        const uint32_t screen = sequence >= 0x80000000u && sequence < 0x81700000u ? rt::peek32(sequence + 0xC) : 0;
        if (application == 0xC || application == 8) g_demo_buttons = start;  // (the film, or the demonstration before)
        if (screen < 0x80000000u || screen >= 0x81700000u || rt::peek32(screen + 0x15C) != 1) return;
        set_courses(d.course);
        rt::poke16(kDemoCount, d.views == 1 ? 0 : 1);  // (one view or two: of three kinds the third is the first again)
        rt::poke32(screen + 0x170, 899);  // (a quarter of a minute without a press)
        rt::poke32(kRaceInfoAt + 0x28, 0);
        state = loading, frames = 0;
    } else if (state == loading) {
        if (application == 0xC) {  // (after three of them the title shows its film again)
            state = title;
            return;
        }
        if (!d.battle && d.views > 2 && application != 8 && rt::peek32(kRaceInfoAt + 0x28) != 0) {  // (as RaceInfo::setRace has it)
            rt::poke16(kRaceInfoAt + 0x20, uint16_t(d.views)), rt::poke16(kRaceInfoAt + 0x22, uint16_t(d.views));
            rt::poke16(kRaceInfoAt + 0x24, 2), rt::poke8(kRaceInfoAt, 1);
        }
        if (d.battle && application != 8 && rt::peek32(kRaceInfoAt + 0x28) != 0) {  // a balloon battle of four, one view each: nobody drives in it
            rt::poke32(kRaceInfoAt + 8, 4), rt::poke16(kRaceInfoAt + 0x1C, 4);
            rt::poke16(kRaceInfoAt + 0x20, 4), rt::poke16(kRaceInfoAt + 0x22, 4), rt::poke16(kRaceInfoAt + 0x24, 2), rt::poke8(kRaceInfoAt, 0);
        }
        if (application == 8 && rt::peek32(race_manager())) {
            state = race, frames = 0;
            rt::log("pilot: demonstration %zu: course %X, %u views", at + 1, d.course, unsigned(rt::peek16(kRaceInfoAt + 0x20)));
        }
    } else if (frames >= d.frames) {
        rt::log("pilot: demonstration %zu is over", at + 1);
        state = title, frames = 0, ++at;
        if (at == demos.size()) rt::log("pilot: no more demonstrations");
    } else if (application != 8) {
        rt::log("pilot: demonstration %zu ended by itself after %.1f s", at + 1, frames / 60.0);
        state = title, frames = 0, ++at;
    }
}
void course_frame() {
    static const char* const text = std::getenv("MKDD_COURSE");
    if (!text) return;
    static unsigned course = 0, laps = 0;
    static const int read = std::sscanf(text, "%x:%u", &course, &laps);
    if (read < 1) rt::fatal(nullptr, "MKDD_COURSE: \"%s\" isn't a course", text);
    set_courses(course);
    if (laps && rt::peek32(kApplication) != 8) rt::poke16(kRaceInfoAt + 0x1A, uint16_t(laps));
}
}  // namespace

void pilot_frame() {
    if (build::current().disc_id == "GM4E01") {
        if (g_demos) demo_frame();
        course_frame();
    }
    static const std::string spec = qilin::utf8_path(rt::environment_path("MKDD_PILOT_RECORD"));
    if (spec.empty()) return;
    static uint32_t kart = 0, frame = 0;
    static FILE* out = [] {
        std::string name = spec;
        if (const size_t colon = name.rfind(':'); colon != std::string::npos && colon > 1 && name.find_first_not_of("0123456789", colon + 1) == std::string::npos) {
            const auto index = rt::parse_integer<uint32_t>(std::string_view(name).substr(colon + 1));
            if (!index) rt::fatal(nullptr, "MKDD_PILOT_RECORD: invalid kart index in %s", name.c_str());
            kart = *index;
            name.resize(colon);
        }
        FILE* f = rt::open_file(qilin::native_path(name), "w");
        if (!f) rt::fatal(nullptr, "MKDD_PILOT_RECORD: can't write %s", name.c_str());
        return f;
    }();
    float x, z;
    static bool racing = false;
    static uint32_t recorded_course = 0;
    const bool now = kart_position(kart, x, z);
    if (now) {
        const uint32_t course = rt::peek32(race_course());
        if (!racing || course != recorded_course) {
            std::fprintf(out, "# race course %X\n", course);
            recorded_course = course;
            frame = 0;
        }
    }
    racing = now;
    if (!now || ++frame % 10) return;
    std::ostringstream line;
    line.imbue(std::locale::classic());
    line << std::fixed << std::setprecision(1) << x << ' ' << z << '\n';
    std::fputs(line.str().c_str(), out);
    std::fflush(out);
}
// The first port's stick, if the pilot has it: set in the status PADRead has just written.
void pilot_status(uint32_t status) {
    static const std::string name = qilin::utf8_path(rt::environment_path("MKDD_PILOT"));
    if (name.empty()) return;
    struct Point {
        float x, z;
    };
    struct Path {
        std::vector<Point> points;
        uint32_t course = 0;  // its ECourseID, from a first line `# course <hex>`; 0: not said
    };
    // (Several files, comma-separated: one per course. A race takes the one for its course, or else the one
    // that passes nearest its start; with none for the course and none near, it follows a computer driver.)
    static const std::vector<Path> paths = [] {
        std::vector<Path> all;
        for (std::string names = name; !names.empty();) {
            const size_t comma = names.find(',');
            const std::string one = names.substr(0, comma);
            names = comma == std::string::npos ? "" : names.substr(comma + 1);
            if (one == "follow") continue;  // (no file: follow kart 1 on every course)
            std::ifstream f(qilin::native_path(one), std::ios::binary);
            if (!f) rt::fatal(nullptr, "MKDD_PILOT: can't read %s", one.c_str());
            const size_t start = all.size();
            Path out;
            const auto save_path = [&] {
                if (out.points.size() >= 8) all.push_back(std::move(out));
                out = {};
            };
            std::string line;
            for (size_t n = 1; std::getline(f, line); ++n) {
                const std::string_view text = rt::trim_number(line);
                if (text.empty()) continue;
                constexpr std::string_view header = "# course ", recorded = "# race course ";
                if (text.starts_with(header) || text.starts_with(recorded)) {
                    const auto prefix = text.starts_with(header) ? header : recorded;
                    const auto course = rt::parse_integer<uint32_t>(text.substr(prefix.size()), 16);
                    if (!course) rt::fatal(nullptr, "MKDD_PILOT: %s:%zu has an invalid course ID", one.c_str(), n);
                    save_path();
                    out.course = *course;
                } else if (!text.starts_with('#')) {
                    std::istringstream fields{std::string(text)};
                    fields.imbue(std::locale::classic());
                    std::string x, z, extra;
                    if (!(fields >> x >> z) || (fields >> extra))
                        rt::fatal(nullptr, "MKDD_PILOT: %s:%zu needs two finite coordinates", one.c_str(), n);
                    const auto coordinate = [](std::string token) {
                        // Older recordings written under a decimal-comma locale used commas.
                        if (!token.contains('.')) std::ranges::replace(token, ',', '.');
                        return rt::parse_finite_real(token);
                    };
                    const auto cx = coordinate(std::move(x)), cz = coordinate(std::move(z));
                    constexpr float limit = std::numeric_limits<float>::max();
                    if (!cx || !cz || std::abs(*cx) > limit || std::abs(*cz) > limit)
                        rt::fatal(nullptr, "MKDD_PILOT: %s:%zu needs two finite coordinates", one.c_str(), n);
                    out.points.push_back({static_cast<float>(*cx), static_cast<float>(*cz)});
                }
            }
            if (!f.eof() || f.bad()) rt::fatal(nullptr, "MKDD_PILOT: can't finish reading %s", one.c_str());
            save_path();
            if (all.size() == start) rt::fatal(nullptr, "MKDD_PILOT: %s holds no complete path", one.c_str());
        }
        return all;
    }();
    // Following: the positions the computer driver in kart 1 passed through this race, every 10 frames.
    static std::vector<Point> trail;
    static bool following = false;
    static uint32_t trail_frames = 0;
    static size_t course = 0;
    static const float sign = [] { const char* e = std::getenv("MKDD_PILOT_SIGN"); return e && *e == '-' ? -1.0f : 1.0f; }();
    static float last_x = 0, last_z = 0, heading_x = 0, heading_z = 0;
    static size_t nearest = 0;
    static uint32_t reversing = 0;  // frames left of backing out
    static float mark_x = 0, mark_z = 0;
    static uint32_t since_mark = 0;
    static bool racing = false;
    float x, z;
    if (!g_driving || !kart_position(0, x, z)) {
        racing = false;
        return;
    }
    if (racing && (x - last_x) * (x - last_x) + (z - last_z) * (z - last_z) > 2000.0f * 2000.0f) racing = false;  // put somewhere else: a restart
    if (!racing) {  // a new race: the path for its course, else the one passing nearest, else follow kart 1
        const uint32_t id = rt::peek32(race_course());
        float best = 1e30f;
        following = true;
        for (size_t c = 0; c < paths.size(); ++c)
            if (paths[c].course && paths[c].course == id) course = c, following = false, best = 0;
        for (size_t c = 0; c < paths.size() && best > 0; ++c)
            for (const Point& p : paths[c].points)
                if (const float d = (p.x - x) * (p.x - x) + (p.z - z) * (p.z - z); !paths[c].course && d < best) best = d, course = c;
        if (best < 800.0f * 800.0f) following = false;
        trail.clear();
        trail_frames = 0;
        reversing = since_mark = 0;
        mark_x = x;
        mark_z = z;
        rt::log("pilot: a race on course %X: %s", id, following ? "no path for it, following kart 1" : "along a recorded path");
    }
    if (following && trail_frames++ % 10 == 0) {
        float fx, fz;
        if (kart_position(1, fx, fz) &&
            (trail.empty() || (fx - trail.back().x) * (fx - trail.back().x) + (fz - trail.back().z) * (fz - trail.back().z) > 50.0f * 50.0f))
            trail.push_back({fx, fz});
    }
    if (following && trail.empty()) return;
    const std::vector<Point>& path = following ? trail : paths[course].points;
    const size_t size = path.size();
    const auto distance2 = [&](size_t i) { return (path[i].x - x) * (path[i].x - x) + (path[i].z - z) * (path[i].z - z); };
    // (A recorded path is a closed lap; the trail is open, ending where kart 1 is now.)
    const auto ahead = [&](size_t n) { return following ? std::min(nearest + n, size - 1) : (nearest + n) % size; };
    if (!racing) {  // a new race: wherever the kart is on the path (following: the trail's start)
        nearest = 0;
        for (size_t i = 1; i < size && !following; ++i)
            if (distance2(i) < distance2(nearest)) nearest = i;
        heading_x = heading_z = 0;
    } else {  // along from where it was, never back
        for (size_t step = 1; step <= 6; ++step)
            if (distance2(ahead(step)) < distance2(nearest)) nearest = ahead(step), step = 0;
        const float dx = x - last_x, dz = z - last_z;
        if (dx * dx + dz * dz > 1.0f && !reversing) heading_x = dx, heading_z = dz;  // (not while backing out)
    }
    racing = true;
    last_x = x, last_z = z;
    // Stuck (against a wall, in the scenery): hardly moved in a second with A held. Back out for a
    // second and a half with B, then go on.
    const uint16_t buttons = rt::peek16(status);
    if (reversing) {
        --reversing;
        rt::poke16(status, static_cast<uint16_t>((buttons & ~0x0100u) | 0x0200u));
        rt::poke8(status + 2, 0);
        mark_x = x, mark_z = z, since_mark = 0;
        return;
    }
    if (!(buttons & 0x0100) || ++since_mark >= 60) {
        if ((buttons & 0x0100) && since_mark >= 60 && (x - mark_x) * (x - mark_x) + (z - mark_z) * (z - mark_z) < 150.0f * 150.0f)
            reversing = 90;
        mark_x = x, mark_z = z, since_mark = 0;
    }
    const Point& target = path[ahead(4)];
    const float tx = target.x - x, tz = target.z - z;
    if (heading_x == 0 && heading_z == 0) return;  // not moving yet: straight on
    const float angle = std::atan2(heading_x * tz - heading_z * tx, heading_x * tx + heading_z * tz);
    if (!std::isfinite(angle)) return;
    const long stick = std::lround(std::clamp(sign * angle * 200.0f, -100.0f, 100.0f));
    rt::poke8(status + 2, static_cast<uint8_t>(static_cast<int8_t>(stick)));
}

}  // namespace mkdd
