package io.github.qilin1066.mkdd;

// Physical Back keys arrive as a pair. A stray release after a device
// change or the activity resuming must not toggle the settings.
final class GameBackInput {
    private Integer pressedDevice;

    void press(int device, boolean repeated) {
        if (!repeated) pressedDevice = device;
    }

    boolean release(int device, boolean canceled) {
        if (pressedDevice == null || pressedDevice != device) return false;
        clear();
        return !canceled;
    }

    void clear() { pressedDevice = null; }
}
