package io.github.qilin1066.mkdd;

import java.io.ByteArrayInputStream;
import java.io.ByteArrayOutputStream;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.List;

// The Android app's troubleshooting log (Troubleshooting.java) on a desktop JVM.
public final class TroubleshootingTest {
    static int checks;
    static void check(boolean value, String message) {
        ++checks;
        if (!value) throw new AssertionError(message);
    }
    static byte[] ascii(String s) { return s.getBytes(StandardCharsets.US_ASCII); }

    public static void main(String[] args) throws Exception {
        Path dir = Files.createTempDirectory("qilin-troubleshooting");
        try {
            // The saved log: the summary, each file under its heading (a missing one says so), then the extra stream.
            Path game = dir.resolve("mkdd.log"), events = dir.resolve("app-events.log");
            Files.write(game, ascii("first line\nwatchdog: the game has drawn no new frame for 10 s\n"));
            ByteArrayOutputStream out = new ByteArrayOutputStream();
            Troubleshooting.write(out, "Summary\n", List.of(new Troubleshooting.Section("The game", game),
                new Troubleshooting.Section("Missing", dir.resolve("none.log"))), "logcat", new ByteArrayInputStream(ascii("E/SDL: x\n")));
            String text = out.toString(StandardCharsets.UTF_8);
            check(text.startsWith("Summary\n"), "the summary comes first");
            check(text.contains("===== The game (") && text.contains("watchdog: the game has drawn no new frame"), "a log is copied in");
            check(text.contains("===== Missing: none ====="), "a missing log says so");
            check(text.endsWith("===== logcat =====\nE/SDL: x\n"), "the extra stream comes last");

            // A long log: its end is kept, the part that says where it stopped.
            byte[] big = new byte[(int) Troubleshooting.SECTION_LIMIT + 1000];
            java.util.Arrays.fill(big, (byte) 'a');
            System.arraycopy(ascii("THE END\n"), 0, big, big.length - 8, 8);
            Files.write(game, big);
            out.reset();
            Troubleshooting.write(out, "", List.of(new Troubleshooting.Section("The game", game)), null, null);
            text = out.toString(StandardCharsets.UTF_8);
            check(text.contains(", the last " + Troubleshooting.SECTION_LIMIT + ")") && text.endsWith("THE END\n"), "a long log keeps its end");

            // Events: appended with the time, and kept below their limit, from a line's start.
            Troubleshooting.event(events, "the game starts");
            check(new String(Files.readAllBytes(events), StandardCharsets.UTF_8).matches("\\d{4}-\\d\\d-\\d\\d [0-9:.]+ the game starts\\n"),
                "an event has its time");
            StringBuilder many = new StringBuilder();
            while (many.length() <= Troubleshooting.EVENTS_LIMIT) many.append("line ").append(many.length()).append('\n');
            Files.write(events, ascii(many.toString()));
            Troubleshooting.event(events, "last");
            String kept = new String(Files.readAllBytes(events), StandardCharsets.UTF_8);
            check(Files.size(events) <= Troubleshooting.EVENTS_LIMIT / 2 + 100 && kept.startsWith("line ") && kept.endsWith(" last\n"),
                "a long events log drops its older half at a line's start");
            Troubleshooting.event(dir.resolve("no/such/folder/x.log"), "never throws");

            // Images by their first bytes, as the game reads them whatever the copy's name.
            byte[] iso = new byte[Troubleshooting.IMAGE_HEAD];
            System.arraycopy(ascii("GM4E01"), 0, iso, 0, 6);
            iso[0x1C] = (byte) 0xC2; iso[0x1D] = 0x33; iso[0x1E] = (byte) 0x9F; iso[0x1F] = 0x3D;
            check(Troubleshooting.imageKind(iso, iso.length).equals("GameCube ISO GM4E01 revision 0"), "a plain image");
            byte[] ciso = new byte[Troubleshooting.IMAGE_HEAD];
            System.arraycopy(ascii("CISO"), 0, ciso, 0, 4);
            System.arraycopy(iso, 0, ciso, 0x8000, 0x20);
            check(Troubleshooting.imageKind(ciso, ciso.length).equals("CISO holding GameCube ISO GM4E01 revision 0"), "a CISO image");
            check(Troubleshooting.imageKind(ciso, 100).equals("CISO, cut short"), "a short CISO image");
            check(Troubleshooting.imageKind(ascii("RVZ\u0001"), 4).equals("RVZ"), "an RVZ image");
            check(Troubleshooting.imageKind(new byte[] {1, (byte) 0xC0, 0x0B, (byte) 0xB1}, 4).equals("GCZ"), "a GCZ image");
            check(Troubleshooting.imageKind(new byte[64], 64).startsWith("not a GameCube disc"), "anything else");

            check(Troubleshooting.describe(new IllegalStateException("boom")).startsWith("java.lang.IllegalStateException: boom"),
                "an exception with its stack");

            // The launcher's messages. A failed step quotes the disc check's own message...
            String identify = "{\"ok\": false, \"code\": 3, \"title\": \"\", \"message\": \"This is Mario Kart: Double Dash!! for Japan (GM4J01 revision 0), \\\"x\\\" \\u00e9.\"}\n";
            check(Troubleshooting.failureDetail(ascii("Disc check\n" + identify))
                .equals("This is Mario Kart: Double Dash!! for Japan (GM4J01 revision 0), \"x\" \u00e9."), "a disc check's message, unescaped");
            // ...or the tool's last line, clipped.
            check(Troubleshooting.failureDetail(ascii("Native compilation\nerror: out of memory\n\n")).equals("error: out of memory"),
                "the last non-empty line");
            check(Troubleshooting.failureDetail(new byte[0]).isEmpty(), "nothing said");
            check(Troubleshooting.failureDetail(ascii("x".repeat(1000))).length() == 400, "a long line is clipped");
            String killed = Troubleshooting.stageFailure("Native compilation", 137, "");
            check(killed.contains("lack of memory") && killed.contains("Save troubleshooting log"), "a compiler killed by Android says why");
            String failed = Troubleshooting.stageFailure("Disc check", 3, "This is another game.");
            check(failed.startsWith("Disc check failed (exit code 3).") && failed.contains("\n\nThis is another game."), "a failure with its detail");
            // Errors are never an empty dialog, and a full disk says so.
            check(Troubleshooting.errorText(new NullPointerException()).equals("NullPointerException"), "an error without a message");
            check(Troubleshooting.errorText(new java.io.IOException("write failed: ENOSPC (No space left on device)")).contains("ran out of storage"),
                "no space left");
            // Free space before a copy: with room to spare, unknown sizes allowed.
            long mb = 1024 * 1024;
            check(Troubleshooting.spaceShortfall(1400 * mb, 4000 * mb) == null, "an image that fits");
            check(Troubleshooting.spaceShortfall(-1, 0) == null, "a size the picker didn't give");
            String shortfall = Troubleshooting.spaceShortfall(1400 * mb, 1500 * mb);
            check(shortfall != null && shortfall.contains("1656 MB") && shortfall.contains("1500 MB free"), "an image that doesn't fit");
            check(Troubleshooting.copyProgress(700 * mb, 1400 * mb).equals("Copying your game image… 700 of 1400 MB (50%)"), "progress with a size");
            check(Troubleshooting.copyProgress(8 * mb, -1).equals("Copying your game image… 8 MB"), "progress without one");
            // Vulkan: the version as text, and the launcher's line naming what the phone has.
            check(Troubleshooting.vulkanVersion((1 << 22) | (1 << 12) | 128).equals("1.1.128"), "a Vulkan version");
            check(Troubleshooting.vulkanMissing((1 << 22) | (1 << 12)).contains("Vulkan 1.1.0; the game needs Vulkan 1.3"), "an older driver named");
            check(Troubleshooting.vulkanMissing(0).contains("no Vulkan driver"), "no driver");
        } finally {
            try (var files = Files.walk(dir)) {
                files.sorted(java.util.Comparator.reverseOrder()).forEach(p -> p.toFile().delete());
            }
        }
        System.out.println("troubleshooting log: " + checks + " checks passed");
    }
}
