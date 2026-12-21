package io.github.qilin1066.mkdd;

import java.io.File;
import java.util.function.BooleanSupplier;

// UI state shared across launcher activity instances in the same process.
// The launcher updates it only on Android's main thread.
final class LauncherPresentation {
    static final class Message {
        final String title, text;

        Message(String title, String text) {
            this.title = title;
            this.text = text;
        }
    }

    private Message pending;
    private boolean launching;

    void resume() { launching = false; }

    void remember(String title, String text) {
        if (title != null) pending = new Message(title, text);
    }

    Message takeMessage(boolean foreground) {
        if (!foreground || launching) return null;
        Message message = pending;
        pending = null;
        return message;
    }

    boolean canLaunch() { return !launching; }

    boolean beginLaunch(boolean foreground) {
        if (!foreground || launching) return false;
        launching = true;
        return true;
    }

    boolean takeRestart(File marker, boolean foreground, boolean busy, BooleanSupplier ready) {
        return foreground && !launching && !busy && marker.isFile() && ready.getAsBoolean() && marker.delete();
    }
}
