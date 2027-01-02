#pragma once
#include <cstdint>
#include <optional>
namespace mkdd {
struct GcPad { bool connected; uint16_t buttons; int8_t stick_x, stick_y, c_x, c_y; uint8_t l, r; };  // buttons: the SDK's PAD_BUTTON_* bits (LEFT 0x0001, RIGHT 0x0002, DOWN 0x0004, UP 0x0008, Z 0x0010, R 0x0020, L 0x0040, A 0x0100, B 0x0200, X 0x0400, Y 0x0800, START 0x1000); sticks -128..127 before the SDK's clamp; l, r 0..255
GcPad gc_pad(int port);            // a consistent snapshot
GcPad consume_gc_pad(int port);    // PADRead also receives button presses since the previous read
void gc_rumble(int port, bool on); // PADControlMotor, and the wheel's force feedback
bool gc_wheel(int port);           // the port holds the steering wheel (the settings' device = wheel)
// A real steering wheel on a wheel port (a PC wheel, qilin/host/wheel.hpp): its own steering, the whole
// way and without a stick's dead zone, its pedals by their travel and its paddles. `real` false: the
// port's wheel is played with a controller's stick and buttons.
struct GcWheel { bool real = false; int8_t steer = 0; uint8_t gas = 0, brake = 0; bool paddle_l = false, paddle_r = false; };
constexpr bool wheel_held(const GcWheel& wheel) {
    return wheel.real && (wheel.steer < -8 || wheel.steer > 8 || wheel.gas > 16 || wheel.brake > 16 ||
                          wheel.paddle_l || wheel.paddle_r);
}
GcWheel gc_wheel_axes(int port);
// The wheel's motor as the game last set it (SIControlSteering): -128 to 127, 0 off.
void set_gc_wheel_force(int port, int level);
}

// The four controller ports between the window's thread and the guest
// (input.cpp). The main thread writes each port's pad after every poll, made
// from the player's bindings (input_map.hpp) or a script (MKDD_INPUT); the
// guest's PADRead reads it, and PADControlMotor says whether a port's
// controller should rumble. Ports are 0 to 3; any other reads as an empty
// port. While the settings menu is open every port reads as its controller
// at rest (still connected).
namespace mkdd {

inline constexpr int kGcPorts = 4;

// After the menu or another window the game gets nothing until all is let go (the press that closed the menu isn't
// play). But a worn stick or trigger never rests, and a key may be held for another program: after this long what is
// still held counts as it is, where the game would otherwise have stayed without any input for good.
class LetGo {
public:
    static constexpr uint64_t kMostMs = 1500;
    // Something is to be let go first (again): said at each pass while it is so.
    void ask() { waiting_ = true, since_ms_.reset(); }
    bool waiting() const { return waiting_; }
    // A look at the controls; whether the game is to have nothing of this one.
    bool look(bool any_held, uint64_t now_ms) {
        if (!waiting_) return false;
        if (!since_ms_) since_ms_ = now_ms;
        if (!any_held || now_ms - *since_ms_ >= kMostMs) waiting_ = false;
        return true;
    }

private:
    bool waiting_ = false;
    std::optional<uint64_t> since_ms_;
};
enum GcButton : uint16_t {
    kGcLeft = 0x0001, kGcRight = 0x0002, kGcDown = 0x0004, kGcUp = 0x0008, kGcZ = 0x0010, kGcR = 0x0020, kGcL = 0x0040,
    kGcA = 0x0100, kGcB = 0x0200, kGcX = 0x0400, kGcY = 0x0800, kGcStart = 0x1000,
};

// The main thread's side.
// `live` is the player's input before scripts and probes modify `pad`.
// Passing null clears presses buffered for the next PADRead.
void set_gc_pad(int port, const GcPad& pad, const GcPad* live = nullptr);
// A last look at a port's input as PADRead takes it (late_input.hpp), on the guest's thread: true if
// it made `pad`, which holds what was published, anew. Before the game starts; null: none.
using LateLook = bool (*)(int port, GcPad& pad);
void set_late_look(LateLook look);
// The main thread's. A knock the game began and ended between two looks counts at the next one, for a frame (17 ms).
bool gc_rumble_wanted(int port);
// The settings' device for a port: the steering wheel, or a controller (the main thread, at any time).
void set_gc_wheel(int port, bool wheel);
void set_gc_wheel_axes(int port, const GcWheel& wheel);
int gc_wheel_force(int port);

}  // namespace mkdd
