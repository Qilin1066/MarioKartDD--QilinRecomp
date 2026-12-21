package io.github.qilin1066.mkdd;

import java.nio.file.Files;
import java.nio.file.Path;
import java.util.concurrent.atomic.AtomicInteger;

public final class LauncherPresentationTest {
    private static int checks;

    private static void check(boolean value, String message) {
        ++checks;
        if (!value) throw new AssertionError(message);
    }

    private static void physicalBack() {
        GameBackInput input = new GameBackInput();
        check(!input.release(7, false), "an unpaired Back release does not toggle the settings");
        input.press(7, false);
        input.press(9, true);
        check(!input.release(9, false) && input.release(7, false), "a repeated event cannot transfer a Back press to another device");
        check(!input.release(7, false), "one press cannot toggle twice");
        input.press(7, false);
        check(!input.release(7, true) && !input.release(7, false), "canceling a Back press clears it");
        input.press(7, false);
        input.clear();
        check(!input.release(7, false), "a release from before the game paused is ignored");
        input.press(7, true);
        check(!input.release(7, false), "a repeat after resuming cannot start a new press");
        input.press(-1, false);
        check(input.release(-1, false), "a virtual keyboard can send a complete Back press");
    }

    public static void main(String[] args) throws Exception {
        physicalBack();
        var presentation = new LauncherPresentation();
        presentation.remember("Build failed", "The linker could not start.");
        check(presentation.takeMessage(false) == null, "a paused launcher keeps its result pending");
        presentation.resume();
        var shown = presentation.takeMessage(true);
        check(shown != null && shown.title.equals("Build failed") && shown.text.equals("The linker could not start."),
            "the resumed launcher receives the exact result");
        check(presentation.takeMessage(true) == null, "the revived dialog is only shown once");

        check(!presentation.beginLaunch(false), "a background launcher cannot open the game");
        check(presentation.beginLaunch(true) && !presentation.beginLaunch(true), "a double tap starts one game activity");
        presentation.remember("Exported", "Your save file is ready.");
        presentation.remember(null, null);
        check(presentation.takeMessage(true) == null, "a result cannot open over a launching game");
        presentation.resume();
        check(presentation.takeMessage(true).title.equals("Exported") && presentation.canLaunch(),
            "returning from the game delivers the pending result and re-enables Play");

        Path folder = Files.createTempDirectory("mkdd-restart");
        Path marker = Files.writeString(folder.resolve("restart-game"), "reset\n");
        try {
            var readyChecks = new AtomicInteger();
            check(!presentation.takeRestart(marker.toFile(), true, true, () -> { readyChecks.incrementAndGet(); return true; })
                    && Files.isRegularFile(marker), "a reset requested while busy remains pending");
            check(!presentation.takeRestart(marker.toFile(), false, false, () -> { readyChecks.incrementAndGet(); return true; })
                    && readyChecks.get() == 0 && Files.isRegularFile(marker), "a paused launcher never consumes a restart");
            check(!presentation.takeRestart(marker.toFile(), true, false, () -> false) && Files.isRegularFile(marker),
                "a reset waits for a playable game");
            check(presentation.takeRestart(marker.toFile(), true, false, () -> true) && Files.notExists(marker),
                "the next eligible launch consumes the restart marker");
            check(!presentation.takeRestart(marker.toFile(), true, false, () -> true), "a single marker cannot start twice");
        } finally {
            Files.deleteIfExists(marker);
            Files.delete(folder);
        }
        System.out.println("Android launcher presentation: " + checks + " checks passed");
    }
}
