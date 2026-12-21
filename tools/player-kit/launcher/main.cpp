// Play <Title>: the downloads' launcher on Windows, Linux and macOS, one
// program for every game (kit/game.txt names the game and says what it
// needs: ADOPTING.md). It finds the player's data, a disc image or a folder
// (chosen or dragged onto the window, remembered in the per-user data
// folder), builds the game from it the first time and after an update
// (build.hpp), starts it, and updates the download from GitHub's releases
// (update.hpp).
//
// A download with several games (game.txt's `games`) shows them as a list:
// each game with its state (not set up, building, ready), its own disc,
// Play, Remove (the built game goes, its saves and settings stay) and its
// build's progress. A disc dropped onto the window is identified and sets up
// whichever game it is. One build runs at a time; the others wait their
// turn. `--game <name>` (a game's own shortcut) starts that game straight
// away when it is ready; started from the list, a game that ends brings the
// list back. With game.txt's library_scan, the recompiler finds the games'
// discs in a folder the player chooses. A download of one game has no list:
// one game's screens, as before.
//
// game.txt's optional features: input = either (a file or a folder), with
// extract_disc_images (the kit's extractor unpacks an image first);
// prepare_shaders (after a build); crash_report ("Save crash report" when
// the game stops with an error); ios = 0 (no "Play on iPad" for a game).
//
// Drawn with Dear ImGui over SDL_Renderer, on Vulkan or in software (the
// project's graphics are Vulkan only).
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <deque>
#include <filesystem>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "build.hpp"
#include "crash_report.hpp"
#include "disc_image.hpp"
#include "file_dialog.hpp"
#include "imgui.h"
#include "imgui_impl_sdl3.h"
#include "imgui_impl_sdlrenderer3.h"
#include "input.hpp"
#include "kit.hpp"
#include "kit_text.hpp"
#include "launcher_dpi.hpp"
#include "launcher_fonts.hpp"
#include "launcher_input_widgets.hpp"
#include "launcher_window.hpp"
#include "platform.hpp"
#include "process.hpp"
#include "shortcut.hpp"
#include "tidy.hpp"
#include "update.hpp"
#include "vulkan_check.hpp"
#if defined(__APPLE__)
#include "apple_tools.hpp"  // Apple's compiler, checked before a build; the app's MoltenVK for the game
#include "ios_install.hpp"  // "Play on iPad", where the app has an iOS kit
#endif

namespace fs = std::filesystem;
using namespace qilin::launcher;

namespace {

// A game's state (a download of one game: the window's screen).
enum class Screen {
    Starting,    // checking the remembered input and the build
    NeedDisc,    // no usable disc (or folder) yet: not set up
    Waiting,     // its build waits for another's (several games)
    Building,
    BuildFailed,
    Ready,
    Playing,     // the window is hidden while the game runs
    GameFailed,
};

enum class UpdateState { Idle, Checking, Known, Offered, Installing, Failed };

fs::path path_from_utf8(const char* utf8) { return from_utf8(utf8); }

const ImVec4 kWarning(1.0f, 0.75f, 0.35f, 1.0f);
const ImVec4 kGood(0.55f, 0.9f, 0.55f, 1.0f);
const ImVec4 kQuiet(0.7f, 0.7f, 0.7f, 1.0f);

bool big_button(const char* label, float width = 0) {
    const ImGuiStyle& style = ImGui::GetStyle();
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(style.FramePadding.x * 2.5f, style.FramePadding.y * 2.0f));
    const bool pressed = ImGui::Button(label, ImVec2(width, 0));
    ImGui::PopStyleVar();
    return pressed;
}

// Next to the last item if `label`'s button fits on its line, else below it
// (`big`: a big_button's, with its wider padding).
void same_line_if_fits(const char* label, bool big = false) {
    const ImGuiStyle& style = ImGui::GetStyle();
    const float width = ImGui::CalcTextSize(label).x + style.FramePadding.x * (big ? 5.0f : 2.0f);
    const float right = ImGui::GetItemRectMax().x + style.ItemSpacing.x + width;
    // (The cursor is at the next line's start: the region's right edge is where it ends.)
    if (right <= ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x) ImGui::SameLine();
}

// Text that wraps at the window's edge, between words only. ImGui's own wrap also
// breaks after '.', ',' and ';', which split ".wbfs" into "(." and "wbfs"; so the
// lines are broken here, at spaces, and ImGui only splits a word wider than the
// window (a long path) further.
void wrapped(const std::string& text) {
    const float width = ImGui::GetContentRegionAvail().x - 1.0f;  // 1 px for rounding: ImGui mustn't break again
    std::string out;
    out.reserve(text.size());
    std::size_t line = 0;  // where the current line starts in `out`
    std::size_t at = 0;
    while (at < text.size()) {
        const std::size_t end = std::min(text.find_first_of(" \n", at), text.size());
        const std::string word = text.substr(at, end - at);
        if (out.size() > line && out.back() == ' ') {
            const std::string_view joined(out.data() + line, out.size() - line);
            const float wide = ImGui::CalcTextSize(joined.data(), joined.data() + joined.size()).x +
                               ImGui::CalcTextSize(word.c_str(), word.c_str() + word.size()).x;
            if (width > 0 && wide > width) {
                out.back() = '\n';
                line = out.size();
            }
        }
        out += word;
        if (end < text.size()) {
            out += text[end];
            if (text[end] == '\n') line = out.size();
        }
        at = end + 1;
    }
    ImGui::TextWrapped("%s", out.c_str());
}

void coloured(const ImVec4& colour, const std::string& text) {
    ImGui::PushStyleColor(ImGuiCol_Text, colour);
    wrapped(text);
    ImGui::PopStyleColor();
}

// A quiet line that wraps at the window's edge (a path or a sentence may be
// longer than the window is wide).
void quiet(const std::string& text) { coloured(kQuiet, text); }

// The build's progress bar: its words and how far it is.
std::pair<std::string, float> build_progress(const Kit& kit, const BuildProgress& build) {
    const Stage stage = build.stage;
    const int done = build.done;
    const int total = build.total;
    switch (stage) {
        case Stage::Checking: return {"Checking " + kit.the_input(), 0.01f};
        case Stage::Recompiling: {
            std::string label = kit.boot.empty() ? std::string("Recompiling into C++") : "Recompiling " + kit.boot + " into C++";
            if (total > 1) label += ": step " + std::to_string(std::min(done + 1, total)) + " of " + std::to_string(total);
            return {label, 0.01f + 0.06f * (total ? static_cast<float>(done) / static_cast<float>(total) : 0.0f)};
        }
        case Stage::Compiling:
            return {"Compiling " + std::to_string(done) + " of " + std::to_string(total),
                    0.08f + 0.87f * (total ? static_cast<float>(done) / static_cast<float>(total) : 0.0f)};
        case Stage::Linking: return {"Linking", 0.96f};
        case Stage::PreparingShaders: return {"Preparing shaders", 0.98f};
        case Stage::Done: return {"Done", 1.0f};
    }
    return {"", 0.0f};
}

// RecompLauncher invokes these modes with a managed data folder and no GUI.
int recomplauncher_main(bool prepare, int argc, char** argv) {
    const auto fail = [](const std::string& message) {
        std::fprintf(stderr, "%s\n", message.c_str());
        return 1;
    };
    const fs::path data = plain_path(from_utf8(environment("RECOMPLAUNCHER_DATA")));
    if (!data.is_absolute())
        return fail("RecompLauncher must supply an absolute RECOMPLAUNCHER_DATA folder.");

    auto loaded = load_kits(own_path(), data);
    if (!loaded) return fail(loaded.error());
    auto& kits = *loaded;
    const bool several = kits.size() > 1;

    std::string_view wanted;
    std::string_view save_env_option;
    std::optional<std::string_view> dolphin_option;  // --dolphin=<path>: recomplauncher.json's optional Dolphin row
    std::vector<std::pair<std::string_view, std::string_view>> picks;
    for (int i = 2; i < argc; ++i) {
        std::string_view arg(argv[i]);
        if (arg.starts_with("--dolphin=")) {
            if (dolphin_option) return fail("Specify --dolphin only once.");
            dolphin_option = arg.substr(10);  // empty: the row left unset
            continue;
        }
        if (arg.starts_with("--game=")) {
            if (!wanted.empty()) return fail("Specify --game only once.");
            wanted = arg.substr(7);
            if (wanted.empty()) return fail("Expected --game=<game id>.");
            continue;
        }
        if (arg.starts_with("--save-env=")) {
            if (!save_env_option.empty()) return fail("Specify --save-env only once.");
            const auto name = arg.substr(11);
            if (!name.ends_with("_SAVE_DIR") || name.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_") != std::string_view::npos)
                return fail("Invalid save folder environment variable.");
            save_env_option = name;
            continue;
        }
        if (!arg.starts_with("--disc=")) {
            // recomplauncher.json says what the frontend passes; a frontend may add
            // something of its own (macOS's -psn_ process number, a newer frontend's
            // option), which must not stop the game. A misspelling of one of ours does.
            for (const std::string_view ours : {"--disc", "--dolphin", "--game", "--save", "--recomplauncher"})
                if (arg.starts_with(ours)) return fail("Unknown RecompLauncher argument: " + std::string(arg));
            std::fprintf(stderr, "Ignoring an argument this launcher doesn't use: %s\n", std::string(arg).c_str());
            continue;
        }
        arg.remove_prefix(7);
        const auto split = arg.find(':');
        // An empty path is an input the player left unset (a frontend that fills
        // `{input:toyracer}` with nothing for a game they don't own): that game is
        // skipped below, as one without a disc, rather than failing the others.
        if (split == std::string_view::npos || split == 0)
            return fail("Expected --disc=<input id>:<path>.");
        auto id = arg.substr(0, split);
        if (!several && id == kits.front().game) id = "game";
        if ((several || id != "game") &&
            std::none_of(kits.begin(), kits.end(), [&](const Kit& kit) { return kit.game == id; }))
            return fail("This release has no game for input " + std::string(id) + ".");
        if (std::any_of(picks.begin(), picks.end(), [&](const auto& pick) { return pick.first == id; }))
            return fail("Specify only one disc for input " + std::string(id) + ".");
        picks.emplace_back(id, arg.substr(split + 1));
    }

    if (!wanted.empty()) {
        if (std::none_of(kits.begin(), kits.end(), [&](const Kit& kit) { return kit.game == wanted; }))
            return fail("This release has no game named " + std::string(wanted) + ".");
        if (!picks.empty() && std::none_of(picks.begin(), picks.end(), [&](const auto& pick) {
                return pick.first == (several ? wanted : "game");
            }))
            return fail("No disc argument was supplied for the selected game " + std::string(wanted) + ".");
    } else if (!prepare && several) {
        return fail("Choose a game in RecompLauncher.");
    }

    std::optional<DolphinTool> dolphin;
    if (!claim_folder(kits.front())) return fail("This folder's launcher is already open.");
    const std::string save_env = save_env_option.empty() ? "QILIN_SAVE_DIR" : std::string(save_env_option);
    bool finished = false;
    bool built_game = false;
    for (Kit& kit : kits) {
        if (!wanted.empty() && wanted != kit.game) continue;
        kit.work = kit.user / "work";
        const std::string_view input_id = several ? std::string_view(kit.game) : "game";
        const auto pick = std::find_if(picks.begin(), picks.end(), [&](const auto& item) { return item.first == input_id; });
        if (!picks.empty() && pick == picks.end()) continue;

        const auto disc = pick == picks.end() ? read_remembered_disc(kit) : std::optional(plain_path(from_utf8(pick->second)));
        if (!disc || disc->empty()) continue;
        std::error_code ec;
        fs::path input = fs::absolute(*disc, ec);
        if (ec) return fail("Couldn't resolve the game input: " + ec.message());

        const auto identity = build_identity(kit);
        if (!identity) return fail(identity.error());
        if (!prepare) {
            if (!fs::exists(long_path(input), ec))
                return fail("Your game input has moved. Choose it again in RecompLauncher setup.");
            if (!up_to_date(kit, *identity, input))
                return fail("Run RecompLauncher setup to build this version of the game from this input.");
            auto command = game_command(kit, input);
            if (!command) return fail(command.error());
#if defined(__APPLE__)
            command->environment = apple_game_environment(kit);
#endif
            std::erase_if(command->environment, [&](const auto& item) { return item.first == save_env; });
            command->environment.emplace_back(save_env, show(kit.user));
            const auto result = run(*command);
            if (!result) return fail("The game didn't start: " + result.error());
            return static_cast<int>(*result);
        }

        // A prepared game starts without Dolphin. Validate the frontend's
        // selection when setting up a game that uses disc images.
        if (!dolphin && dolphin_option && !dolphin_option->empty() && !kit.disc_images.empty()) {
            dolphin = dolphin_at(plain_path(from_utf8(*dolphin_option)));
            if (!dolphin) {
                std::printf("wrong-input dolphin That isn't Dolphin: pick Dolphin itself (Dolphin.exe, Dolphin.app or dolphin-emu) or the folder "
                            "holding it and DolphinTool, from %s.\n",
                            std::string(kDolphinDownload).c_str());
                return 1;
            }
            (void)remember_dolphin_tool(kit, *dolphin);
        }

        std::printf("progress 0 Checking %s\n", kit.title.c_str());
        std::fflush(stdout);
        // A disc image of another game, region or revision: said at once, before Dolphin unpacks it.
        if (const auto refused = refused_image({kit}, input)) {
            std::printf("wrong-input %s %s\n", std::string(input_id).c_str(), refused->message.c_str());
            return 1;
        }
        if (is_disc_image(kit, input) && !kit.extract_disc_images) {
            const std::string name = show(input.filename());
            if (!is_native_image(kit, input))
                std::printf("progress 0.005 %s: %s, a minute or two\n", std::string(kDolphinNote).c_str(), name.c_str());
            else
                std::printf("progress 0.005 Reading %s: a minute or two\n", name.c_str());
            std::fflush(stdout);
        }
        const Prepared prepared = prepare_input(kit, input, dolphin, true);
        if (!prepared.ok || prepared.input.empty()) {
            std::printf("wrong-input %s %s\n", std::string(input_id).c_str(), prepared.message.c_str());
            return 1;
        }
        input = prepared.input;
        const auto check = check_input(kit, input);
        if (!check.ok) {
            std::printf("wrong-input %s %s\n", std::string(input_id).c_str(), check.message.c_str());
            return 1;
        }

        // A different copy can be a different supported region or revision.
        // Rebuild when the input changes even if the kit itself is unchanged.
        const std::string input_path = show(input);
        const bool rebuild = !up_to_date(kit, *identity, input);
        if (rebuild) {
            BuildOptions options;
            options.check_input = false;  // checked above, with the launcher's input error protocol
#if defined(__APPLE__)
            const auto apple = check_apple_tools(kit);
            if (apple.result != AppleToolsCheck::Result::Ready) return fail(apple.message);
            options.game_environment = apple_game_environment(kit);
#endif
            options.game_environment.emplace_back(save_env, show(kit.user));
            BuildProgress progress;
            const std::atomic<bool> cancel{false};
            auto build = std::async(std::launch::async, [&] { return build_game(kit, input, progress, cancel, options); });
            std::pair<std::string, float> last;
            while (build.wait_for(std::chrono::milliseconds(250)) != std::future_status::ready) {
                const auto status = build_progress(kit, progress);
                if (status == last || status.second >= 1.0f) continue;
                last = status;
                std::printf("progress %.3f %s\n", static_cast<double>(status.second), status.first.c_str());
                std::fflush(stdout);
            }
            if (const auto result = build.get(); !result) return fail(result.error());
        }

        if (const auto saved = write_user_file(kit.disc_file(), input_path); !saved) return fail(saved.error());
        built_game |= rebuild;
        finished = true;
    }

    if (!finished) return fail("Choose your game input in RecompLauncher setup first.");
    std::puts(built_game ? "progress 1 Ready to play" : "progress 1 Already built");
    return 0;
}

// One game of the download, and where it is.
struct Game {
    Kit kit;
    Screen screen = Screen::Starting;
    Screen drawn = Screen::Starting;  // the screen last drawn (a new one gets the keyboard's focus)
    std::optional<fs::path> disc;
    std::string notice;               // what the last disc check or step said
    bool notice_good = false;
    std::string failure;              // BuildFailed's or GameFailed's text
    GameDiagnostics diagnostics;      // GameFailed: the end of the available game log
    bool shortcut = false;            // a shortcut (or menu entry) to it exists
    std::string shortcut_error;
    std::optional<unsigned long> exit_code;  // GameFailed: how the game stopped (crash_report)
    fs::path crash_report;                   // the report saved for it
    std::string crash_message;               // what saving it said
    std::vector<fs::path> found;             // library_scan: its discs in the folder scanned
};

class App {
public:
    App(SDL_Window* window, std::string wanted_game) : window_(window), wanted_game_(std::move(wanted_game)) {}

    void start() {
        auto loaded = load_kits(own_path());
        if (!loaded) {
            fail_start(loaded.error());
            return;
        }
        for (Kit& k : *loaded) {
            Game g;
            g.kit = std::move(k);
            games_.push_back(std::move(g));
        }
        const Kit& first = games_.front().kit;
        SDL_SetWindowTitle(window_, (first.download_title + " QilinRecomp").c_str());
        std::vector<Kit> kits;
        for (const Game& g : games_) kits.push_back(g.kit);
        run_task([this, kits] {
            // The old launcher may still own the folder during an update restart.
            // Wait on the worker so the new window can draw and handle Close.
            const Kit& owner = kits.front();
            bool claimed = claim_folder(owner);
            for (int attempt = 0; !claimed && !cancel_ && attempt < 30; ++attempt) {
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
                if (!cancel_) claimed = claim_folder(owner);
            }
            if (cancel_) return;
            if (!claimed) {
                post([this] { fail_start("This folder's launcher is already open."); });
                return;
            }
            clean_after_update(owner);
#if defined(_WIN32)
            post([this, available = has_arcade_companion(owner)] { arcade_companion_ = available; });
#endif
            // What older downloads unpacked over this one left behind.
            (void)tidy_folder(kits);
            struct Found {
                bool shortcut = false, ready = false;
                std::optional<fs::path> disc;
                InputCheck check;
            };
            std::vector<Found> found(kits.size());
            for (std::size_t i = 0; i < kits.size(); ++i) {
                const Kit& kit = kits[i];
                Found& f = found[i];
                f.shortcut = has_desktop_shortcut(kit);
                f.disc = read_remembered_disc(kit);
                // A game of several that isn't set up needs no identity yet.
                if (kits.size() == 1 || f.disc) {
                    auto identity = build_identity(kit);
                    if (!identity) {
                        post([this, why = identity.error()] { fail_start(why); });
                        return;
                    }
                    if (f.disc) {
                        f.check = check_input(kit, *f.disc);
                        if (f.check.ok) f.ready = up_to_date(kit, *identity, *f.disc);
                    }
                }
            }
            post([this, found] {
                for (std::size_t i = 0; i < found.size(); ++i) {
                    Game& g = games_[i];
                    const Found& f = found[i];
                    g.shortcut = f.shortcut;
                    if (!f.disc) {
                        g.screen = Screen::NeedDisc;
                        continue;
                    }
                    if (!f.check.ok) {
                        g.screen = Screen::NeedDisc;
                        g.notice = show(*f.disc) + ": " + f.check.message;
                        g.notice_good = false;
                        continue;
                    }
                    g.disc = *f.disc;
                    if (f.ready) {
                        g.screen = Screen::Ready;
                    } else {
                        // A new folder, an update or another CPU: build again.
                        std::error_code ec;
                        g.notice = fs::exists(g.kit.game_exe(), ec) ? "This version needs the game built again: a few minutes." : "";
                        g.notice_good = true;
                        g.screen = Screen::Waiting;
                        queue_.emplace_back(i, true);
                    }
                }
                if (!several()) return;
                // The keyboard's first stop: a game ready to play, else one to set up.
                for (const Screen screen : {Screen::Ready, Screen::NeedDisc})
                    for (std::size_t i = 0; i < games_.size() && focus_game_ < 0; ++i)
                        if (games_[i].screen == screen) focus_game_ = static_cast<int>(i);
                // A shortcut can start its game as soon as it is ready. If
                // this version needs a rebuild, put that game first.
                if (const int wanted = find_game(wanted_game_); wanted >= 0) {
                    focus_game_ = wanted;
                    const auto index = static_cast<std::size_t>(wanted);
                    if (games_[index].disc) {
                        shortcut_pending_ = wanted;
                        const auto waiting = std::ranges::find_if(queue_, [index](const auto& entry) { return entry.first == index; });
                        if (waiting != queue_.end()) std::rotate(queue_.begin(), waiting, waiting + 1);
                    }
                }
            });
        });
    }

    // Called every frame on the main thread.
    void frame() {
        take_dialog_result();
        std::function<void()> next;
        std::optional<std::pair<fs::path, int>> chosen;
        std::optional<fs::path> scan;
        {
            const std::lock_guard lock(mutex_);
            next = std::exchange(posted_, nullptr);
        }
        if (next) {
            in_post_ = true;
            next();
            in_post_ = false;
        }
        {
            const std::lock_guard lock(mutex_);
            // A completion can start a build or put the launcher in a failed
            // state. Process input against that state, and defer when another
            // completion arrived while this frame was applying the first.
            if (!posted_) {
                const bool ready_for_input = can_take_disc();
                const bool starting = !games_.empty() && games_.front().screen == Screen::Starting;
                if (ready_for_input) {
                    if (chosen_) chosen = std::exchange(chosen_, std::nullopt);
                    else if (!dropped_.empty()) {
                        chosen.emplace(std::move(dropped_.front()), -1);
                        dropped_.pop_front();
                    } else if (scan_chosen_) scan = std::exchange(scan_chosen_, std::nullopt);
                } else if (broken_ || (!several() && !starting)) {
                    // A multi-game download also keeps a choice during a build.
                    chosen_.reset();
                    dropped_.clear();
                }
            }
            disc_waits_ = chosen_.has_value() || !dropped_.empty();
        }
        if (chosen) take_disc(chosen->first, chosen->second);
        else if (scan) scan_folder(*scan);
        if (playing_ >= 0) watch_game();
        if (worker_.joinable() && !busy_) worker_.join();
        // The next build waiting its turn (not while "Play on iPad" builds).
        bool ios_busy = false;
#if defined(__APPLE__)
        ios_busy = ios_.busy();
#endif
        if (!busy_ && building_ < 0 && playing_ < 0 && !broken_ && !quit_ && !ios_busy &&
            (shortcut_pending_ >= 0 || !queue_.empty())) {
            bool pending = false;
            {
                const std::lock_guard lock(mutex_);
                pending = chosen_.has_value() || !dropped_.empty() || posted_;
            }
            if (!pending) {
                if (shortcut_pending_ >= 0 && games_[static_cast<std::size_t>(shortcut_pending_)].screen == Screen::Ready) {
                    play(static_cast<std::size_t>(shortcut_pending_));
                } else if (!queue_.empty()) {
                    const auto [index, use_cache] = queue_.front();
                    queue_.pop_front();
                    start_build(index, use_cache);
                }
            }
        }
    }

    void draw();

    // A file or folder explicitly chosen for a game, or for the only game.
    void offer_disc(fs::path path, int game = -1) {
        path = selection_path(std::move(path));
        const std::lock_guard lock(mutex_);
        chosen_ = {std::move(path), game};
    }

    void offer_drop(std::vector<fs::path> paths) {
        if (paths.empty()) return;
        for (auto& path : paths) path = selection_path(std::move(path));
        auto first = paths.front();
        // A disc descriptor is often dropped together with its tracks. Keep
        // the supported inputs, or one unknown path to explain the error.
        std::erase_if(paths, [this](const fs::path& path) { return !readable_input(path); });
        if (paths.empty()) paths.push_back(std::move(first));
        const std::lock_guard lock(mutex_);
        if (!several()) {
            dropped_.clear();
            paths.resize(1);
        }
        for (auto& path : paths)
            if (std::ranges::find(dropped_, path) == dropped_.end()) dropped_.push_back(std::move(path));
    }

    bool busy() const {
#if defined(__APPLE__)
        if (ios_.busy()) return true;
#endif
        return busy_ || playing_ >= 0;
    }
    bool playing() const { return playing_ >= 0; }
    bool want_quit() const { return quit_; }

    // Closing the window: stop what's running (the build's tools with it).
    void stop() {
        cancel_ = true;
        stop_build_tools();
        if (worker_.joinable()) worker_.join();
#if defined(__APPLE__)
        ios_.stop();
#endif
    }

private:
    SDL_Window* window_;
    std::string wanted_game_;   // --game: a game's own shortcut
    int shortcut_pending_ = -1; // an already configured shortcut game to play after startup
    std::vector<Game> games_;
    bool broken_ = false;       // the download itself is incomplete: only a message
    bool broken_drawn_ = false;
    std::string broken_text_;
    bool quit_ = false;
    std::string dialog_error_;             // why the game's chooser needs a path typed or pasted
    std::string typed_path_;
    int typed_game_ = -1;                   // whose native file chooser couldn't open
    std::shared_ptr<FileDialog> dialog_;     // one at a time, even on non-modal platforms
    std::optional<fs::path> scan_chosen_;   // (with mutex_) the folder chosen to scan
    bool fitted_list_ = false;              // several games: the window grown once to show the whole list
    std::string scan_notice_;               // what the last scan found
    bool scan_notice_good_ = true;
    std::string open_failure_;              // why the last "Show build.log" (or a folder) couldn't be opened

    // Several games: one build at a time, the rest waiting in turn.
    std::deque<std::pair<std::size_t, bool>> queue_;  // (game, use the cache)
    int building_ = -1;          // the game being built (or waiting for Apple's compiler)
    int playing_ = -1;           // the game running
    int focus_game_ = -1;        // a list: the game whose first button gets the keyboard's focus
    int confirm_remove_ = -1;    // a list: the game whose Remove asks to be sure
    std::string list_notice_;    // a list: what the last dropped disc's check said
    bool list_notice_good_ = false;
    bool in_post_ = false;       // running a task's result: the task is over
    bool disc_waits_ = false;    // a list: a disc was given while a build runs, and waits for it

    BuildProgress build_;
    std::optional<Process> game_;

    const bool frontend_updates_ = updates_managed();
    UpdateState update_ = UpdateState::Idle;
    UpdateState drawn_update_ = UpdateState::Idle;
    std::string update_message_;
    std::optional<Release> release_;
    UpdateProgress download_;

    std::mutex mutex_;
    std::function<void()> posted_;          // the worker's result, run on the main thread
    std::optional<std::pair<fs::path, int>> chosen_;
    std::deque<fs::path> dropped_;  // with mutex_, inputs from completed drag operations
    std::atomic<bool> busy_{false};
    std::atomic<bool> cancel_{false};
    std::thread worker_;
#if defined(__APPLE__)
    AppleTools apple_tools_;
    IosInstall ios_;
    int ios_game_ = -1;  // the game "Play on iPad" is open for
#endif
#if defined(_WIN32)
    bool arcade_companion_ = false;
#endif

    bool several() const { return games_.size() > 1; }
    static fs::path selection_path(fs::path path) {
        if (!path.has_filename() && path.has_relative_path()) path = path.parent_path();
        if (auto absolute = absolute_input_path(path)) return std::move(*absolute);
        return path;
    }
    // A path some game of the download reads as its input (by its name, or a folder where one is taken).
    bool readable_input(const fs::path& path) const {
        std::error_code ec;
        const auto status = fs::status(long_path(path), ec);
        const bool folder = fs::is_directory(status);
        if (ec || (!folder && !fs::is_regular_file(status))) return false;
        return std::any_of(games_.begin(), games_.end(), [&](const Game& g) {
            if (folder) return g.kit.input != InputKind::File;
            return (g.kit.input != InputKind::Folder && input_name_ok(g.kit, path)) || is_disc_image(g.kit, path) ||
                   input_folder_for(g.kit, path).has_value();
        });
    }
    bool task_running() const { return busy_ && !in_post_; }

    int find_game(const std::string& name) const {
        for (std::size_t i = 0; i < games_.size(); ++i)
            if (games_[i].kit.game == name) return static_cast<int>(i);
        return -1;
    }

    // "Show build.log" and the crash report's folder: what the system says if it can't.
    void show_file(const fs::path& path) {
        const auto opened = open_with_system(path);
        open_failure_ = opened ? std::string() : "Can't open it: " + opened.error() + ".";
    }

    void fail_start(std::string why) {
        broken_ = true;
        broken_text_ = std::move(why);
    }

    // One task at a time on the worker thread; its result is posted back.
    void run_task(std::function<void()> task) {
        if (worker_.joinable()) worker_.join();
        busy_ = true;
        worker_ = std::thread([this, job = std::move(task)] {
            job();
            busy_ = false;
        });
    }
    void post(std::function<void()> f) {
        const std::lock_guard lock(mutex_);
        // One not yet run (a task that ended in the same frame as the queued build it let start,
        // which then failed at once) runs first: overwritten, its result was lost and its notice
        // stayed ("Looking for discs...").
        if (posted_) posted_ = [earlier = std::move(posted_), later = std::move(f)] { earlier(); later(); };
        else posted_ = std::move(f);
    }

    // (With mutex_ held.)
    bool can_take_disc() const {
#if defined(__APPLE__)
        if (ios_.busy()) return false;
#endif
        if (broken_ || busy_ || playing_ >= 0 || games_.empty()) return false;
        if (several()) return building_ < 0;
        const Screen screen = games_.front().screen;
        return screen == Screen::NeedDisc || screen == Screen::Ready || screen == Screen::BuildFailed || screen == Screen::GameFailed;
    }

    void take_disc(const fs::path& disc, int preferred) {
        std::vector<Kit> kits;
        for (const Game& g : games_) kits.push_back(g.kit);
        const auto preparing = preparation_kit(kits, disc, preferred);
        const Kit& source = kits[preparing];
        const std::string name = show(disc.filename());
        const std::string checking = !is_disc_image(source, disc) ? "Checking " + name + "..."
                                     : source.extract_disc_images ? "Extracting " + name + ": a minute or two..."
                                     : is_native_image(source, disc) ? "Reading " + name + ": a minute or two..."
                                                                                   : std::string(kDolphinNote) + ": " + name + ", a minute or two...";
        if (!several()) {
            games_.front().notice = checking;
            games_.front().notice_good = true;
        } else if (preferred >= 0) {
            games_[static_cast<std::size_t>(preferred)].notice = checking;
            games_[static_cast<std::size_t>(preferred)].notice_good = true;
        } else {
            list_notice_ = checking;
            list_notice_good_ = true;
        }
        run_task([this, disc, preferred, kits, preparing] {
            // A disc image of none of the games is said at once, before Dolphin
            // unpacks it; else it is unpacked by Dolphin first, and its folder is the input.
            const std::optional<InputCheck> refused = refused_image(kits, disc, preferred);
            const Prepared prepared = refused ? Prepared{{}, false, false, refused->message} : prepare_input(kits[preparing], disc);
            const fs::path input = prepared.input;
            Routed routed;
            if (input.empty()) {
                routed.check.ok = prepared.ok;
                routed.check.message = prepared.message;
            } else {
                routed = identify_input(kits, input, preferred);
            }
            std::expected<std::string, std::string> identity = std::string();
            bool ready = false;
            if (routed.game >= 0) {
                const Kit& kit = kits[static_cast<std::size_t>(routed.game)];
                identity = build_identity(kit);
                if (identity) ready = up_to_date(kit, *identity, input);
            }
            post([this, input, preferred, routed, identity, ready] {
                if (!identity) {
                    fail_start(identity.error());
                    return;
                }
                const InputCheck& check = routed.check;
                if (routed.game < 0) {
                    if (!several()) {
                        Game& g = games_.front();
                        g.notice = check.message;
                        g.notice_good = check.ok;
                        if (!g.disc) g.screen = Screen::NeedDisc;
                    } else if (preferred >= 0) {
                        Game& g = games_[static_cast<std::size_t>(preferred)];
                        g.notice = check.message;
                        g.notice_good = check.ok;
                    } else {
                        list_notice_ = check.message;
                        list_notice_good_ = check.ok;
                    }
                    return;
                }
                const auto index = static_cast<std::size_t>(routed.game);
                Game& g = games_[index];
                const auto saved = write_user_file(g.kit.disc_file(), show(input));
                g.notice = check.message;
                g.notice_good = saved.has_value();
                if (!saved) g.notice += " (It can't be remembered: " + saved.error() + ".)";
                if (several()) {
                    // Leave the status at the top when the input was picked without this game's chooser.
                    list_notice_ = preferred >= 0 && static_cast<std::size_t>(preferred) == index ? std::string() : g.kit.title + ": " + g.notice;
                    list_notice_good_ = g.notice_good;
                    if (preferred >= 0 && static_cast<std::size_t>(preferred) != index) games_[static_cast<std::size_t>(preferred)].notice.clear();
                    focus_game_ = routed.game;
                }
                g.disc = input;
                if (ready) g.screen = Screen::Ready;
                else request_build(index, true);
            });
        });
    }

    // A build now, or (several games) when the one running is done.
    void request_build(std::size_t index, bool use_cache) {
        Game& g = games_[index];
        if (!g.disc) return;
        if (task_running() || building_ >= 0 || playing_ >= 0) {
            for (auto& waiting : queue_)
                if (waiting.first == index) {
                    waiting.second = waiting.second && use_cache;
                    return;
                }
            queue_.emplace_back(index, use_cache);
            g.screen = Screen::Waiting;
            return;
        }
        start_build(index, use_cache);
    }

    void start_build(std::size_t index, bool use_cache) {
        Game& g = games_[index];
        if (!g.disc) return;
        building_ = static_cast<int>(index);
#if defined(__APPLE__)
        if (!apple_tools_.ready(g.kit, [this, index, use_cache] { start_build(index, use_cache); })) return;
#endif
        g.screen = Screen::Building;
        cancel_ = false;
        run_task([this, index, kit = g.kit, disc = *g.disc, use_cache] {
            // No Vulkan 1.3 device: the game couldn't start, so don't build it.
            if (auto vulkan = check_vulkan(); !vulkan) {
                post([this, index, why = vulkan.error()] {
                    building_ = -1;
                    games_[index].screen = Screen::BuildFailed;
                    games_[index].failure = why;
                });
                return;
            }
            BuildOptions options;
            options.use_cache = use_cache;
#if defined(__APPLE__)
            options.game_environment = apple_game_environment(kit);
#endif
            const auto built = build_game(kit, disc, build_, cancel_, options);
            post([this, index, built] {
                building_ = -1;
                Game& done = games_[index];
                if (built) {
                    done.screen = Screen::Ready;
                    done.notice = "The game is built.";
                    done.notice_good = true;
                } else {
                    done.screen = Screen::BuildFailed;
                    done.failure = built.error();
                }
            });
        });
    }

    // A list: the built game goes (work/<game>, its object cache, the
    // remembered disc); its saves and settings stay.
    void remove(std::size_t index) {
        Game& g = games_[index];
        confirm_remove_ = -1;
        std::erase_if(queue_, [&](const auto& waiting) { return waiting.first == index; });
        g.notice = "Removing...";
        g.notice_good = true;
        run_task([this, index, kit = g.kit] {
            std::error_code ec;
            std::string problem;
            // If the remembered choice stays, the next startup will build it again.
            fs::remove(long_path(kit.disc_file()), ec);
            const bool unselected = !ec;
            if (unselected) {
                for (const fs::path& p : {kit.work, kit.cache()}) {
                    fs::remove_all(long_path(p), ec);
                    if (ec && problem.empty()) problem = show(p) + ": " + ec.message();
                }
            } else {
                problem = show(kit.disc_file()) + ": " + ec.message();
            }
            post([this, index, unselected, problem] {
                Game& done = games_[index];
                if (unselected) {
                    done.disc.reset();
                    done.screen = Screen::NeedDisc;
                    if (shortcut_pending_ == static_cast<int>(index)) shortcut_pending_ = -1;
                }
                if (!unselected) {
                    done.notice = "Couldn't clear the remembered " + done.kit.input_noun + " (" + problem + ").";
                } else if (problem.empty()) {
                    done.notice = "Removed. Its saves and settings are kept: choose the " + done.kit.input_noun + " again to play.";
                } else {
                    done.notice = "Not all of it could be removed (" + problem + "). Close the game if it's running, then try again.";
                }
                done.notice_good = problem.empty();
            });
        });
    }

    void play(std::size_t index) {
        Game& g = games_[index];
        if (!g.disc) return;
        shortcut_pending_ = -1;
        g.notice.clear();
        g.exit_code.reset();
        g.crash_report.clear();
        g.crash_message.clear();
        g.diagnostics = {};
        auto command = game_command(g.kit, *g.disc);
        if (!command) {
            g.screen = Screen::GameFailed;
            g.failure = command.error();
            return;
        }
        Command c = std::move(*command);
#if defined(__APPLE__)
        c.environment = apple_game_environment(g.kit);
#endif
        auto started = Process::start(c);
        if (!started) {
            g.screen = Screen::GameFailed;
            g.failure = "The game didn't start: " + started.error() + ".";
            return;
        }
        game_ = std::move(*started);
        g.screen = Screen::Playing;
        playing_ = static_cast<int>(index);
        SDL_HideWindow(window_);
    }

    void watch_game() {
        if (!game_ || game_->running()) return;
        const unsigned long code = game_->wait();
        game_.reset();
        Game& g = games_[static_cast<std::size_t>(playing_)];
        playing_ = -1;
        if (code == 0) {
            // The new build runs: the one kept in case it didn't can go.
            std::error_code ec;
            fs::remove(fs::path(g.kit.game_exe()).concat(L".previous"), ec);
            g.screen = Screen::Ready;
            // Started from the list: back to it. A game's own shortcut (or the
            // only game): done.
            if (!several() || !wanted_game_.empty()) {
                quit_ = true;
                return;
            }
            SDL_ShowWindow(window_);
            SDL_RaiseWindow(window_);
            return;
        }
        SDL_ShowWindow(window_);
        SDL_RaiseWindow(window_);
        g.screen = Screen::GameFailed;
        g.failure = "The game stopped with " + describe_exit(code) + ".";
        g.diagnostics = game_diagnostics(g.kit);
        g.exit_code = code;
    }

    // crash_report: the logs and the newest capture, packed for the player to send.
    void make_crash_report(std::size_t index) {
        Game& g = games_[index];
        if (!g.exit_code) return;
        g.crash_message = "Saving the crash report...";
        run_task([this, index, kit = g.kit, code = *g.exit_code] {
            auto saved = save_crash_report(kit, code);
            post([this, index, report = std::move(saved)] {
                Game& done = games_[index];
                if (report) {
                    done.crash_report = *report;
                    done.crash_message = "Saved " + show(report->filename()) + " in " + show(report->parent_path()) + ".";
                } else {
                    done.crash_message = "The crash report couldn't be saved: " + report.error() + ".";
                }
            });
        });
    }

    void draw_crash_report(Game& g, std::size_t index) {
        if (!g.kit.crash_report || !g.exit_code) return;
        if (g.crash_report.empty()) {
            if (ImGui::Button("Save crash report")) make_crash_report(index);
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Saves the game's logs and its newest capture on this computer, to send with a problem report.");
        } else if (ImGui::Button("Open the report's folder")) {
            show_file(g.crash_report.parent_path());
        }
        if (!g.crash_message.empty()) wrapped(g.crash_message);
    }

    // library_scan: the folder's discs, by game, from the recompiler.
    fs::path scan_folder_file() const { return games_.front().kit.shared_user() / "launcher-library-folder.txt"; }
    void choose_scan_folder() {
        if (dialog_) return;
        fs::path start;
        if (const auto saved = read_file(scan_folder_file(), 64 * 1024)) start = from_utf8(trim(*saved));
        std::error_code ec;
        if (!start.empty() && !fs::is_directory(long_path(start), ec)) start.clear();
        dialog_ = std::make_shared<FileDialog>(-1, true, start.empty() ? std::string() : show(start / ""));
        FileDialog::show(dialog_, window_, true);
    }
    void scan_folder(const fs::path& folder) {
        scan_notice_ = "Looking for discs in " + show(folder) + "...";
        scan_notice_good_ = true;
        run_task([this, folder, kit = games_.front().kit, remember = scan_folder_file()] {
            auto found = scan_library(kit, folder);
            if (found) (void)write_user_file(remember, show(folder));
            post([this, scanned = std::move(found)] {
                if (!scanned) {
                    scan_notice_ = scanned.error();
                    scan_notice_good_ = false;
                    return;
                }
                int count = 0;
                for (Game& g : games_) {
                    g.found.clear();
                    for (const LibraryDisc& disc : *scanned)
                        if (disc.game == g.kit.game) g.found.push_back(disc.path);
                    count += g.found.empty() ? 0 : 1;
                }
                scan_notice_ = count == 0 ? "No discs of these games there."
                                          : "Found discs for " + std::to_string(count) + (count == 1 ? " game." : " games.");
                scan_notice_good_ = count > 0;
            });
        });
    }

    void check_updates() {
        update_ = UpdateState::Checking;
        update_message_ = "Asking GitHub...";
        run_task([this, kit = games_.front().kit] {
            auto checked = check_for_update(kit);
            post([this, checked] {
                if (!checked) {
                    update_ = UpdateState::Failed;
                    update_message_ = checked.error();
                    return;
                }
                update_message_ = checked->message;
                release_ = checked->newer;
                update_ = release_ ? UpdateState::Offered : UpdateState::Known;
            });
        });
    }

    void install() {
        if (!release_) return;
        update_ = UpdateState::Installing;
        download_.received = 0;
        download_.total = 0;
        download_.verifying = false;
        download_.unpacking = false;
        download_.stopped = false;
        cancel_ = false;
        run_task([this, kit = games_.front().kit, release = *release_] {
            auto installed = install_update(kit, release, download_, cancel_);
            post([this, installed, stopped = download_.stopped.load()] {
                if (!installed) {
                    update_ = stopped ? UpdateState::Offered : UpdateState::Failed;
                    update_message_ = installed.error();
                    return;
                }
                // The new launcher sees the new version and builds the games set up again.
                const auto restarted = start_detached(*installed, wanted_game_);
                if (restarted) {
                    quit_ = true;
                } else {
                    update_ = UpdateState::Failed;
                    update_message_ = "Updated, but " + restarted.error() + ". Start " + show(installed->filename()) + " again to build the new version.";
                }
            });
        });
    }

    void take_dialog_result() {
        if (!dialog_) return;
        const auto result = dialog_->take();
        if (!result) return;
        const auto completed = std::exchange(dialog_, nullptr);
        if (completed->scan) {
            if (!result->path.empty()) {
                const std::lock_guard lock(mutex_);
                scan_chosen_ = from_utf8(result->path);
            } else if (result->error) {
                scan_notice_ = "Can't open the library folder chooser (" + *result->error + "). Choose each game's input separately.";
                scan_notice_good_ = false;
            }
        } else if (result->error) {
            dialog_error_ = *result->error;
            typed_game_ = completed->game;
        } else {
            dialog_error_.clear();
            if (!result->path.empty()) offer_disc(from_utf8(result->path), completed->game);
        }
    }

    // `folder`: a folder, where the kit also takes disc images (whose
    // chooser is a file's, its images first and any file after: Dolphin).
    void choose_disc(std::size_t index, bool folder = false) {
        if (dialog_) return;
        const Game& g = games_[index];
        const int target = several() ? static_cast<int>(index) : -1;
        std::string start_folder;
        // Not the data folder's unpacked discs: the player never chose that.
        if (g.disc && g.disc->parent_path() != g.kit.discs()) start_folder = show(g.disc->parent_path() / "");
        dialog_ = std::make_shared<FileDialog>(target, false, std::move(start_folder));
        const bool images = !g.kit.disc_images.empty();
        if ((g.kit.input == InputKind::Folder && (folder || !images)) || (g.kit.input == InputKind::Either && folder)) {
            FileDialog::show(dialog_, window_, true);
            return;
        }
        // The chooser's filters: game.txt's extensions (kept for the dialog's life).
        std::vector<std::string> extensions = images ? g.kit.disc_images : g.kit.input_extensions;
        if (g.kit.input == InputKind::Either && !extensions.empty()) {
            for (const std::string& inside : g.kit.input_inside) {
                std::string ext = show(from_utf8(inside).extension());
                if (ext.size() < 2) continue;
                ext.erase(0, 1);
                if (std::ranges::find(extensions, ext) == extensions.end()) extensions.push_back(ext);
            }
        }
        const std::string label = images ? "Disc image" : capitalised(g.kit.input_noun);
        dialog_->filters(label + " (" + list_extensions(extensions) + ")", extensions, images);
        FileDialog::show(dialog_, window_, false);
    }
    // "Choose your disc", "Choose your game folder"
    static std::string choose_label(const Kit& kit) { return "Choose your " + kit.input_noun; }
    static std::string another_label(const Kit& kit) { return "Choose another " + kit.input_noun; }
    static const char* thing(const Kit& kit) {
        if (kit.input == InputKind::Either) return kit.extract_disc_images ? "disc image or folder" : "file or folder";
        if (kit.input != InputKind::Folder) return "file";
        return kit.disc_images.empty() ? "folder" : "disc image or folder";
    }
    // A second button for a folder, where the first chooses a file (an image).
    static const char* folder_label(const Kit& kit) {
        if (!kit.disc_images.empty() || kit.extract_disc_images) return "Choose an extracted disc's folder";
        return kit.input == InputKind::Either ? "Choose a folder" : nullptr;
    }

    void draw_path_box(const Kit& kit);
    void draw_folder_choice(std::size_t index);
    void draw_disc_prompt(bool focus = false);
    void draw_update();
    void draw_one(bool focus_primary);
    void draw_list();
    void draw_row(std::size_t index);
};

// The native dialog failed: the path, typed or pasted.
void App::draw_path_box(const Kit& kit) {
    ImGui::Spacing();
    wrapped("Can't open the chooser (" + dialog_error_ + "). Type or paste the full path of your " + kit.input_noun + ".");
    const std::string use = "Use this " + std::string(thing(kit));
    ImGui::SetNextItemWidth(-ImGui::CalcTextSize(use.c_str()).x - ImGui::GetStyle().FramePadding.x * 4);
    const bool entered = player_path_input(typed_path_);
    ImGui::SameLine();
    if (ImGui::Button(use.c_str()) || entered) {
        const auto typed = pasted_path(typed_path_);
        if (!typed.empty()) offer_disc(from_utf8(typed), typed_game_);
    }
}

void App::draw_folder_choice(std::size_t index) {
    if (const char* label = folder_label(games_[index].kit)) {
        same_line_if_fits(label);
        if (ImGui::Button(label)) choose_disc(index, true);
    }
}

void App::draw_disc_prompt(bool focus) {
    const Kit& kit = games_.front().kit;
    wrapped("This download builds the game from your own " + kit.input_noun + ": " + kit.wanted() + ". " + kit.input_hint);
    ImGui::Spacing();
    if (focus) ImGui::SetKeyboardFocusHere();
    if (big_button(choose_label(kit).c_str())) choose_disc(0);
    ImGui::SameLine();
    ImGui::AlignTextToFramePadding();
    ImGui::TextColored(kQuiet, "or drag the %s onto this window.", thing(kit));
    if (const char* folder = folder_label(kit); folder && ImGui::Button(folder)) choose_disc(0, true);
}

void App::draw_update() {
    if (frontend_updates_) {
        ImGui::TextColored(kQuiet, "RecompLauncher keeps this game up to date.");
        return;
    }
    ImGui::Separator();
    const bool idle = !busy_;
    const bool building = building_ >= 0;
    const bool focus_update = idle && std::exchange(drawn_update_, update_) != update_;
    switch (update_) {
        case UpdateState::Offered: {
            std::string label = "Download and install";
            if (release_ && release_->asset_size > 0) label += " (" + show_bytes(static_cast<std::uintmax_t>(release_->asset_size)) + ")";
            wrapped(update_message_);
            ImGui::BeginDisabled(!idle || building);
            if (focus_update) ImGui::SetKeyboardFocusHere();
            if (ImGui::Button(label.c_str())) install();
            ImGui::SameLine();
            if (ImGui::Button("Not now")) update_ = UpdateState::Idle;
            ImGui::EndDisabled();
            return;
        }
        case UpdateState::Installing: {
            const std::uint64_t total = download_.total;
            const std::uint64_t got = download_.received;
            if (download_.unpacking) {
                ImGui::ProgressBar(-1.0f * static_cast<float>(ImGui::GetTime()), ImVec2(-1, 0), "Unpacking and installing...");
            } else {
                // Its size unknown (GitHub gave none): moving, not stuck at nothing.
                const bool verifying = download_.verifying;
                const std::string text = verifying ? "Verifying download..." :
                    "Downloading " + show_bytes(got) + (total ? " of " + show_bytes(total) : std::string());
                const float stop_width = ImGui::CalcTextSize("Stop").x + ImGui::GetStyle().FramePadding.x * 2 + ImGui::GetStyle().ItemSpacing.x;
                ImGui::ProgressBar(!verifying && total ? static_cast<float>(static_cast<double>(got) / static_cast<double>(total))
                                         : -1.0f * static_cast<float>(ImGui::GetTime()),
                                   ImVec2(-stop_width, 0), text.c_str());
                // The download can be stopped (install_update minds cancel_): nothing is changed then.
                ImGui::SameLine();
                ImGui::BeginDisabled(cancel_);
                if (ImGui::Button("Stop")) cancel_ = true;
                ImGui::EndDisabled();
            }
            return;
        }
        default: break;
    }
    const bool starting = std::any_of(games_.begin(), games_.end(), [](const Game& g) { return g.screen == Screen::Starting; });
    ImGui::BeginDisabled(!idle || building || !queue_.empty() || starting);
    if (ImGui::Button("Check for updates")) check_updates();
    ImGui::EndDisabled();
    if (!update_message_.empty()) {
        if (update_ == UpdateState::Failed) {
            coloured(kWarning, update_message_);
        } else {
            // Beside the button where it fits, else wrapped below it.
            if (ImGui::GetItemRectMax().x + ImGui::GetStyle().ItemSpacing.x + ImGui::CalcTextSize(update_message_.c_str()).x <=
                ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x) {
                ImGui::SameLine();
                ImGui::AlignTextToFramePadding();
            }
            quiet(update_message_);
        }
    }
}

void App::draw() {
    const ImGuiViewport* view = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(view->WorkPos);
    ImGui::SetNextWindowSize(view->WorkSize);
    ImGui::Begin("launcher", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                     ImGuiWindowFlags_NoBringToFrontOnFocus);
    const ImGuiStyle& style = ImGui::GetStyle();
    const Kit* first = games_.empty() ? nullptr : &games_.front().kit;
    ImGui::PushFont(nullptr, style.FontSizeBase * 1.6f);
    ImGui::TextUnformatted(first ? first->download_title.c_str() : "QilinRecomp");
    ImGui::PopFont();
    if (first && !first->version.empty()) {
        ImGui::SameLine();
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(kQuiet, "QilinRecomp %s", first->version.c_str());
    }
    ImGui::Separator();
    ImGui::Spacing();

    if (broken_) {
        coloured(kWarning, broken_text_);
        ImGui::Spacing();
        if (!std::exchange(broken_drawn_, true)) ImGui::SetKeyboardFocusHere();
        if (big_button("Quit")) quit_ = true;
        ImGui::End();
        return;
    }
    if (games_.empty()) {
        ImGui::End();
        return;
    }
#if defined(__APPLE__)
    const Kit& tools_kit = building_ >= 0 ? games_[static_cast<std::size_t>(building_)].kit : games_.front().kit;
    if (apple_tools_.draw(tools_kit)) {
        ImGui::End();
        return;
    }
    if (!several() && games_.front().screen == Screen::Ready && ios_.draw(games_.front().kit)) {
        ImGui::End();
        return;
    }
    if (several() && ios_game_ >= 0 && ios_.draw(games_[static_cast<std::size_t>(ios_game_)].kit)) {
        ImGui::End();
        return;
    }
#endif

    if (several()) {
        draw_list();
    } else {
        // The window stays open as its contents change, so give the new screen
        // a primary action even when no mouse has been used.
        Game& g = games_.front();
        const bool focus_primary = !busy_ && std::exchange(g.drawn, g.screen) != g.screen;
        draw_one(focus_primary);
        if (!dialog_error_.empty()) {
            ImGui::BeginDisabled(busy_);
            draw_path_box(g.kit);
            ImGui::EndDisabled();
        }
    }

#if defined(_WIN32)
    if (arcade_companion_) {
        ImGui::BeginDisabled(update_ == UpdateState::Installing);
        if (ImGui::Button("Play Mario Kart Arcade GP / GP 2 in Dolphin")) {
            const auto opened = open_arcade_companion(*first);
            open_failure_ = opened ? std::string() : "Can't open Mario Kart Arcade GP: " + opened.error() + ".";
        }
        ImGui::EndDisabled();
    }
#endif
    if (!open_failure_.empty()) coloured(kWarning, open_failure_);

    // The update line at the bottom.
    const float line = ImGui::GetFrameHeightWithSpacing() + style.ItemSpacing.y * 2;
    const float bottom = ImGui::GetWindowHeight() - style.WindowPadding.y - line * (update_ == UpdateState::Failed ? 2.5f : 1.0f);
    if (ImGui::GetCursorPosY() < bottom) ImGui::SetCursorPosY(bottom);
    draw_update();
    ImGui::End();
}

// A download of one game: its screens.
void App::draw_one(bool focus_primary) {
    const ImGuiStyle& style = ImGui::GetStyle();
    Game& g = games_.front();
    const Kit& kit = g.kit;
    const auto draw_notice = [&] {
        if (!g.notice.empty()) coloured(g.notice_good ? kGood : kWarning, g.notice);
    };
    switch (g.screen) {
        case Screen::Starting: wrapped("Checking the download and your " + kit.input_noun + "..."); break;
        case Screen::NeedDisc:
            if (!g.notice.empty()) {
                draw_notice();
                ImGui::Spacing();
            }
            ImGui::BeginDisabled(busy_);
            draw_disc_prompt(focus_primary);
            ImGui::EndDisabled();
            break;
        case Screen::Waiting: wrapped("Waiting to build the game..."); break;
        case Screen::Building: {
            if (!g.notice.empty()) wrapped(g.notice);
            const auto [label, fraction] = build_progress(kit, build_);
            ImGui::Spacing();
            wrapped("Building the game from your " + kit.input_noun + ". This happens once (and after an update): " + kit.build_time + ".");
            ImGui::Spacing();
            ImGui::ProgressBar(fraction, ImVec2(-1, 0), label.c_str());
            ImGui::Spacing();
            quiet("Your game files never leave this computer. Closing this window stops the build.");
            break;
        }
        case Screen::BuildFailed:
            coloured(kWarning, g.failure);
            draw_notice();
            ImGui::Spacing();
            ImGui::BeginDisabled(busy_);
            if (focus_primary) ImGui::SetKeyboardFocusHere();
            if (g.disc) {
                if (big_button("Try again")) request_build(0, true);
                same_line_if_fits("Show build.log", true);
            }
            if (big_button("Show build.log")) show_file(kit.build_log());
            ImGui::Spacing();
            draw_disc_prompt();
            ImGui::EndDisabled();
            break;
        case Screen::Ready: {
            draw_notice();
            if (const ShaderPreparation shaders = build_.shaders; kit.prepare_shaders && shaders != ShaderPreparation::NotRequested) {
                ImGui::TextColored(kQuiet, "%s", shaders == ShaderPreparation::Ready ? "Shader preparation finished." : "Shader preparation was skipped.");
                ImGui::SameLine();
                if (ImGui::SmallButton("Show build.log")) show_file(kit.build_log());
            }
            if (g.disc) quiet(capitalised(kit.input_noun) + ": " + show(*g.disc));
            ImGui::Spacing();
            ImGui::BeginDisabled(busy_);
            ImGui::PushFont(nullptr, style.FontSizeBase * 1.4f);
            if (focus_primary) ImGui::SetKeyboardFocusHere();
            if (big_button("  Play  ")) play(0);
            ImGui::PopFont();
            ImGui::Spacing();
            if (ImGui::Button(another_label(kit).c_str())) choose_disc(0);
            draw_folder_choice(0);
            same_line_if_fits("Build again from scratch");
            if (ImGui::Button("Build again from scratch")) {
                g.notice.clear();
                request_build(0, false);
            }
            if (!g.shortcut && shortcut_label()) {
                same_line_if_fits(shortcut_label());
                if (ImGui::Button(shortcut_label())) {
                    const auto made = make_desktop_shortcut(kit);
                    g.shortcut = made.has_value();
                    g.shortcut_error = made ? std::string() : "The shortcut couldn't be made: " + made.error() + ".";
                }
            }
#if defined(__APPLE__)
            if (g.disc && kit.ios && IosInstall::available(kit)) {
                same_line_if_fits("Play on iPad");
                if (ImGui::Button("Play on iPad")) ios_.open(kit, *g.disc);
            }
#endif
            ImGui::EndDisabled();
            if (!g.shortcut_error.empty()) coloured(kWarning, g.shortcut_error);
            ImGui::TextColored(kQuiet, "Or drag another %s onto this window.", thing(kit));
            break;
        }
        case Screen::Playing: break;
        case Screen::GameFailed:
            coloured(kWarning, g.failure);
            draw_notice();
            if (!g.diagnostics.text.empty()) {
                ImGui::TextColored(kQuiet, "End of %s", g.diagnostics.log_name.c_str());
                const float room = ImGui::GetContentRegionAvail().y - ImGui::GetFrameHeightWithSpacing() * 4;
                ImGui::BeginChild("errors", ImVec2(-1, room > 80 ? room : 80), ImGuiChildFlags_Borders);
                ImGui::TextUnformatted(g.diagnostics.text.c_str());
                ImGui::EndChild();
            }
            ImGui::Spacing();
            ImGui::BeginDisabled(busy_);
            if (focus_primary) ImGui::SetKeyboardFocusHere();
            if (big_button("Play again")) play(0);
            same_line_if_fits(another_label(kit).c_str(), true);
            if (big_button(another_label(kit).c_str())) choose_disc(0);
            draw_folder_choice(0);
            same_line_if_fits("Quit", true);
            if (big_button("Quit")) quit_ = true;
            draw_crash_report(g, 0);
            ImGui::EndDisabled();
            break;
    }
}

// A download of several games: every game, its state and its buttons.
void App::draw_list() {
    const ImGuiStyle& style = ImGui::GetStyle();
    const Kit& first = games_.front().kit;
    if (disc_waits_ && building_ >= 0) coloured(kGood, "The " + first.input_noun + " you chose is checked once the current build finishes.");
    else if (!list_notice_.empty()) coloured(list_notice_good_ ? kGood : kWarning, list_notice_);
    else quiet("Choose each game's " + first.input_noun + ", or drag one onto this window: the game it is gets set up.");
    if (!dialog_error_.empty()) {
        ImGui::BeginDisabled(busy_);
        draw_path_box(typed_game_ >= 0 ? games_[static_cast<std::size_t>(typed_game_)].kit : first);
        ImGui::EndDisabled();
    }
    if (first.library_scan) {
        ImGui::BeginDisabled(busy_ || building_ >= 0 || playing_ >= 0);
        if (ImGui::Button("Scan a folder for discs")) choose_scan_folder();
        ImGui::EndDisabled();
        if (!scan_notice_.empty()) coloured(scan_notice_good_ ? kQuiet : kWarning, scan_notice_);  // a path: wrapped below
    }
    ImGui::Spacing();
    const float line = ImGui::GetFrameHeightWithSpacing() + style.ItemSpacing.y * 2;
    const float room = ImGui::GetContentRegionAvail().y - style.WindowPadding.y - line * (update_ == UpdateState::Failed ? 2.5f : 1.0f);
    ImGui::BeginChild("games", ImVec2(-1, room > 120 ? room : 120), ImGuiChildFlags_None);
    for (std::size_t i = 0; i < games_.size(); ++i) {
        if (i) {
            ImGui::Spacing();
            ImGui::Separator();
            ImGui::Spacing();
        }
        draw_row(i);
    }
    // At the default size a list of games could end below the window (Toy Racer's "Choose your
    // disc" half hidden): once every game is checked, the window grows to show the whole list,
    // within the screen's room, one time only (a size the player chooses after that is kept).
    const float overflow = ImGui::GetCursorPosY() - ImGui::GetWindowHeight();
    ImGui::EndChild();
    const bool checked = std::none_of(games_.begin(), games_.end(), [](const Game& g) { return g.screen == Screen::Starting; });
    if (checked && !fitted_list_) {
        fitted_list_ = true;
        int w = 0, h = 0;
        SDL_Rect usable{};
        if (overflow > 0 && SDL_GetWindowSize(window_, &w, &h) && SDL_GetDisplayUsableBounds(SDL_GetDisplayForWindow(window_), &usable)) {
            const int wanted = h + static_cast<int>(overflow + style.ItemSpacing.y * 2 + 0.5f);
            const int most = usable.h - usable.h / 10;  // the title bar and some margin
            if (std::min(wanted, most) > h) SDL_SetWindowSize(window_, w, std::min(wanted, most));
        }
    }
}

void App::draw_row(std::size_t index) {
    const ImGuiStyle& style = ImGui::GetStyle();
    Game& g = games_[index];
    const Kit& kit = g.kit;
    ImGui::PushID(static_cast<int>(index));
    const bool focus = !busy_ && focus_game_ == static_cast<int>(index) && g.screen != Screen::Starting;
    if (focus) focus_game_ = -1;
    const bool queued = std::any_of(queue_.begin(), queue_.end(), [&](const auto& waiting) { return waiting.first == index; });
    const bool this_building = building_ == static_cast<int>(index);
    // Starting a task (a check, a removal): only when nothing runs.
    const bool idle = !busy_ && building_ < 0 && playing_ < 0;

    const char* state = "";
    switch (g.screen) {
        case Screen::Starting: state = "Checking..."; break;
        case Screen::NeedDisc: state = "Not set up"; break;
        case Screen::Waiting: state = "Waiting to build"; break;
        case Screen::Building: state = "Building"; break;
        case Screen::BuildFailed: state = "The build failed"; break;
        case Screen::Ready: state = "Ready"; break;
        case Screen::Playing: state = "Playing"; break;
        case Screen::GameFailed: state = "The game stopped"; break;
    }
    ImGui::PushFont(nullptr, style.FontSizeBase * 1.25f);
    ImGui::TextUnformatted(kit.title.c_str());
    ImGui::PopFont();
    ImGui::SameLine();
    ImGui::AlignTextToFramePadding();
    ImGui::TextColored(g.screen == Screen::Ready ? kGood : g.screen == Screen::BuildFailed || g.screen == Screen::GameFailed ? kWarning : kQuiet,
                       "%s", state);
    if (!g.notice.empty() && g.screen != Screen::Building) coloured(g.notice_good ? kGood : kWarning, g.notice);

    // Remove, made sure of first.
    const auto remove_button = [&] {
        same_line_if_fits("Remove");
        ImGui::BeginDisabled(!idle || this_building);
        if (ImGui::Button("Remove")) confirm_remove_ = static_cast<int>(index);
        ImGui::EndDisabled();
    };
    switch (g.screen) {
        case Screen::Starting: break;
        case Screen::NeedDisc:
            quiet("Built from your own " + kit.input_noun + ": " + kit.wanted() + ".");
            if (focus) ImGui::SetKeyboardFocusHere();
            if (ImGui::Button(choose_label(kit).c_str())) choose_disc(index);
            draw_folder_choice(index);
            // library_scan: what the scan found for it.
            if (g.found.size() == 1) {
                quiet("Found: " + show(g.found.front()));
                ImGui::BeginDisabled(!idle);
                if (ImGui::Button("Use the disc found")) offer_disc(g.found.front(), static_cast<int>(index));
                ImGui::EndDisabled();
            } else if (!g.found.empty()) {
                ImGui::BeginDisabled(!idle);
                for (std::size_t i = 0; i < g.found.size(); ++i)
                    if (scanned_copy_button(static_cast<int>(i), show(g.found[i]))) offer_disc(g.found[i], static_cast<int>(index));
                ImGui::EndDisabled();
            }
            break;
        case Screen::Waiting:
            ImGui::TextColored(kQuiet, "Its build starts when the one running is done.");
            break;
        case Screen::Building: {
            if (!g.notice.empty()) wrapped(g.notice);
            const auto [label, fraction] = build_progress(kit, build_);
            ImGui::ProgressBar(fraction, ImVec2(-1, 0), label.c_str());
            quiet(capitalised(kit.build_time) + ". Your game files never leave this computer. Closing this window stops the build.");
            break;
        }
        case Screen::BuildFailed:
            coloured(kWarning, g.failure);
            if (focus) ImGui::SetKeyboardFocusHere();
            ImGui::BeginDisabled(!g.disc || queued);
            if (ImGui::Button("Try again")) request_build(index, true);
            ImGui::EndDisabled();
            same_line_if_fits("Show build.log");
            if (ImGui::Button("Show build.log")) show_file(kit.build_log());
            same_line_if_fits(another_label(kit).c_str());
            if (ImGui::Button(another_label(kit).c_str())) choose_disc(index);
            draw_folder_choice(index);
            remove_button();
            break;
        case Screen::Ready: {
            if (g.disc) quiet(capitalised(kit.input_noun) + ": " + show(*g.disc));
            ImGui::BeginDisabled(!idle);
            if (focus) ImGui::SetKeyboardFocusHere();
            if (big_button("  Play  ")) play(index);
            ImGui::EndDisabled();
            same_line_if_fits(another_label(kit).c_str());
            if (ImGui::Button(another_label(kit).c_str())) choose_disc(index);
            draw_folder_choice(index);
            same_line_if_fits("Build again from scratch");
            if (ImGui::Button("Build again from scratch")) {
                g.notice.clear();
                request_build(index, false);
            }
            if (!g.shortcut && shortcut_label()) {
                same_line_if_fits(shortcut_label());
                if (ImGui::Button(shortcut_label())) {
                    const auto made = make_desktop_shortcut(kit);
                    g.shortcut = made.has_value();
                    g.shortcut_error = made ? std::string() : "The shortcut couldn't be made: " + made.error() + ".";
                }
            }
#if defined(__APPLE__)
            if (g.disc && kit.ios && IosInstall::available(kit)) {
                same_line_if_fits("Play on iPad");
                ImGui::BeginDisabled(!idle);
                if (ImGui::Button("Play on iPad")) {
                    ios_game_ = static_cast<int>(index);
                    ios_.open(kit, *g.disc);
                }
                ImGui::EndDisabled();
            }
#endif
            remove_button();
            if (!g.shortcut_error.empty()) coloured(kWarning, g.shortcut_error);
            break;
        }
        case Screen::Playing: break;
        case Screen::GameFailed:
            coloured(kWarning, g.failure);
            if (!g.diagnostics.text.empty()) {
                ImGui::TextColored(kQuiet, "End of %s", g.diagnostics.log_name.c_str());
                ImGui::BeginChild("errors", ImVec2(-1, ImGui::GetTextLineHeightWithSpacing() * 6), ImGuiChildFlags_Borders);
                ImGui::TextUnformatted(g.diagnostics.text.c_str());
                ImGui::EndChild();
            }
            ImGui::BeginDisabled(!idle);
            if (focus) ImGui::SetKeyboardFocusHere();
            if (ImGui::Button("Play again")) play(index);
            ImGui::EndDisabled();
            same_line_if_fits(another_label(kit).c_str());
            if (ImGui::Button(another_label(kit).c_str())) choose_disc(index);
            draw_folder_choice(index);
            remove_button();
            ImGui::BeginDisabled(!idle);
            draw_crash_report(g, index);
            ImGui::EndDisabled();
            break;
    }
    if (confirm_remove_ == static_cast<int>(index)) {
        wrapped("Remove " + kit.title + "'s build from this computer? Its saves and settings stay, and choosing its " + kit.input_noun +
                " again builds it again.");
        ImGui::BeginDisabled(!idle);
        if (ImGui::Button("Remove it")) remove(index);
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button("Keep it")) confirm_remove_ = -1;
    }
    ImGui::PopID();
}

}  // namespace

int main(int argc, char** argv) {
    if (argc > 1) {
        const std::string_view mode = argv[1];
        if (mode == "--recomplauncher-prepare" || mode == "--recomplauncher-play")
            return recomplauncher_main(mode == "--recomplauncher-prepare", argc, argv);
    }

    // `--game <name>`: a game's own shortcut, in a download of several.
    std::string wanted_game;
    for (int i = 1; i + 1 < argc; ++i)
        if (std::string_view(argv[i]) == "--game") wanted_game = argv[i + 1];
    SDL_SetHint(SDL_HINT_RENDER_DRIVER, "vulkan,software");  // Vulkan only for graphics; software where there's none
    if (!SDL_Init(SDL_INIT_VIDEO)) {
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "QilinRecomp", SDL_GetError(), nullptr);
        return 1;
    }
    const bool gamepad_enabled = SDL_InitSubSystem(SDL_INIT_GAMEPAD);
    const SDL_DisplayID primary = SDL_GetPrimaryDisplay();
    const float initial_scale = launcher_logical_scale(SDL_GetDisplayContentScale(primary), 1.0f, 1.0f);
    SDL_Rect primary_work_area{};
    SDL_GetDisplayUsableBounds(primary, &primary_work_area);
    const auto initial_size = launcher_extent(780, 500, initial_scale, {primary_work_area.w, primary_work_area.h});
#if defined(__APPLE__)
    // Retina: the window's size in points, drawn at its pixels (Dear ImGui
    // takes the framebuffer's scale from SDL and renders its fonts at it).
    const SDL_WindowFlags density = SDL_WINDOW_HIGH_PIXEL_DENSITY;
#else
    const SDL_WindowFlags density = 0;
#endif
    const auto display = create_launcher_window(initial_size.width, initial_size.height, density);
    if (!display) {
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "QilinRecomp", display.error().c_str(), nullptr);
        SDL_Quit();
        return 1;
    }
    const auto [window, renderer] = *display;
    SDL_SetRenderVSync(renderer, 1);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.LogFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    if (gamepad_enabled) io.ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad;
    ImGui::StyleColorsDark();
    ImGuiStyle& style = ImGui::GetStyle();
    style.WindowPadding = ImVec2(20, 18);
    style.FramePadding = ImVec2(10, 6);
    style.ItemSpacing = ImVec2(10, 10);
    style.FrameRounding = 4;
    // The system's own interface font reads better than the built-in pixel
    // font: Segoe UI (Windows), the system font (macOS), DejaVu or Noto Sans
    // (Linux, where most desktops have one of them).
    std::vector<std::string> fonts;
#if defined(_WIN32)
    // The Windows folder as Windows itself says it: SDL_getenv minds the case, and a launcher started
    // from Git Bash or MSYS has SYSTEMROOT and WINDIR only, so Segoe UI went unfound and the pixel font
    // (larger, clipped) was used. The environment (looked up without case) and C:/Windows after it.
    std::vector<fs::path> windows_fonts;
    if (const fs::path folder = system_fonts_folder(); !folder.empty()) windows_fonts.push_back(folder);
    for (const char* name : {"SystemRoot", "windir"})
        if (const std::string windows = environment(name); !windows.empty()) windows_fonts.push_back(from_utf8(windows) / "Fonts");
    windows_fonts.emplace_back("C:/Windows/Fonts");
    fonts = windows_font_candidates(windows_fonts, {"segoeui.ttf"});
#elif defined(__APPLE__)
    fonts = {"/System/Library/Fonts/SFNS.ttf", "/System/Library/Fonts/Helvetica.ttc", "/Library/Fonts/Arial Unicode.ttf"};
#else
    fonts = {"/usr/share/fonts/truetype/noto/NotoSans-Regular.ttf", "/usr/share/fonts/noto/NotoSans-Regular.ttf",
             "/usr/share/fonts/google-noto/NotoSans-Regular.ttf", "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
             "/usr/share/fonts/TTF/DejaVuSans.ttf", "/usr/share/fonts/dejavu/DejaVuSans.ttf", "/usr/share/fonts/dejavu-sans-fonts/DejaVuSans.ttf"};
#endif
    if (!first_launcher_font(*io.Fonts, fonts)) {
        io.Fonts->AddFontDefault();
        style.FontScaleMain = 1.4f;
    }
#if defined(_WIN32)
    merge_windows_font_fallbacks(*io.Fonts, windows_fonts);
#endif
    style.FontSizeBase = kLauncherFontSize;
    const ImGuiStyle unscaled = style;
    float current_scale = 0.0f;
    const auto update_scale = [&] {
        const float fallback = current_scale ? current_scale : initial_scale;
        const float next = launcher_logical_scale(SDL_GetWindowDisplayScale(window), SDL_GetWindowPixelDensity(window), fallback);
        if (next != current_scale) {
            apply_launcher_scale(style, unscaled, next);
            current_scale = next;
        }
        // Displays with the same scale can still have different work areas.
        SDL_Rect work_area{};
        SDL_GetDisplayUsableBounds(SDL_GetDisplayForWindow(window), &work_area);
        const auto minimum = launcher_extent(560, 400, next, {work_area.w, work_area.h});
        int width = 0, height = 0;
        SDL_GetWindowMinimumSize(window, &width, &height);
        if (minimum.width != width || minimum.height != height)
            SDL_SetWindowMinimumSize(window, minimum.width, minimum.height);
    };
    update_scale();
    ImGui_ImplSDL3_InitForSDLRenderer(window, renderer);
    // Steam Input can supply a virtual controller alongside a physical one.
    if (gamepad_enabled) ImGui_ImplSDL3_SetGamepadMode(ImGui_ImplSDL3_GamepadMode_AutoAll);
    ImGui_ImplSDLRenderer3_Init(renderer);

    App app(window, wanted_game);
    app.start();
    const SDL_WindowID window_id = SDL_GetWindowID(window);
    std::vector<fs::path> dropped_files;
    bool running = true;
    while (running) {
        SDL_Event event;
        // ImGui polls controller state, so sample short taps and held directions
        // at display speed while the launcher is visible.
        const bool poll_gamepad = !app.playing() && gamepad_enabled && SDL_HasGamepad();
        const int wait_ms = poll_gamepad ? 16 : (app.busy() ? 100 : 500);
        if (SDL_WaitEventTimeout(&event, wait_ms)) {
            do {
                ImGui_ImplSDL3_ProcessEvent(&event);
                if (event.type == SDL_EVENT_QUIT ||
                    (event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED && event.window.windowID == window_id))
                    running = false;
                if ((event.type == SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED || event.type == SDL_EVENT_WINDOW_DISPLAY_CHANGED ||
                     event.type == SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED) && event.window.windowID == window_id)
                    update_scale();
                if (event.type == SDL_EVENT_DISPLAY_USABLE_BOUNDS_CHANGED &&
                    event.display.displayID == SDL_GetDisplayForWindow(window))
                    update_scale();
                if ((event.type == SDL_EVENT_DROP_BEGIN || event.type == SDL_EVENT_DROP_FILE ||
                     event.type == SDL_EVENT_DROP_COMPLETE) && event.drop.windowID == window_id) {
                    if (event.type == SDL_EVENT_DROP_BEGIN) dropped_files.clear();
                    else if (event.type == SDL_EVENT_DROP_FILE && event.drop.data)
                        dropped_files.push_back(path_from_utf8(event.drop.data));
                    else if (event.type == SDL_EVENT_DROP_COMPLETE) app.offer_drop(std::exchange(dropped_files, {}));
                }
            } while (SDL_PollEvent(&event));
        }
        app.frame();
        if (app.want_quit()) running = false;
        if (!running || app.playing()) continue;
        ImGui_ImplSDLRenderer3_NewFrame();
        ImGui_ImplSDL3_NewFrame();
        io.ConfigNavCursorVisibleAlways = (io.BackendFlags & ImGuiBackendFlags_HasGamepad) != 0;
        ImGui::NewFrame();
        app.draw();
        ImGui::Render();
        SDL_SetRenderDrawColor(renderer, 24, 26, 30, 255);
        SDL_RenderClear(renderer);
        ImGui_ImplSDLRenderer3_RenderDrawData(ImGui::GetDrawData(), renderer);
        SDL_RenderPresent(renderer);
    }
    app.stop();
    ImGui_ImplSDLRenderer3_Shutdown();
    ImGui_ImplSDL3_Shutdown();
    ImGui::DestroyContext();
    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(window);
    SDL_Quit();
    return 0;
}
