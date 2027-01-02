// What the menu says over the running game: something to know, for a while, and why the game stands still, for as long
// as it does. Apart, so that a pause and its end take no other word away (a save that couldn't be written).
#pragma once

#include <cstdint>
#include <deque>
#include <string>
#include <utility>

namespace mkdd {

class Banner {
public:
    void say(std::string text, uint64_t now_ms, uint64_t ms) { note_ = std::move(text), until_ = now_ms + ms; }
    void enqueue(std::string text) {
        if (text.empty()) return;
        if (waiting_.size() == 16) waiting_.pop_front();
        waiting_.push_back(std::move(text));
    }
    bool show_next(uint64_t now_ms, uint64_t duration_ms) {
        if (*note(now_ms) || waiting_.empty()) return false;
        say(std::move(waiting_.front()), now_ms, duration_ms);
        waiting_.pop_front();
        return true;
    }
    // Until the next: "" for a game that goes on.
    void pause(std::string why) { pause_ = std::move(why); }
    // "" for none, now.
    const char* note(uint64_t now_ms) const { return now_ms < until_ ? note_.c_str() : ""; }
    const char* paused() const { return pause_.c_str(); }
    bool any(uint64_t now_ms) const { return *note(now_ms) || *paused(); }

private:
    std::string note_, pause_;
    std::deque<std::string> waiting_;
    uint64_t until_ = 0;
};

}  // namespace mkdd
