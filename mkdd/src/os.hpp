// What the replacements share: the interrupt model and calls into guest code.
//
// The guest's interrupt handlers (a DVD read finishing, an alarm, the
// retrace) run its callbacks on whichever thread was interrupted, with
// interrupts off. Here, completions are queued and delivered at safe points:
// whenever the guest enables interrupts, and inside every replacement that
// waits or polls. Only replaced calls can see a delivery, and each one is
// entered with the guest's registers written back, which makes a delivery the
// same as an interrupt arriving at that instruction.
#pragma once

#include <atomic>
#include <cstdint>
#include <functional>

#include "qilin/rt/system.hpp"

namespace mkdd {

// Run just before the program ends without destructors (the game leaving,
// a reset, the window closing): main.cpp saves the pipeline cache there.
inline void (*g_before_exit)() = nullptr;
// The same for the files written in play on the file thread (the settings, an F9 capture): main.cpp
// waits for them there, so a change or a capture asked for just before isn't lost.
inline void (*g_before_exit_files)() = nullptr;
inline void before_exit() {
    if (g_before_exit) g_before_exit();
    if (g_before_exit_files) g_before_exit_files();
}

// The refresh of the display the window is on, in Hz (0 when unknown or
// without vsync), and whether the retraces are locked to it: for the F3 overlay.
inline std::atomic<double> g_display_hz{0};

// Queue an interrupt's work; it runs with interrupts off, at the next safe point.
void post_interrupt(std::function<void(qilin::rt::Cpu&)> work);
// A source of timed interrupts (the retrace, alarms): `poll` is called at
// every safe point to post whatever has come due by the host clock;
// `deadline` says when the next one is due (UINT64_MAX: none), so a wait with
// every thread blocked knows how long to sleep. `exact`: with every thread
// blocked, its deadline is met to within tens of microseconds (idle_sleep's
// on_time: the retrace that paces frames, the game's alarms); the others (a
// DMA's end, a sample of the controllers) may then come as late as the OS's
// timer slack, which spares a core the yielding before each. (A lifted loop
// polling the hardware, poll_loop, meets every deadline on time: it may be
// timing it.)
void add_timer_source(std::function<void()> poll, std::function<uint64_t()> deadline, bool exact = false);
// For a source's `poll`: the time its pass over the sources began, read once for all of them. (Any
// other time, now.) The game's thread.
inline uint64_t g_poll_now = 0;
uint64_t time_base();
inline uint64_t poll_now() { return g_poll_now ? g_poll_now : time_base(); }
uint64_t next_timer_deadline();
uint64_t next_timer_deadline(bool& exact);  // and whether the soonest is an exact one's
// (Both also publish the soonest to the poll clock: start_poll_clock. The second is asked for before idle_sleep: where
// an exact deadline comes within half a millisecond of the soonest, it says that one, and both are met by one sleep.)
// Sleep up to `ns` while every guest thread waits, or until another host
// thread calls wake_idle because it has something for a timer source to
// post (the GPU thread, reaching a draw-done command). `on_time`: the end is a
// timer's deadline (a retrace), so it is met to within tens of microseconds:
// the OS sleeps until shortly before it, and the rest is spent awake (cpu_rest.hpp).
// Otherwise the end is only an upper bound and the OS's timer slack is fine.
void idle_sleep(uint64_t ns, bool on_time = true);
void wake_idle();
// The time spent in idle_sleep so far (the guest with nothing to run), for the report: the rest is work.
uint64_t idle_time_ns();
// Of that, the time spent yielding just before exact deadlines (a core kept busy), for the report.
uint64_t idle_spin_ns();
uint64_t idle_spins();  // ... and how many times

// Called when the guest writes WPAR (PPCMtwpar), which resets the write-gather
// pipe; the GPU (gpu.cpp) installs it.
void on_wpar_write(void (*reset)());
// The guest's time base: 40.5 MHz (a quarter of the bus clock), counted from
// 1 January 2000, 00:00 local time as on the console, less the time the game
// spent paused and the stretches the host didn't run it (asleep, stopped in a
// debugger): guest_clock.hpp.
uint64_t time_base();
// A time-base value as the steady clock's (ns since its epoch): what the guest's timers mean on the host.
uint64_t steady_ns_at(uint64_t time_base_value);
// Whether a component cable is plugged in: the console's hardware, apart from
// SRAM's progressive flag (the settings' [console] component_cable). VIGetDTVStatus.
inline std::atomic<bool> g_component_cable{true};
// SRAM settings the game itself changed (OSSetSoundMode, OSSetProgressiveMode,
// PAL's OSSetEuRgb60Mode): 0 or 1 once it has, -1 otherwise. The main loop takes
// them (exchange with -1) and writes them to the settings file, as the console
// keeps them in SRAM.
inline std::atomic<int> g_game_set_stereo{-1}, g_game_set_progressive{-1}, g_game_set_eurgb60{-1};
// SRAM's EuRGB60 flag as the game sees it now (a PAL console's 60 Hz): the answer
// the PAL game's question at start-up offers.
bool sram_eurgb60();
// The console's reset switch, held or not: the host sets it; the game reads
// it through OSGetResetSwitchState.
inline std::atomic<bool> g_reset_button{false};
// Each press of it, counted by the host as it goes down: a tap let go again before the game next
// looks (a frame, more while it loads) still reaches it (os.cpp's OSGetResetSwitchState).
inline std::atomic<uint32_t> g_reset_presses{0};
// The disc drive's cover, open or not: the settings menu opens and closes it; the drive (dvd.cpp)
// stops while it's open, and the game shows its own "the Disc Cover is open" message.
inline std::atomic<bool> g_disc_cover_open{false};
// The drive's time over the game's reads so far, by the console's own timing, and how much later than
// that the host's bytes came: for the report (time base ticks).
inline std::atomic<uint64_t> g_drive_ticks{0}, g_drive_late_ticks{0};
// The game starts beside the window and the graphics device (main.cpp), which take the longest: until they
// are there (graphics_ready), it stops at the retrace after its first picture, its time stopped with it.
inline std::atomic<bool> g_graphics_ready{true}, g_first_picture{false};
void graphics_ready();
// The drive's speed against the console's, read as each read starts, so it can change in play: 1 the
// console's own, 4 a quarter of its loading times, 0 none. MKDD_DVD_SPEED goes before it.
inline std::atomic<float> g_disc_speed{1.0f};
// A line for the five-second report (vi.cpp) from a device that has one to give: the Broadband
// Adapter's traffic while LAN play is on (eth.cpp). Set once, before the game runs.
inline std::atomic<void (*)()> g_device_report{nullptr};

// Pausing the game for the settings menu. The main thread asks; the guest's
// running thread parks at the next retrace (vi.cpp), and since only one
// guest thread runs at a time the whole game stands still. The time base
// stops while it's parked, so its clock, alarms and audio go on from where
// they were.
void request_pause(bool on);
// The same for the app in the background (iPadOS: main.cpp), a reason of its
// own: the game stays parked until neither asks.
void request_background_pause(bool on);
// The same for a window that hasn't the focus ([display] pause_unfocused).
void request_focus_pause(bool on);
bool game_parked();
void park_if_requested();  // the guest's thread, at each retrace
// Days since 1970-01-01 of a Gregorian date, and back.
int64_t days_from_civil(int64_t y, unsigned m, unsigned d);
void civil_from_days(int64_t days, int64_t& y, unsigned& m, unsigned& d);

// Start the program again with its original command line (the game's reset).
// main sets it up; it doesn't return.
void set_command_line(int argc, char** argv);
// Run as the program starts itself again (restart.cpp), after before_exit: main.cpp lets go of
// the data folder's lock with it.
inline void (*g_before_restart)() = nullptr;
[[noreturn]] void restart_program();
inline constexpr uint64_t kTimerHz = 40500000;
// A safe point: run what's queued if interrupts are on, then switch threads
// if that woke one of higher priority (threads.cpp).
void deliver_interrupts(qilin::rt::Cpu& c);
// The same, for the game's own OSRestoreInterrupts and OSEnableInterrupts, which come in their
// thousands (each small call on a voice of the sound library has one): one look at the clock where
// nothing can have come due, rather than asking every timer source.
void deliver_restored(qilin::rt::Cpu& c);
// What deliver_restored does where it asks no timer source (until it is set, it asks them every time).
void set_between_polls(void (*work)());
// The same with interrupts taken as on, without switching: for the wait loop
// that runs while every thread is blocked. True if anything ran.
bool deliver_interrupts_idle(qilin::rt::Cpu& c);
bool has_pending_interrupts();
// The back edge of a lifted poll loop (rt::set_idle): deliver what's due, or
// sleep until the next timed event (a millisecond at most).
void poll_loop(qilin::rt::Cpu& c);
// For the watchdog's report of a game that stands still (any thread): the next poll loop that
// runs with interrupts off (where the retrace's own report can't come) logs the guest's threads.
void request_masked_poll_report();
// What a reset (OSResetSystem) lets finish first, up to 10 s of the game's time: the memory
// card's call under way (card.cpp: a write is committed when its time is up), as the SDK's own
// card reset function has it. Null: nothing.
// (Inline: card.cpp is linked without os.cpp in its test, os.cpp without card.cpp in its own.)
inline bool (*g_reset_waits_for)() = nullptr;
inline void set_reset_waits_for(bool (*busy)()) { g_reset_waits_for = busy; }
// The back edge of any other lifted loop, when rt::g_poll_due is set
// (rt::set_poll): a safe point like the others, so a loop that calls nothing
// (a file being decompressed, a movie frame decoded) can't hold the sound's
// interrupt back. start_poll_clock's thread sets the flag when the next timer
// deadline the guest's thread published (next_timer_deadline publishes it)
// has come, every millisecond while it stays due undelivered, and 4 ms after
// the last publication in case a timer was set since; MKDD_POLL=ms sets it
// every millisecond instead, MKDD_POLL=0 never.
void poll_point(qilin::rt::Cpu& c);
// A timer due at `t` was just set (an alarm): the poll clock hears of it now
// if it's sooner than what it waits for.
void note_deadline(uint64_t t);
uint64_t poll_point_count();  // how many times it has run (the report's)
uint64_t poll_clock_count();  // how many times the clock has set the flag
uint64_t poll_clock_wakes();  // ... and how many times its thread woke
void start_poll_clock();
bool interrupts_enabled();
uint32_t interrupt_mask();  // the OS's: bit 31-n set masks interrupt n
void set_interrupts_enabled(bool on);  // a thread switch restores the new thread's
bool in_interrupt();                   // inside an interrupt's work

// Raise OS interrupt `n` (__OS_INTERRUPT_*, listed in os.cpp: 5 audio DMA,
// 6 ARAM, 7 DSP, 9-16 EXI, 17 CP, 18 PE token, 19 PE finish, 20 SI ...): its
// registered handler runs as an interrupt, if unmasked; a masked one is held
// until the OS unmasks it or the device clears the line.
void raise_interrupt(uint32_t n);
// Deassert a device interrupt, including a delivery already queued or masked.
void clear_interrupt(uint32_t n);
// Inside an interrupt's work: run OS interrupt `n`'s handler now. False if
// the OS has it masked (nothing ran). For level-triggered sources (the DSP).
bool call_interrupt_handler(qilin::rt::Cpu& c, uint32_t n);

// threads.cpp: after an interrupt's work, switch if it readied a thread of
// higher priority than the one running.
void preempt(qilin::rt::Cpu& c);

// Call guest function `fn` with r3, r4 as if from an interrupt: on a fresh
// frame below the current stack, with every register restored afterwards.
void guest_callback(qilin::rt::Cpu& c, uint32_t fn, uint32_t a0, uint32_t a1);
// The same, for a callback whose result the caller needs: what it left in r3 (the Broadband
// Adapter's receive callback gives the buffer to receive into).
uint32_t guest_call(qilin::rt::Cpu& c, uint32_t fn, uint32_t a0, uint32_t a1);

}  // namespace mkdd
