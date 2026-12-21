#pragma once

#include <SDL3/SDL_dialog.h>
#include <SDL3/SDL_error.h>

#include <algorithm>
#include <array>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace qilin::launcher {

// SDL callbacks can outlive the launcher window and can run on another thread.
// The dialog owns its arguments and result until both the caller and SDL are done.
class FileDialog {
public:
    struct Result {
        std::string path;  // empty on cancellation or error
        std::optional<std::string> error;
    };

    FileDialog(int target_game, bool scan_folder, std::string start_location)
        : game(target_game), scan(scan_folder), location(std::move(start_location)) {}

    const int game;
    const bool scan;
    const std::string location;

    void filters(std::string name, const std::vector<std::string>& extensions, bool offer_all) {
        filter_name_ = std::move(name);
        filter_pattern_.clear();
        for (const auto& extension : extensions) {
            const auto allowed = [](char c) {
                return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                       c == '-' || c == '_' || c == '.';
            };
            if (extension.empty() || !std::ranges::all_of(extension, allowed)) {
                // These names can still be selected, but SDL's filter syntax cannot list them.
                offer_all = true;
                continue;
            }
            if (!filter_pattern_.empty()) filter_pattern_ += ';';
            filter_pattern_ += extension;
        }
        filters_[0] = {filter_name_.c_str(), filter_pattern_.c_str()};
        filters_[1] = {"All files", "*"};
        count_ = filter_pattern_.empty() ? 0 : offer_all ? 2 : 1;
    }

    static void show(const std::shared_ptr<FileDialog>& request, SDL_Window* window, bool folder) {
        auto* context = new std::shared_ptr<FileDialog>(request);  // released by finished()
        const char* start = request->location.empty() ? nullptr : request->location.c_str();
        if (folder) SDL_ShowOpenFolderDialog(finished, context, window, start, false);
        else SDL_ShowOpenFileDialog(finished, context, window, request->count_ ? request->filters_.data() : nullptr,
                                    request->count_, start, false);
    }

    std::optional<Result> take() {
        const std::lock_guard lock(mutex_);
        return std::exchange(result_, std::nullopt);
    }

private:
    static void SDLCALL finished(void* userdata, const char* const* paths, int) {
        const std::unique_ptr<std::shared_ptr<FileDialog>> context(static_cast<std::shared_ptr<FileDialog>*>(userdata));
        auto& dialog = **context;
        Result result;
        if (!paths) {
            const char* error = SDL_GetError();
            result.error = error && *error ? error : "the system dialog failed";
        } else if (paths[0]) {
            result.path = paths[0];
        }
        const std::lock_guard lock(dialog.mutex_);
        dialog.result_ = std::move(result);
    }

    std::string filter_name_, filter_pattern_;
    std::array<SDL_DialogFileFilter, 2> filters_{};
    int count_ = 0;
    std::mutex mutex_;
    std::optional<Result> result_;
};

}  // namespace qilin::launcher
