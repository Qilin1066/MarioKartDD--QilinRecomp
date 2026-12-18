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
        } finally {
            try (var files = Files.walk(dir)) {
                files.sorted(java.util.Comparator.reverseOrder()).forEach(p -> p.toFile().delete());
            }
        }
        System.out.println("troubleshooting log: " + checks + " checks passed");
    }
}
