// A start that never showed a picture, remembered for the next one (Android). A graphics driver that fails with one of the
// optional extensions, with the saved pipelines or with the hundreds made ahead takes the whole app with it, before anything
// can be said, and did so at every start. So each start is counted in a file until its first picture, and the one after a
// start that had none goes without all of those (host::Gpu::set_plain). Helped by that twice, the same version of the game
// stays with it. main.cpp keeps the file; what is decided is here, without it, for its test (weak_device_test.cpp).
#pragma once

#include <charconv>
#include <string>
#include <string_view>

namespace mkdd {

class StartCare {
public:
    // `kept`: the file's text, "" for none. `version`: this build's; what was learnt with another no longer counts.
    StartCare(std::string_view kept, std::string_view version) : version_(version) {
        const size_t line = kept.find('\n');
        if (line == std::string_view::npos || kept.substr(0, line) != version) return;
        const char *at = kept.data() + line + 1, *const end = kept.data() + kept.size();
        unsigned failed = 0, helped = 0;
        const auto first = std::from_chars(at, end, failed);
        if (first.ec != std::errc{} || first.ptr == end || *first.ptr != ' ') return;
        if (std::from_chars(first.ptr + 1, end, helped).ec != std::errc{}) return;
        failed_ = failed, helped_ = helped;
    }
    unsigned failed() const { return failed_; }  // starts in a row without a picture
    // Whether this start goes without what can be left out. (Each third one after failures has it all again: what is left
    // out may be what this phone can't do without.)
    bool careful() const { return failed_ ? failed_ % 3 != 0 : helped_ >= 2; }
    // The file's text while this start has shown nothing, and once it has.
    std::string begun() const { return text(failed_ + 1, helped_); }
    std::string shown() const { return text(0, helped_ + (failed_ && careful() ? 1 : 0)); }
    // The player left before the first picture: nothing learnt.
    std::string left() const { return text(failed_, helped_); }

private:
    std::string text(unsigned failed, unsigned helped) const {
        return version_ + "\n" + std::to_string(failed < 1000 ? failed : 1000) + " " + std::to_string(helped < 1000 ? helped : 1000) + "\n";
    }
    std::string version_;
    unsigned failed_ = 0, helped_ = 0;
};

}  // namespace mkdd
