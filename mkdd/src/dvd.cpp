// The DVD library's replacements (dolphin/dvd): the disc's file system and its
// data from the disc the port was started with (an image or an extracted
// folder, qilin/disc: every read is by disc offset), and the drive's
// one-at-a-time command queue with a drive's timing.
//
// Guest structures, from this SDK's code (DVDReadAbsAsyncPrio, 800AD9FC;
// DVDFastOpen, 800AB860; DVDReadPrio, 800ABCD4): a DVDCommandBlock is 0x30
// bytes, with the command at +0x08, the state at +0x0C (0 done, 1 busy,
// 2 waiting, 10 cancelled, -1 fatal error), the disc offset at +0x10, the
// length at +0x14, the buffer at +0x18, the bytes transferred at +0x20 and the
// callback at +0x28; a DVDFileInfo is a command block, then the file's start
// on the disc in bytes at +0x30, its length at +0x34 and the callback for
// asynchronous reads at +0x38.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <new>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "boot.hpp"
#include "later.hpp"
#include "build.hpp"
#include "qilin/disc/disc.hpp"
#include "qilin/path.hpp"
#include "qilin/rt/fine_condition.hpp"
#include "qilin/rt/flight.hpp"
#include "qilin/rt/options.hpp"
#include "qilin/rt/report.hpp"
#include "qilin/rt/thread.hpp"
#include "os.hpp"
#include "priority.hpp"
#include "threads.hpp"

namespace mkdd {
namespace rt = qilin::rt;
using rt::Cpu;

namespace {

// The file table, as the disc library decodes it: an entry's index is the
// SDK's entry number. No call in this game changes the current directory, so
// paths start at the root.
const std::vector<qilin::disc::Entry>& fst() { return game_disc().entries(); }
constexpr uint32_t kCurrentDir = 0;

bool same_name(const std::string& a, std::string_view b) {
    const auto ascii_lower = [](unsigned char byte) { return byte >= 'A' && byte <= 'Z' ? byte + ('a' - 'A') : byte; };
    return a.size() == b.size() &&
           std::equal(a.begin(), a.end(), b.begin(), [&](unsigned char x, unsigned char y) { return ascii_lower(x) == ascii_lower(y); });
}

// The SDK's lookup: from the current directory, or the root after a leading
// '/'; "." and ".." step in place and up; names compare without case. (Long
// names are allowed: OSInit sets the flag for it, 800E5C8C.)
int32_t path_to_entry(std::string_view path) {
    const auto& entries = fst();
    uint32_t dir = kCurrentDir;
    if (!path.empty() && path[0] == '/') {
        dir = 0;
        path.remove_prefix(1);
    }
    while (!path.empty()) {
        const size_t slash = path.find('/');
        const std::string_view part = path.substr(0, slash);
        path = slash == std::string_view::npos ? std::string_view{} : path.substr(slash + 1);
        if (part.empty() || part == ".") continue;
        if (part == "..") {
            dir = entries[dir].parent;
            continue;
        }
        bool found = false;
        for (uint32_t i = dir + 1; i < entries[dir].end;) {
            if (same_name(entries[i].name, part)) {
                if (!entries[i].directory && !path.empty()) return -1;  // a file used as a directory
                dir = i;
                found = true;
                break;
            }
            i = entries[i].directory ? entries[i].end : i + 1;
        }
        if (!found) return -1;
    }
    return static_cast<int32_t>(dir);
}

// ---- the player's own files in place of the disc's (boot.hpp's use_own_files): each has a place past the disc's end,
// which a file opened gets as its start, and the drive reads there from the file.
struct OwnFile {
    std::filesystem::path file;
    uint64_t at = 0;
    uint32_t size = 0;
};
constexpr uint64_t kOwnFilesFrom = 0x60000000u;  // (a disc ends at 57058000)
std::map<uint32_t, OwnFile> g_own_files;         // by entry; whole before the game starts, then only read

const OwnFile* own_file_at(uint64_t offset) {
    if (offset < kOwnFilesFrom) return nullptr;
    for (const auto& [entry, own] : g_own_files)
        if (offset >= own.at && offset < own.at + (uint64_t{own.size} + 63) / 32 * 32) return &own;
    return nullptr;
}
// What a read gets: past the file's end, to the drive's next 32 bytes, zeros.
bool read_own(const OwnFile& own, uint64_t offset, std::span<uint8_t> to, std::string& why) {
    std::fill(to.begin(), to.end(), uint8_t{0});
    const uint64_t from = offset - own.at;
    const size_t n = from >= own.size ? 0 : size_t(std::min<uint64_t>(to.size(), own.size - from));
    if (n == 0) return true;
    std::ifstream in(own.file, std::ios::binary);
    if (in && in.seekg(static_cast<std::streamoff>(from)) && in.read(reinterpret_cast<char*>(to.data()), static_cast<std::streamsize>(n))) return true;
    why = qilin::utf8_path(own.file) + " can't be read";
    return false;
}

// ---- the drive: one command at a time// ---- the drive: one command at a time, the rest waiting by priority, each
// finishing as an interrupt after the time a drive takes. The game's own
// bookkeeping counts on reads taking time (a completion callback that runs
// before the call that started the read has returned finds it half done).
constexpr uint32_t kCommand = 0x08, kState = 0x0C, kOffset = 0x10, kLength = 0x14, kAddr = 0x18, kTransferred = 0x20,
                   kCallback = 0x28;
constexpr uint32_t kFileStart = 0x30, kFileLength = 0x34, kFileCallback = 0x38;
enum : uint32_t { kEnd = 0, kBusy = 1, kWaiting = 2, kNoDisk = 4, kCoverOpen = 5, kWrongDisk = 6, kCancelled = 10, kFatal = 0xFFFFFFFFu };
constexpr uint32_t kSyncQueue = 0x00000200u;  // threads in DVDReadPrio (a key of our own)

// The host's side of a read: the disc's bytes, read by the reader thread while the drive's time
// passes, into a buffer of their own; they reach guest memory when the read completes, as before.
// The read was made in the drive's interrupt, on the game's thread: every guest thread stood still
// for the host's time (a disc image on a hard disk, not yet in the system's cache: 13 s of 50 in an
// attract-loop run, one read 400 ms), and the movie, the sound and the frames with it.
struct Fetch {
    uint64_t offset = 0;
    uint32_t length = 0;
    std::unique_ptr<uint8_t[]> data;  // (not zeroed first: a course's files are megabytes)
    std::string error;  // empty: read
    bool reopen = false;   // the image is opened again first: its drive may have come back
    bool another = false;  // and holds another game's disc now
    uint64_t host_ns = 0;
    std::atomic<bool> dropped{false};  // cancelled meanwhile: not read, if not started
    std::mutex lock;
    rt::FineCondition ready;  // (the game's thread waits a millisecond on it: std's could take a tick of the system's clock, 16)
    bool done = false;  // under lock
};
void read_into(Fetch& f) {
    const auto began = std::chrono::steady_clock::now();
    // (Memory refused, here or in a compressed image's reader, ended the program from the reader's thread:
    // a failed read is tried again on the drive's clock, and the system often has some again by then.)
    try {
        if (f.reopen) {
            if (!reopen_game_disc(&f.error, &f.another)) {
                if (f.error.empty()) f.error = "it can't be opened again";
                return;
            }
            rt::log("DVD: the disc image was opened again");
            f.error.clear();
        }
        f.data = std::make_unique_for_overwrite<uint8_t[]>(f.length);
        if (const OwnFile* own = own_file_at(f.offset)) (void)read_own(*own, f.offset, std::span(f.data.get(), f.length), f.error);
        else if (auto read = game_disc().read(f.offset, std::span(f.data.get(), f.length)); !read) f.error = read.error();
    } catch (const std::bad_alloc&) {
        f.error = "the system has no memory for it";
    }
    f.host_ns = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - began).count());
}
// One reader thread, one fetch at a time, in the order the drive starts them. MKDD_DVD_READER=0:
// read on the game's thread when the drive starts the command (for comparing).
std::atomic<bool> g_no_reader{false};  // the system had no thread for it: reads where they're asked for
bool reader_on() {
    static const bool on = [] { const char* e = std::getenv("MKDD_DVD_READER"); return !(e && *e == '0'); }();
    return on && !g_no_reader.load(std::memory_order_relaxed);
}
struct Reader {
    std::mutex lock;
    std::condition_variable wake;
    std::deque<std::shared_ptr<Fetch>> queue;  // under lock
};
// Never destroyed: the thread is detached and may be waiting at exit.
Reader& reader() {
    static Reader& r = []() -> Reader& {
        Reader& made = *new Reader;
        try { rt::start_thread([&made] {
            run_on_any_core();
            rt::set_thread_role("the disc reader");
            static constexpr rt::flight::Stage kReading{"reading the disc image", rt::flight::Kind::background}, kNone{"nothing to read", rt::flight::Kind::idle};
            for (;;) {
                std::shared_ptr<Fetch> f;
                rt::flight::begin(kNone);
                {
                    std::unique_lock l(made.lock);
                    made.wake.wait(l, [&] { return !made.queue.empty(); });
                    f = std::move(made.queue.front());
                    made.queue.pop_front();
                }
                rt::flight::begin(kReading);
                if (!f->dropped.load(std::memory_order_relaxed)) read_into(*f);
                {
                    std::lock_guard l(f->lock);
                    f->done = true;
                }
                f->ready.notify_all();
                wake_idle();  // (a guest thread idling until the completion's time looks again)
            }
        }).detach();
        } catch (const std::system_error&) {
            g_no_reader = true;
        }
        return made;
    }();
    return r;
}
// `ahead`: for a command still waiting its turn, after what is wanted sooner.
std::shared_ptr<Fetch> fetch(uint64_t offset, uint32_t length, bool ahead = false, bool reopen = false) {
    auto f = std::make_shared<Fetch>();
    f->offset = offset, f->length = length, f->reopen = reopen;
    if (reader_on()) reader();  // (started now, if it can be)
    if (!reader_on()) {
        read_into(*f);
        f->done = true;
        return f;
    }
    Reader& r = reader();
    {
        std::lock_guard l(r.lock);
        if (ahead) r.queue.push_back(f);
        else r.queue.push_front(f);
    }
    r.wake.notify_one();
    return f;
}
void drop(std::shared_ptr<Fetch>& f) {
    if (f) f->dropped.store(true, std::memory_order_relaxed);  // its bytes never reach the guest
    f.reset();
}

struct Command {
    uint32_t block;
    uint32_t callback;  // guest (result, block), or 0
    int32_t priority;
    std::shared_ptr<Fetch> ahead = {};  // its bytes, being read while it waits (queue_read)
};
std::deque<Command> g_waiting;
Command g_executing{};
std::shared_ptr<Fetch> g_fetch;  // the executing command's bytes
uint64_t g_started_at = 0;      // when the drive began the running read (time base)
uint64_t g_due_at = 0;          // the drive's own time for the running read, before any wait for the host
uint64_t g_read_waited_ns = 0;  // what the game's thread has waited for the running read's bytes
bool g_read_looked = false;     // its completion has found them not there yet: looked at again without waiting
bool g_busy = false, g_completion_posted = false;
// While the finished command's callback runs, the SDK's executing block is its dummy (a read's end:
// cbForStateBusy, 800AD6C8, its callback at 800AD6EC): a read queued from it waits (issueCommand
// starts one only with the drive idle), and the best one waiting starts after it (stateReady,
// 800ACE74, at 800AD6F0).
bool g_finishing = false;
uint64_t g_serial = 0;   // of the command running: a completion posted for one cancelled since finds another
uint64_t g_done_at = 0;  // time base
uint64_t g_head = 0;     // where the last read ended on the disc
// A read the host couldn't do (the image's drive unplugged, a network share gone): tried again
// on the drive's own clock, the game running on meanwhile; after a few tries the drive says
// there's no disc (DVD_STATE_NO_DISK), and the game shows its own message until it reads again.
unsigned g_failures = 0;
bool g_no_disk = false;
constexpr unsigned kTriesBeforeNoDisk = 6;  // 0.1 s, doubling to 1 s: about 3 s
// The drive's cover (os.hpp's g_disc_cover_open, the settings menu's): while it's open the drive
// stops, the command it was running reports DVD_STATE_COVER_OPEN, and so does the drive, which
// the game looks at every frame (System::run, 801D0B5C: its ErrorViewApp, "the Disc Cover is
// open"). Closed, the drive reads the disc again: the image is opened afresh (it may have been
// changed meanwhile); another game's disc there is DVD_STATE_WRONG_DISK, the game's "this isn't
// the Mario Kart disc", until the right one is back. The command then goes on after the drive has
// spun up.
bool g_cover_seen_open = false;  // the guest's side of the flag, as last looked at
bool g_wrong_disk = false;
uint64_t g_wrong_check_at = 0;  // when the image is looked at again for the right disc
constexpr double kSpinUpSeconds = 0.8;
// The image being opened again after the cover closed, or while the wrong disc is in: on the reader's
// thread, as its reads are (an image on a drive asleep or a slow network took the game's thread, its
// picture and its sound with it), inside the time the drive takes to spin up.
std::shared_ptr<Fetch> g_look;
uint64_t g_look_from = 0;  // the cover closed then: the spin-up counts from there
uint64_t g_look_at = 0;    // when to see whether it is done
bool drive_stopped() { return g_cover_seen_open || g_wrong_disk || g_look; }
uint32_t stopped_state() { return g_cover_seen_open ? kCoverOpen : g_wrong_disk ? kWrongDisk : kBusy; }
// MKDD_DVD_HOST_WAIT=1: the host's reads are waited for however long (tests whose clock is their own).
bool host_wait() {
    static const bool on = [] { const char* e = std::getenv("MKDD_DVD_HOST_WAIT"); return e && *e == '1'; }();
    return on;
}

// How long a read takes. The drive turns at a constant rate, so data passes
// faster towards the outer edge: 2 MiB/s at the start of the disc to 3.125
// MiB/s at the end of a full one (Dolphin's figures for the GameCube's drive),
// taken here as linear in the offset. Moving the head costs a seek: 20 ms and
// up to 100 ms more with the distance. MKDD_DVD_SPEED=<n> divides both (for
// tests; 0: no time at all).
double drive_speed() {
    static const double asked = [] {
        const auto value = rt::env_finite_real("MKDD_DVD_SPEED");
        return value && *value >= 0.0 ? *value : -1.0;
    }();
    return asked >= 0.0 ? asked : std::max(0.0, double(g_disc_speed.load(std::memory_order_relaxed)));
}
uint64_t read_deadline(uint64_t now, uint64_t offset, uint32_t length) {
    const double speed = drive_speed();
    if (speed == 0.0) return now;
    constexpr double kFullDisc = double(qilin::disc::kDiscSize), kMiB = 1048576.0;
    const double rate = (2.0 + 1.125 * std::min(1.0, double(offset) / kFullDisc)) * kMiB;
    const double distance = offset > g_head ? double(offset - g_head) : double(g_head - offset);
    const double seek = distance < 32768.0 ? 0.0 : 0.020 + 0.100 * std::min(1.0, distance / kFullDisc);
    const double normal_ticks = (seek + double(length) / rate) * double(kTimerHz);
    const double adjusted_ticks = normal_ticks / speed;
    const uint64_t available = UINT64_MAX - now;  // UINT64_MAX means no pending timer.
    if (adjusted_ticks < 0x1p64) {
        const auto ticks = static_cast<uint64_t>(adjusted_ticks);
        if (ticks < available) return now + ticks;
    }
    const auto fallback = static_cast<uint64_t>(normal_ticks);
    return fallback < available ? now + fallback : UINT64_MAX - 1;
}

void start_next() {
    if (g_busy || g_finishing || g_waiting.empty()) return;
    g_executing = g_waiting.front();
    g_waiting.pop_front();
    g_busy = true;
    g_completion_posted = false;
    ++g_serial;
    const uint32_t b = g_executing.block;
    rt::poke32(b + kState, drive_stopped() ? stopped_state() : kBusy);
    // Read while it waited, unless its block says otherwise by now.
    g_fetch = std::move(g_executing.ahead);
    if (g_fetch && (g_fetch->offset != rt::peek32(b + kOffset) || g_fetch->length != rt::peek32(b + kLength))) drop(g_fetch);
    if (!g_fetch) g_fetch = fetch(rt::peek32(b + kOffset), rt::peek32(b + kLength));
    g_read_waited_ns = 0, g_read_looked = false;
    g_started_at = time_base();
    g_done_at = g_due_at = read_deadline(g_started_at, rt::peek32(b + kOffset), rt::peek32(b + kLength));
    note_deadline(g_done_at);  // the poll clock
    wake_idle();
}

// `drive`: the command the drive was running, whose end starts the next one after the callback,
// as the SDK's stateReady comes after it.
void finish(Cpu& c, const Command& cmd, uint32_t state, int32_t result, bool drive) {
    rt::poke32(cmd.block + kState, state);
    if (cmd.callback) {
        // The SDK calls it from the drive's interrupt, interrupts off. A cancel
        // comes here from the caller's own thread: off for the callback there
        // too, so nothing is delivered (and no thread switched to) inside it.
        const bool enabled = interrupts_enabled();
        const bool was_finishing = g_finishing;
        set_interrupts_enabled(false);
        g_finishing = was_finishing || drive;
        guest_callback(c, cmd.callback, static_cast<uint32_t>(result), cmd.block);
        g_finishing = was_finishing;
        set_interrupts_enabled(enabled);
    }
    if (drive) start_next();
    wake_all(c, kSyncQueue);
}

// The host's reads and what the game's thread waited of them. MKDD_DVD_TRACE=1: each read said,
// with the totals.
struct HostReads {
    uint64_t reads = 0, bytes = 0, host_ns = 0, worst_ns = 0, waited_ns = 0, worst_wait_ns = 0, late = 0, late_ticks = 0;
} g_host_reads;
void note_host_read(const Fetch& f, uint64_t waited_ns, uint64_t late_ticks) {
    static const bool trace = [] { const char* e = std::getenv("MKDD_DVD_TRACE"); return e && *e && *e != '0'; }();
    HostReads& h = g_host_reads;
    ++h.reads, h.bytes += f.length, h.host_ns += f.host_ns, h.worst_ns = std::max(h.worst_ns, f.host_ns);
    h.waited_ns += waited_ns, h.worst_wait_ns = std::max(h.worst_wait_ns, waited_ns);
    h.late += late_ticks != 0, h.late_ticks += late_ticks;
    if (trace)
        rt::log("DVD: host read of %u bytes at %08llX: %.3f ms, the game waited %.3f ms, %.3f ms after the drive's time; %llu reads, %.1f MB, "
                "%.1f ms reading (worst %.2f), %.1f ms waited (worst %.2f), %llu late by %.1f ms in all",
                f.length, static_cast<unsigned long long>(f.offset), double(f.host_ns) / 1e6, double(waited_ns) / 1e6,
                double(late_ticks) * 1e3 / double(kTimerHz), static_cast<unsigned long long>(h.reads), double(h.bytes) / 1048576.0,
                double(h.host_ns) / 1e6, double(h.worst_ns) / 1e6, double(h.waited_ns) / 1e6, double(h.worst_wait_ns) / 1e6,
                static_cast<unsigned long long>(h.late), double(h.late_ticks) * 1e3 / double(kTimerHz));
}

void complete(Cpu& c, uint64_t serial) {  // as an interrupt
    if (!g_busy || serial != g_serial) return;  // cancelled since
    g_completion_posted = false;
    if (drive_stopped()) return;  // the cover opened since it was posted: it goes on once the drive reads again
    const Command cmd = g_executing;
    const uint32_t b = cmd.block, offset = rt::peek32(b + kOffset), length = rt::peek32(b + kLength), given = rt::peek32(b + kAddr);
    // The drive's DMA takes a physical address: a buffer given cached (0x80...), uncached (0xC0...)
    // or physical is the same memory.
    const uint32_t physical = given & 0x1FFFFFFFu, addr = 0x80000000u | physical;
    if (uint64_t{physical} + length > 0x01800000u) rt::fatal(&c, "DVD read of %u bytes to %08X, outside memory", length, given);
    // The bytes, which the reader thread has had the drive's time to read. A host slower than the
    // drive (a disc image on a hard disk, not yet in the system's cache) makes the drive's end
    // later, as a slow drive's: the game's threads run on meanwhile, rather than all standing still
    // for the read. Waited for a millisecond at most, the first time; then looked at every half
    // millisecond (and when the reader is done) without waiting.
    // (A retry, at its time. Every third opens the image again first, for a drive that came back, on the
    // reader's thread too: a network folder that is gone takes the system many seconds to say so, and the
    // game, its error screen and its sound with it, stood still for them each time.)
    if (!g_fetch) g_fetch = fetch(offset, length, false, g_failures > 0 && g_failures % 3 == 0);
    {
        static constexpr rt::flight::Stage kBytes{"the disc reader, for the bytes of a read whose time is up", rt::flight::Kind::wait};
        const rt::flight::Scope held(kBytes);
        const auto began = std::chrono::steady_clock::now();
        std::unique_lock l(g_fetch->lock);
        if (host_wait()) g_fetch->ready.wait(l, [&] { return g_fetch->done; });
        const bool done = g_fetch->ready.wait_for(l, std::chrono::milliseconds(g_read_looked ? 0 : 1), [&] { return g_fetch->done; });
        g_read_waited_ns += static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - began).count());
        if (!done) {
            g_read_looked = true;
            g_done_at = time_base() + kTimerHz / 2000;
            note_deadline(g_done_at);
            return;
        }
    }
    const std::shared_ptr<Fetch> f = std::move(g_fetch);
    if (f->offset != offset || f->length != length)
        rt::fatal(&c, "DVD read: its block (%08X) changed in flight, from %u bytes at %08llX to %u at %08X", b, f->length,
                  static_cast<unsigned long long>(f->offset), length, offset);
    {
        const uint64_t now = time_base();
        const uint64_t late = now > g_due_at ? now - g_due_at : 0;
        note_host_read(*f, reader_on() ? g_read_waited_ns : f->host_ns, late);
        g_drive_ticks.fetch_add(g_due_at - std::min(g_due_at, g_started_at), std::memory_order_relaxed);
        g_drive_late_ticks.fetch_add(late, std::memory_order_relaxed);
        g_read_waited_ns = 0, g_read_looked = false;
    }
    qilin::disc::Result<void> read;
    if (!f->error.empty()) read = std::unexpected(f->error);
    else if (length) std::memcpy(rt::guest_ptr(addr), f->data.get(), length);  // (a read of nothing has no bytes: no null source)
    // A read that fails is tried again: a disc image on a network or USB drive can stop answering
    // for a moment (a drive spinning up, a network hiccup), or go away and come back. Each try is a
    // timer of the drive's, so the game (its sound, the error screen) carries on meanwhile.
    if (!read && f->another) {
        // Another game's image in its place: the wrong disc, as the drive would say, rather
        // than a missing one, until the right one is back.
        g_wrong_disk = true;
        g_wrong_check_at = time_base() + 2 * kTimerHz;
        note_deadline(g_wrong_check_at);
        g_failures = 0;
        g_no_disk = false;
        rt::poke32(b + kState, kWrongDisk);
        rt::log("DVD: the disc image is now another disc (%s): the game is told it's the wrong disc", f->error.c_str());
        return;
    }
    if (!read) {
        ++g_failures;
        if (g_failures <= kTriesBeforeNoDisk || g_failures % 30 == 0)
            rt::log("DVD read of %u bytes at %08X failed (%s): trying again", length, offset, read.error().c_str());
        if (g_failures == kTriesBeforeNoDisk && !g_no_disk) {
            g_no_disk = true;
            rt::poke32(b + kState, kNoDisk);
            rt::log("DVD: the disc image can't be read (it was removed, or the drive it is on stopped answering): the game "
                    "is told the disc is missing, and carries on once it can be read again");
        }
        const double seconds = std::min(1.0, 0.1 * double(1u << std::min(g_failures - 1, 4u)));
        g_done_at = g_due_at = time_base() + static_cast<uint64_t>(seconds * double(kTimerHz));
        note_deadline(g_done_at);  // (read again then: g_fetch is empty)
        return;
    }
    // Said too when a retry got the bytes: the log then shows a passing hiccup (the drive the image
    // is on), not only the failures, which read as if the game had stopped there.
    if (g_failures) rt::log("DVD read of %u bytes at %08X read on retry %u: the game carries on", length, offset, g_failures);
    g_failures = 0;
    g_no_disk = false;
    g_head = uint64_t{offset} + length;
    rt::poke32(b + kTransferred, length);
    g_busy = false;
    finish(c, cmd, kEnd, static_cast<int32_t>(length), true);
}

// What is in the drive once its cover closes, or while it holds the wrong disc: the image opened
// again (g_look), and what it turned out to be, once known. The guest's thread.
void look_at_disc() {
    drop(g_fetch);
    for (Command& waiting : g_waiting) drop(waiting.ahead);  // (read again from the disc now in the drive)
    g_look = fetch(0, 0, false, true);
    g_look_from = g_look_at = time_base();
    note_deadline(g_look_at);
}
bool looked_at_disc() {  // true once it is known
    {
        std::unique_lock l(g_look->lock);
        if (host_wait()) g_look->ready.wait(l, [] { return g_look->done; });
        if (!g_look->done) {
            g_look_at = time_base() + kTimerHz / 2000;
            note_deadline(g_look_at);
            return false;
        }
    }
    const std::shared_ptr<Fetch> look = std::move(g_look);
    const bool same = look->error.empty();
    const bool was_wrong = g_wrong_disk;
    g_wrong_disk = !same && look->another;
    if (g_wrong_disk) {
        if (!was_wrong) rt::log("DVD: the drive holds another disc (%s): the game is told it's the wrong disc", look->error.c_str());
        g_wrong_check_at = time_base() + 2 * kTimerHz;
        note_deadline(g_wrong_check_at);
    } else {
        if (was_wrong) rt::log("DVD: the game's disc is back in the drive");
        if (same) g_failures = 0, g_no_disk = false;
    }
    return true;
}
void restart_command() {  // the drive reads again: the command it holds goes on after the spin-up
    if (!g_busy) return;
    rt::poke32(g_executing.block + kState, drive_stopped() ? stopped_state() : kBusy);
    if (drive_stopped()) return;
    g_done_at = std::max(time_base(), g_look_from + static_cast<uint64_t>(kSpinUpSeconds / std::max(drive_speed(), 1e-9) * double(kTimerHz)));
    if (drive_speed() == 0.0) g_done_at = time_base();
    g_due_at = g_done_at, g_read_looked = false;
    // Read again from the disc now in the drive (look_at_disc may have opened it afresh).
    drop(g_fetch);
    g_fetch = fetch(rt::peek32(g_executing.block + kOffset), rt::peek32(g_executing.block + kLength));
    note_deadline(g_done_at);
    wake_idle();
}
void watch_cover() {
    const bool open = g_disc_cover_open.load(std::memory_order_relaxed);
    if (open != g_cover_seen_open) {
        g_cover_seen_open = open;
        if (open) {
            rt::log("DVD: the disc cover is open: the drive stops");
            drop(g_look);
            if (g_busy) rt::poke32(g_executing.block + kState, kCoverOpen);
        } else {
            rt::log("DVD: the disc cover is closed: the drive reads the disc again");
            look_at_disc();
            if (g_busy) rt::poke32(g_executing.block + kState, stopped_state());
        }
    } else if (!g_look && g_wrong_disk && !open && poll_now() >= g_wrong_check_at) {
        look_at_disc();
    }
    if (g_look && looked_at_disc()) restart_command();
}

void poll_drive() {
    watch_cover();
    if (drive_stopped()) return;
    if (g_busy && !g_completion_posted && poll_now() >= g_done_at) {
        g_completion_posted = true;
        post_interrupt([serial = g_serial](Cpu& c) { complete(c, serial); });
    }
}

bool has_pending_read(uint32_t block) {
    return (g_busy && g_executing.block == block) ||
           std::any_of(g_waiting.begin(), g_waiting.end(), [block](const Command& command) { return command.block == block; });
}

// DVDReadAbsAsyncPrio: queue a read by disc offset.
void queue_read(uint32_t block, uint32_t addr, uint32_t length, uint32_t offset, uint32_t callback, int32_t priority) {
    rt::poke32(block + kCommand, 1);
    rt::poke32(block + kAddr, addr);
    rt::poke32(block + kLength, length);
    rt::poke32(block + kOffset, offset);
    rt::poke32(block + kTransferred, 0);
    rt::poke32(block + kCallback, callback);
    rt::poke32(block + kState, kWaiting);
    auto at = g_waiting.begin();
    while (at != g_waiting.end() && at->priority <= priority) ++at;  // first come first served within a priority
    const auto queued = g_waiting.insert(at, {block, callback, priority});
    // Behind another command, its bytes are read from now on, while the drive is busy with that one: a
    // host slower than the drive (a hard disk not yet spun up, a network folder) has caught up by its turn.
    // Up to 4 MB so, the guest's own memory being 24.
    if (g_busy && reader_on() && !drive_stopped()) {
        uint64_t held = length;
        for (const Command& c : g_waiting) held += c.ahead ? c.ahead->length : 0;
        if (held <= (4u << 20)) queued->ahead = fetch(offset, length, true);
    }
    start_next();
}

// The bounds DVDReadPrio and DVDReadAsyncPrio check (they panic outside them):
// the offset no further than the file's end (at its end is allowed), the end
// within the file rounded up to the drive's 32 bytes.
void check_bounds(Cpu& c, const char* who, uint32_t fi, uint32_t length, uint32_t offset) {
    const uint32_t size = rt::peek32(fi + kFileLength);
    if (offset > size) rt::fatal(&c, "%s: offset %u is outside the file (%u bytes)", who, offset, size);
    if (uint64_t{offset} + length >= uint64_t{size} + 32) rt::fatal(&c, "%s: %u bytes at %u run past the file's end (%u bytes)", who, length, offset, size);
}

// Development (MKDD_COVER_AT=<seconds>[:<seconds>]): the disc cover is opened that many seconds
// of game time after start-up and, with the second figure, closed again that long after, as the
// settings menu's button does: the game's own error screen and its way back, in a run without a
// player.
void schedule_cover() {
    const char* option = std::getenv("MKDD_COVER_AT");
    if (!option) return;
    const std::string_view text(option);
    const size_t colon = text.find(':');
    const auto open = rt::parse_finite_real(text.substr(0, colon));
    double stays = 1.0;  // seconds, where they are said
    if (colon != text.npos) stays = rt::parse_finite_real(text.substr(colon + 1)).value_or(-1.0);
    if (!open || *open < 0.0 || *open > 1e6 || stays <= 0.0 || stays > 1e6) {
        rt::log("MKDD_COVER_AT: expected the seconds until the cover opens, and optionally :the seconds it stays open");
        return;
    }
    // On the drive's own clock, not as an interrupt: the game's error screen must see it close
    // whatever its threads are doing then.
    static uint64_t open_at = UINT64_MAX, shut_at = UINT64_MAX;
    open_at = time_base() + ticks_from_us(static_cast<uint64_t>(*open * 1e6));
    if (colon != text.npos) shut_at = open_at + ticks_from_us(static_cast<uint64_t>(stays * 1e6));
    add_timer_source(
        [] {
            const uint64_t now = time_base();
            if (now >= open_at) open_at = UINT64_MAX, g_disc_cover_open.store(true, std::memory_order_relaxed);
            if (open_at == UINT64_MAX && now >= shut_at) shut_at = UINT64_MAX, g_disc_cover_open.store(false, std::memory_order_relaxed);
        },
        [] { return std::min(open_at, shut_at); });
}

// ---- the API
void DVDInit(Cpu&) {  // OSInit calls it, and the game again
    static bool done = false;
    if (done) return;
    done = true;
    schedule_cover();
    add_timer_source(poll_drive, [] {
        if (g_look) return g_look_at;
        if (g_wrong_disk && !g_cover_seen_open) return g_wrong_check_at;  // (looked at again for the right disc)
        return g_busy && !g_completion_posted && !drive_stopped() ? g_done_at : UINT64_MAX;
    });
}

void DVDConvertPathToEntrynum(Cpu& c) {
    c.r[3] = static_cast<uint32_t>(path_to_entry(reinterpret_cast<const char*>(rt::guest_ptr(c.r[3]))));
}

// The last file opened and when (steady clock, ns), for the watchdog's report of a game that
// stands still (dvd_last_open: any thread).
std::atomic<int32_t> g_last_opened{-1};
// The file table's paths for that report, copied once: the watchdog's thread never looks at the
// disc itself, which reopen_game_disc may replace on the game's thread meanwhile.
std::atomic<const std::vector<std::string>*> g_opened_names{nullptr};
std::atomic<int64_t> g_last_opened_ns{0};
int64_t steady_ns() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

bool open_entry(uint32_t n, uint32_t fi) {
    const auto& entries = fst();
    if (n >= entries.size() || entries[n].directory || has_pending_read(fi)) return false;
    static const bool say = std::getenv("MKDD_DVD_LOG") != nullptr;  // development: which files the game opens, and when
    static const uint64_t first = time_base();
    if (say) rt::log("DVD: %.2f s: opens %s (%u bytes)", double(time_base() - first) / double(kTimerHz), entries[n].path.c_str(), entries[n].size);
    if (!g_opened_names.load(std::memory_order_relaxed)) {
        static std::vector<std::string> names;  // (filled once, before it is published)
        names.reserve(entries.size());
        for (const auto& entry : entries) names.push_back(entry.path);
        g_opened_names.store(&names, std::memory_order_release);
    }
    g_last_opened_ns.store(steady_ns(), std::memory_order_relaxed);
    g_last_opened.store(static_cast<int32_t>(n), std::memory_order_release);
    // A movie (the opening one after the logos, the title's demos): a stage of the start-up that
    // the log says each time, so a report shows how far the game came.
    const std::string& path = entries[n].path;
    if (!say && path.size() > 4 && same_name(path.substr(path.size() - 4), ".thp"))
        rt::log("DVD: the game opens the movie %s (%u bytes)", path.c_str(), entries[n].size);
    const auto own = g_own_files.find(n);
    rt::poke32(fi + kFileStart, own != g_own_files.end() ? uint32_t(own->second.at) : entries[n].offset);
    rt::poke32(fi + kFileLength, own != g_own_files.end() ? own->second.size : entries[n].size);
    rt::poke32(fi + kTransferred, 0);
    rt::poke32(fi + kFileCallback, 0);
    rt::poke32(fi + kState, kEnd);
    return true;
}
void DVDFastOpen(Cpu& c) {  // (entrynum, fileInfo) -> TRUE, or FALSE for a directory or a bad number
    c.r[3] = static_cast<int32_t>(c.r[3]) >= 0 && open_entry(c.r[3], c.r[4]);
}
void DVDOpen(Cpu& c) {  // (path, fileInfo) -> TRUE, or FALSE if there's no such file
    const char* path = reinterpret_cast<const char*>(rt::guest_ptr(c.r[3]));
    const int32_t n = path_to_entry(path);
    if (n < 0) rt::log("DVDOpen: there's no %s on the disc", path);
    c.r[3] = n >= 0 && open_entry(static_cast<uint32_t>(n), c.r[4]);
}

// DVDCancel: take a command out of the queue, or stop the one running; its
// callback hears -3. Done at once, so there's nothing to wait for.
void cancel(Cpu& c, uint32_t block) {
    const uint32_t state = rt::peek32(block + kState);
    if (state == kWaiting) {
        for (auto it = g_waiting.begin(); it != g_waiting.end(); ++it)
            if (it->block == block) {
                Command cmd = *it;
                g_waiting.erase(it);
                drop(cmd.ahead);
                finish(c, cmd, kCancelled, -3, false);
                return;
            }
    } else if ((state == kBusy || state == kNoDisk || state == kCoverOpen || state == kWrongDisk) && g_busy && g_executing.block == block) {
        const Command cmd = g_executing;
        g_busy = false;
        drop(g_fetch);
        g_failures = 0;
        g_no_disk = false;
        finish(c, cmd, kCancelled, -3, true);
    }
}
void DVDCancel(Cpu& c) {  // (block) -> 0
    cancel(c, c.r[3]);
    c.r[3] = 0;
}
void DVDClose(Cpu& c) {  // (fileInfo) -> TRUE: cancels what the file still has going
    cancel(c, c.r[3]);
    c.r[3] = 1;
}

void DVDReadAsyncPrio(Cpu& c) {  // (fileInfo, addr, length, offset, callback, prio) -> TRUE
    const uint32_t fi = c.r[3];
    if (has_pending_read(fi)) {
        c.r[3] = 0;
        return;
    }
    check_bounds(c, "DVDReadAsync", fi, c.r[5], c.r[6]);
    rt::poke32(fi + kFileCallback, c.r[7]);  // the SDK's own callback passes the result on to it: here it's called directly
    queue_read(fi, c.r[4], c.r[5], rt::peek32(fi + kFileStart) + c.r[6], c.r[7], static_cast<int32_t>(c.r[8]));
    c.r[3] = 1;
}

void DVDReadPrio(Cpu& c) {  // (fileInfo, addr, length, offset, prio) -> bytes read, -1 on a fatal error, -3 if cancelled
    const uint32_t fi = c.r[3];
    if (has_pending_read(fi)) {
        c.r[3] = 0xFFFFFFFFu;
        return;
    }
    check_bounds(c, "DVDRead", fi, c.r[5], c.r[6]);
    queue_read(fi, c.r[4], c.r[5], rt::peek32(fi + kFileStart) + c.r[6], 0, static_cast<int32_t>(c.r[7]));
    for (;;) {
        const uint32_t state = rt::peek32(fi + kState);
        if (state == kEnd) {
            c.r[3] = rt::peek32(fi + kTransferred);
            return;
        }
        if (state == kFatal || state == kCancelled) {
            c.r[3] = state == kFatal ? 0xFFFFFFFFu : 0xFFFFFFFDu;
            return;
        }
        wait_on(c, kSyncQueue);
    }
}

void DVDGetCommandBlockStatus(Cpu& c) {
    deliver_interrupts(c);  // a polling loop: let a pending completion arrive
    const uint32_t s = rt::peek32(c.r[3] + kState);
    c.r[3] = s == 3 ? 1 : s;  // DVD_STATE_COVER_CLOSED reads as busy
}

// The cover is reported open at once, the drive idle or not: the game looks every frame.
void DVDGetDriveStatus(Cpu& c) {
    deliver_interrupts(c);
    watch_cover();
    c.r[3] = g_cover_seen_open ? kCoverOpen : g_wrong_disk ? kWrongDisk : g_no_disk ? kNoDisk : (g_busy || g_finishing || g_look) ? kBusy : kEnd;
}
// The game's disc is in the drive, unless its image can't be read, the cover is open or it holds
// another disc. (ResetAgent::calc asks it before a reset: without the disc, the console's menu.)
void DVDCheckDisk(Cpu& c) {
    watch_cover();
    c.r[3] = g_no_disk || drive_stopped() ? 0 : 1;
}
void DVDGetCurrentDiskID(Cpu& c) { c.r[3] = 0x80000000u; }  // where the boot ROM read it to

}  // namespace

OwnFiles use_own_files(const std::filesystem::path& folder) {
    namespace fs = std::filesystem;
    OwnFiles found;
    g_own_files.clear();
    std::error_code ec;
    const auto& entries = fst();
    uint64_t next = kOwnFilesFrom;
    // Every file under `from`; `root`: the folder the disc's own folders would lie in.
    const auto take = [&](const fs::path& root, const fs::path& from) {
        std::vector<fs::path> files;
        for (fs::recursive_directory_iterator it(from, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end; it.increment(ec)) {
            std::error_code one;
            if (it->is_regular_file(one)) files.push_back(it->path());
        }
        std::sort(files.begin(), files.end());
        for (const fs::path& file : files) {
            std::string name = qilin::utf8_path(file.lexically_relative(root));
            std::replace(name.begin(), name.end(), '\\', '/');
            const int32_t entry = path_to_entry(name);
            std::error_code one;
            const uint64_t size = fs::file_size(file, one);
            if (entry <= 0 || entries[size_t(entry)].directory || one || size == 0 || size > 0x20000000u) {
                if (found.unknown.size() < 20) found.unknown.push_back(name);
                ++found.left_out;
                continue;
            }
            OwnFile& own = g_own_files[uint32_t(entry)];
            if (own.at == 0 || size > own.size) {  // (a second one of that file may need more room)
                if (next + size + 64 > 0xFFFF0000u) {
                    if (own.at == 0) g_own_files.erase(uint32_t(entry));
                    ++found.left_out;
                    continue;
                }
                own.at = next;
                next += (size + 64 + 0x7FFF) & ~uint64_t{0x7FFF};
            }
            own.file = file, own.size = uint32_t(size);
        }
    };
    std::vector<fs::path> folders;
    for (fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code one;
        if (it->is_directory(one)) folders.push_back(it->path());
    }
    std::sort(folders.begin(), folders.end());  // (the later name wins where two have the same file)
    for (const fs::path& one : folders)
        if (path_to_entry(qilin::utf8_path(one.filename())) > 0) take(folder, one);  // one of the disc's folders, right here
    for (const fs::path& one : folders) {
        const std::string name = qilin::utf8_path(one.filename());
        if (name.starts_with('_') || path_to_entry(name) > 0) continue;  // (put aside, or taken above)
        std::error_code is;
        const fs::path root = fs::is_directory(one / "files", is) ? one / "files" : one;  // (as an extracted disc has them)
        take(root, root);
    }
    found.used = g_own_files.size();
    for (const auto& [entry, own] : g_own_files)
        rt::log("DVD: %s comes from %s (%u bytes; the disc's has %u)", entries[entry].path.c_str(), qilin::utf8_path(own.file).c_str(), own.size, entries[entry].size);
    for (const std::string& name : found.unknown) rt::log("DVD: %s in the mods folder is no file of the disc (or is empty): left out", name.c_str());
    return found;
}

uint64_t own_files_mark() {
    std::map<std::string, const OwnFile*> by_name;
    for (const auto& [entry, own] : g_own_files) {
        const std::string& name = fst()[entry].path;
        const std::string_view plain = std::string_view(name).substr(name.starts_with('/') ? 1 : 0);
        constexpr std::string_view kHarmless[] = {"AudioRes/", "Movie/", "StaffGhosts/", "CourseName/", "opening.bnr", "debugInfoS.MAP"};
        if (std::none_of(std::begin(kHarmless), std::end(kHarmless), [&](std::string_view one) { return plain.starts_with(one); }))
            by_name.emplace(plain, &own);
    }
    if (by_name.empty()) return 0;
    uint64_t mark = 0xCBF29CE484222325u;  // FNV-1a
    const auto take = [&mark](const char* p, size_t n) {
        for (size_t i = 0; i < n; ++i) mark = (mark ^ uint8_t(p[i])) * 0x100000001B3u;
    };
    std::vector<char> piece(1u << 20);
    for (const auto& [name, own] : by_name) {
        take(name.c_str(), name.size() + 1);
        take(std::to_string(own->size).c_str(), std::to_string(own->size).size() + 1);
        std::ifstream f(own->file, std::ios::binary);
        while (f.read(piece.data(), std::streamsize(piece.size())), f.gcount() > 0) take(piece.data(), size_t(f.gcount()));
    }
    return mark ? mark : 1;
}

std::string dvd_last_open() {
    const int32_t n = g_last_opened.load(std::memory_order_acquire);
    if (n < 0) return "the game has opened no file on the disc yet";
    const std::vector<std::string>* names = g_opened_names.load(std::memory_order_acquire);
    char text[512];
    std::snprintf(text, sizeof text, "the last file the game opened: %s, %.1f s ago",
                  names && size_t(n) < names->size() ? (*names)[static_cast<size_t>(n)].c_str() : "?",
                  double(steady_ns() - g_last_opened_ns.load(std::memory_order_relaxed)) / 1e9);
    return text;
}

void log_dvd_state() {
    if (!g_busy) {
        rt::log("DVD: the drive is idle, %zu reads waiting", g_waiting.size());
        return;
    }
    const uint32_t b = g_executing.block;
    const uint64_t now = time_base();
    rt::log("DVD: the drive reads %u bytes at %08X, due %s%.3f s%s; %zu more waiting%s", rt::peek32(b + kLength), rt::peek32(b + kOffset),
            g_done_at >= now ? "in " : "", double(g_done_at >= now ? g_done_at - now : now - g_done_at) / double(kTimerHz),
            g_done_at >= now ? "" : " ago", g_waiting.size(), g_no_disk ? " (the disc image can't be read: the game is told there's no disc)" : "");
}

namespace {

const build::Native kReplacements[] = {
    // dvdfs.c
    {"DVDConvertPathToEntrynum", DVDConvertPathToEntrynum},
    {"DVDFastOpen", DVDFastOpen},
    {"DVDOpen", DVDOpen},
    {"DVDClose", DVDClose},
    {"DVDReadAsyncPrio", DVDReadAsyncPrio},
    {"DVDReadPrio", DVDReadPrio},
    // dvd.c
    {"DVDInit", DVDInit},
    {"DVDGetCommandBlockStatus", DVDGetCommandBlockStatus},
    {"DVDGetDriveStatus", DVDGetDriveStatus},
    {"DVDCancel", DVDCancel},
    {"DVDGetCurrentDiskID", DVDGetCurrentDiskID},
    {"DVDCheckDisk", DVDCheckDisk},
};

}  // namespace

std::span<const rt::Provided> dvd_replacements() {
    static std::vector<rt::Provided> at;  // (the running build's addresses)
    return build::resolve(kReplacements, at);
}

}  // namespace mkdd
