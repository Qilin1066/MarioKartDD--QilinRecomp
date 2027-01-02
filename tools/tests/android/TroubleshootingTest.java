package io.github.qilin1066.mkdd;

import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.List;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicBoolean;

// The Android app's troubleshooting log (Troubleshooting.java) on a desktop JVM.
public final class TroubleshootingTest {
    static int checks;
    static void check(boolean value, String message) {
        ++checks;
        if (!value) throw new AssertionError(message);
    }
    static byte[] ascii(String s) { return s.getBytes(StandardCharsets.US_ASCII); }

    static ProcessBuilder logcat(String scenario) {
        String java = Path.of(System.getProperty("java.home"), "bin", "java").toString();
        return new ProcessBuilder(java, "-cp", System.getProperty("java.class.path"), TroubleshootingTest.class.getName(), scenario);
    }

    private static void nativeBuild(Path directory) throws Exception {
        final var started = new CountDownLatch(1);
        final var canceled = new AtomicBoolean();
        long start = System.nanoTime();
        try {
            NativeBuildTools.runCompiles(2, List.of(() -> {
                started.countDown();
                try {
                    Thread.sleep(4000);
                } catch (InterruptedException e) {
                    canceled.set(true);
                    throw e;
                }
                return null;
            }, () -> {
                if (!started.await(1, TimeUnit.SECONDS)) throw new IOException("slow compiler never started");
                throw new IOException("second compiler failed");
            }), done -> {});
            throw new AssertionError("the compile group reported success");
        } catch (IOException e) {
            check(e.getMessage().equals("second compiler failed"), "a failed compiler reports its own exception");
        }
        check(canceled.get() && TimeUnit.NANOSECONDS.toMillis(System.nanoTime() - start) < 2500,
            "a failure is handled immediately and the earlier slow compiler is stopped before returning");

        final var attempted = new AtomicBoolean();
        Thread.currentThread().interrupt();
        try {
            NativeBuildTools.runCompiles(1, List.of(() -> { attempted.set(true); return null; }), done -> {});
            throw new AssertionError("interrupted build kept running");
        } catch (InterruptedException expected) {
            check(Thread.currentThread().isInterrupted() && !attempted.get(), "an interrupted build starts no compiler and keeps the interrupt");
        } finally {
            Thread.interrupted();
        }

        var progress = new ArrayList<Integer>();
        Thread coordinator = Thread.currentThread();
        NativeBuildTools.runCompiles(2, List.of(() -> null, () -> null, () -> null), done -> {
            check(Thread.currentThread() == coordinator, "only the coordinating thread reports completion");
            progress.add(done);
        });
        check(progress.equals(List.of(1, 2, 3)), "parallel compiles report progress in increasing order");

        Path missing = directory.resolve("missing output.o"), empty = directory.resolve("empty output.o");
        Files.createFile(empty);
        for (Path invalid : List.of(missing, empty, directory)) {
            try {
                NativeBuildTools.requireOutput(invalid, "native linker");
                throw new AssertionError("accepted invalid output " + invalid);
            } catch (IOException e) {
                check(e.getMessage().contains("native linker") && e.getMessage().contains(invalid.getFileName().toString()),
                    "invalid output is diagnosed as the producing tool's failure");
            }
        }
        Files.writeString(empty, "nonempty object");
        NativeBuildTools.requireOutput(empty, "native compiler");
    }

    public static void main(String[] args) throws Exception {
        if (args.length == 1) {
            switch (args[0]) {
                case "many":
                    System.out.print("a".repeat((int) Troubleshooting.SECTION_LIMIT + 1000));
                    System.err.println("logcat end");
                    return;
                case "stall":
                    System.out.println(ProcessHandle.current().pid());
                    System.out.println("partial capture");
                    System.out.flush();
                    Thread.sleep(60000);
                    throw new AssertionError("stalled child should have been stopped");
                case "error":
                    System.err.println("logcat failed");
                    System.exit(3);
                    return;
                default: throw new AssertionError(args[0]);
            }
        }
        Path dir = Files.createTempDirectory("qilin-troubleshooting");
        try {
            nativeBuild(dir);
            // The saved log: the summary and each file under its heading, including logcat last.
            Path game = dir.resolve("mkdd.log"), events = dir.resolve("app-events.log"), logcat = dir.resolve("logcat.txt");
            Files.write(game, ascii("first line\nwatchdog: the game has drawn no new frame for 10 s\n"));
            Files.write(logcat, ascii("E/SDL: x\n"));
            ByteArrayOutputStream out = new ByteArrayOutputStream();
            Troubleshooting.write(out, "Summary\n", List.of(new Troubleshooting.Section("The game", game),
                new Troubleshooting.Section("Missing", dir.resolve("none.log")), new Troubleshooting.Section("logcat", logcat)));
            String text = out.toString(StandardCharsets.UTF_8);
            check(text.startsWith("Summary\n"), "the summary comes first");
            check(text.contains("===== The game (") && text.contains("watchdog: the game has drawn no new frame"), "a log is copied in");
            check(text.contains("===== Missing: none ====="), "a missing log says so");
            check(text.endsWith("===== logcat (9 bytes) =====\nE/SDL: x\n"), "logcat comes last");

            check(Troubleshooting.captureLog(logcat("many"), logcat, 20000).isEmpty(), "large logcat output does not block the child");
            out.reset();
            Troubleshooting.write(out, "", List.of(new Troubleshooting.Section("logcat", logcat)));
            text = out.toString(StandardCharsets.UTF_8);
            check(out.size() < Troubleshooting.SECTION_LIMIT + 100 && text.endsWith("logcat end" + System.lineSeparator()),
                "logcat uses the same capped tail as other sections and captures stderr");
            check(Troubleshooting.captureLog(logcat("stall"), logcat, 6000).equals("timed out"), "stalled logcat reaches its deadline");
            List<String> partial = Files.readAllLines(logcat);
            check(partial.size() == 2 && partial.get(1).equals("partial capture"), "stalled logcat keeps the output already written");
            check(!ProcessHandle.of(Long.parseLong(partial.get(0))).map(ProcessHandle::isAlive).orElse(false),
                "a stalled logcat process is stopped");
            check(Troubleshooting.captureLog(logcat("error"), logcat, 20000).equals("exit code 3") &&
                Files.readString(logcat).contains("logcat failed"), "logcat reports a failed exit and retains stderr");

            Path combinedBuild = dir.resolve("device-build.log");
            var firstStage = new Troubleshooting.BuildStageLog(dir, combinedBuild, "First compile");
            var secondStage = new Troubleshooting.BuildStageLog(dir, combinedBuild, "Second compile");
            String firstOutput = "first compile line\n".repeat(1000) + "first compile failed\n";
            String secondOutput = "second compile line\n".repeat(1000) + "second compile failed\n";
            Files.writeString(firstStage.output, firstOutput);
            Files.writeString(secondStage.output, secondOutput);
            check(firstStage.detail().equals("first compile failed") && secondStage.detail().equals("second compile failed"),
                "overlapping build steps get their own failure detail");
            List<Troubleshooting.Section> unfinished = Troubleshooting.unfinishedBuildLogs(List.of(dir.resolve("no job"), dir));
            check(unfinished.size() == 2 && unfinished.stream().anyMatch(log -> log.file.equals(firstStage.output)),
                "logs from unfinished build steps remain available after an app restart");
            var appenders = java.util.concurrent.Executors.newFixedThreadPool(2);
            try {
                var first = appenders.submit(() -> { firstStage.close(); return null; });
                var second = appenders.submit(() -> { secondStage.close(); return null; });
                first.get(2, java.util.concurrent.TimeUnit.SECONDS);
                second.get(2, java.util.concurrent.TimeUnit.SECONDS);
            } finally {
                appenders.shutdownNow();
            }
            String buildLog = Files.readString(combinedBuild);
            String firstBlock = "\nFirst compile\n" + firstOutput, secondBlock = "\nSecond compile\n" + secondOutput;
            check(buildLog.equals(firstBlock + secondBlock) || buildLog.equals(secondBlock + firstBlock),
                "concurrently reported diagnostics remain one contiguous block per stage");
            check(!Files.exists(firstStage.output) && !Files.exists(secondStage.output), "published stage logs are removed");
            check(Troubleshooting.unfinishedBuildLogs(List.of(dir)).isEmpty(), "completed stages appear only in the combined log");

            // A long log: its end is kept, the part that says where it stopped.
            byte[] big = new byte[(int) Troubleshooting.SECTION_LIMIT + 1000];
            java.util.Arrays.fill(big, (byte) 'a');
            System.arraycopy(ascii("THE END\n"), 0, big, big.length - 8, 8);
            Files.write(game, big);
            out.reset();
            Troubleshooting.write(out, "", List.of(new Troubleshooting.Section("The game", game)));
            text = out.toString(StandardCharsets.UTF_8);
            check(text.contains(" bytes, the last " + Troubleshooting.SECTION_LIMIT + ")") && text.endsWith("THE END\n"), "a long log keeps its end");
            byte[] first = ascii("graphics driver: a phone's\n");
            System.arraycopy(first, 0, big, 0, first.length);
            Files.write(game, big);
            out.reset();
            Troubleshooting.write(out, "", List.of(new Troubleshooting.Section("The game", game)));
            text = out.toString(StandardCharsets.UTF_8);
            check(text.contains(", the first " + first.length + ", the last ") && text.contains("=====\ngraphics driver: a phone's\n[...]\na") && text.endsWith("THE END\n"),
                "and its start, where the phone and its graphics driver are named");
            Files.writeString(game, "\u00e9abc");
            check(new String(Troubleshooting.readEnd(game, 4), StandardCharsets.UTF_8).equals("abc"),
                "a capped diagnostic tail cannot begin inside a UTF-8 character");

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
            Files.writeString(events, "short line\n");
            Troubleshooting.keepEnd(events, 64);
            check(Files.readString(events).equals("short line\n"), "an already short log is untouched");
            Files.writeString(events, "first\nline\n");
            Troubleshooting.keepEnd(events, 5);
            check(Files.readString(events).equals("line\n"), "an exact line boundary keeps the full retained line");
            Files.writeString(events, "long event ".repeat(30) + "\u00e9last detail\n");
            Troubleshooting.keepEnd(events, 13);
            check(Files.readString(events).equals("last detail\n"), "rotation preserves a long line's useful tail and its UTF-8");
            Troubleshooting.event(dir.resolve("no/such/folder/x.log"), "never throws");

            // Images by their first bytes, as the game reads them whatever the copy's name.
            byte[] iso = new byte[Troubleshooting.IMAGE_HEAD];
            System.arraycopy(ascii("GM4E01"), 0, iso, 0, 6);
            iso[0x1C] = (byte) 0xC2; iso[0x1D] = 0x33; iso[0x1E] = (byte) 0x9F; iso[0x1F] = 0x3D;
            check(Troubleshooting.imageKind(iso, iso.length).equals("GameCube ISO GM4E01 revision 0"), "a plain image");
            check(Troubleshooting.wrongImage(iso, iso.length) == null, "the right game is copied");
            iso[3] = 'J';
            check(Troubleshooting.wrongImage(iso, iso.length).startsWith("This is another version"), "the Japanese game is refused before the copy");
            iso[0] = 'R';
            check(Troubleshooting.wrongImage(iso, iso.length).startsWith("This is another game"), "another game is refused before the copy");
            iso[0] = 'G'; iso[3] = 'E';
            byte[] rvz = new byte[Troubleshooting.IMAGE_HEAD];
            System.arraycopy(ascii("RVZ\u0001"), 0, rvz, 0, 4);
            System.arraycopy(ascii("GM4P01"), 0, rvz, 0x58, 6);
            check(Troubleshooting.wrongImage(rvz, rvz.length) == null, "a European RVZ is copied");
            rvz[0x58] = 'R';
            check(Troubleshooting.wrongImage(rvz, rvz.length) != null, "another game's RVZ is refused");
            byte[] gcz = new byte[Troubleshooting.IMAGE_HEAD];
            System.arraycopy(new byte[] {1, (byte) 0xC0, 0x0B, (byte) 0xB1}, 0, gcz, 0, 4);
            check(Troubleshooting.wrongImage(gcz, gcz.length) == null, "a GCZ's first bytes don't tell");
            check(Troubleshooting.wrongImage(new byte[Troubleshooting.IMAGE_HEAD], Troubleshooting.IMAGE_HEAD).contains("isn't a GameCube"), "a file of something else is refused");
            byte[] wii = new byte[Troubleshooting.IMAGE_HEAD];
            wii[0x18] = 0x5D; wii[0x19] = 0x1C; wii[0x1A] = (byte)0x9E; wii[0x1B] = (byte)0xA3;
            check(Troubleshooting.wrongImage(wii, wii.length).startsWith("This is another game"), "a Wii game is refused before the copy");
            byte[] ciso = new byte[Troubleshooting.IMAGE_HEAD];
            System.arraycopy(ascii("CISO"), 0, ciso, 0, 4);
            System.arraycopy(iso, 0, ciso, 0x8000, 0x20);
            ciso[5] = 1;
            ciso[8] = 1;
            check(Troubleshooting.imageKind(ciso, ciso.length).equals("CISO holding GameCube ISO GM4E01 revision 0"), "a CISO image");
            check(Troubleshooting.imageKind(ciso, 100).equals("CISO, cut short"), "a short CISO image");
            ciso[8] = 0;
            check(Troubleshooting.imageKind(ciso, ciso.length).equals("CISO with no first block"), "a stored later CISO block is not the header");
            ciso[8] = 2;
            check(Troubleshooting.imageKind(ciso, ciso.length).equals("CISO with an invalid block map"), "an invalid CISO map is diagnosed");
            ciso[8] = 1;
            ciso[5] = 0;
            check(Troubleshooting.imageKind(ciso, ciso.length).equals("CISO with an invalid block size"), "a zero block size is diagnosed");
            check(Troubleshooting.imageKind(ascii("RVZ\u0001"), 4).equals("RVZ"), "an RVZ image");
            check(Troubleshooting.imageKind(new byte[] {1, (byte) 0xC0, 0x0B, (byte) 0xB1}, 4).equals("GCZ"), "a GCZ image");
            check(Troubleshooting.imageKind(new byte[64], 64).startsWith("not a GameCube disc"), "anything else");

            check(Troubleshooting.describe(new IllegalStateException("boom")).startsWith("java.lang.IllegalStateException: boom"),
                "an exception with its stack");

            // The launcher's messages. A failed step quotes the disc check's own message...
            String identify = "{\"ok\": false, \"code\": 3, \"title\": \"\", \"message\": \"This is Mario Kart: Double Dash!! for Japan (GM4J01 revision 0), \\\"x\\\" \\u00e9.\"}\n";
            check(Troubleshooting.failureDetail(ascii("Disc check\n" + identify))
                .equals("This is Mario Kart: Double Dash!! for Japan (GM4J01 revision 0), \"x\" \u00e9."), "a disc check's message, unescaped");
            check(Troubleshooting.failureDetail(ascii("{\"message\":\"copy\\rfailed\"}")).equals("copy failed"),
                "compact JSON still displays the decoded tool message");
            // ...or the tool's last line, clipped.
            check(Troubleshooting.failureDetail(ascii("Native compilation\nerror: out of memory\n\n")).equals("error: out of memory"),
                "the last non-empty line");
            check(Troubleshooting.failureDetail(ascii("20%\r99%\rError.")).equals("Error."),
                "carriage-return progress does not obscure the final error");
            check(Troubleshooting.failureDetail(new byte[0]).isEmpty(), "nothing said");
            check(Troubleshooting.failureDetail(ascii("x".repeat(1000))).length() == 400, "a long line is clipped");
            String killed = Troubleshooting.stageFailure("Native compilation", 137, "");
            check(killed.contains("lack of memory") && killed.contains("Save troubleshooting log"), "a compiler killed by Android says why");
            String failed = Troubleshooting.stageFailure("Disc check", 3, "This is another game.");
            check(failed.startsWith("Disc check failed (exit code 3).") && failed.contains("\n\nThis is another game."), "a failure with its detail");
            // Errors are never an empty dialog, and a full disk says so.
            check(Troubleshooting.errorText(new NullPointerException()).equals("NullPointerException"), "an error without a message");
            check(Troubleshooting.errorText(new java.io.IOException(Troubleshooting.stageFailure("Native linker", 1, "ld.lld: error: failed to write output: No space left on device"))).contains("ran out of storage")
                && !Troubleshooting.outOfSpace("undefined symbol") && !Troubleshooting.outOfSpace(null), "a full disk said by a tool");
            check(Troubleshooting.errorText(new java.io.IOException("write failed: ENOSPC (No space left on device)")).contains("ran out of storage"),
                "no space left");
            // Free space before a copy: with room to spare, unknown sizes allowed.
            long mb = 1024 * 1024;
            check(Troubleshooting.spaceShortfall(1400 * mb, 4000 * mb) == null, "an image that fits");
            check(Troubleshooting.spaceShortfall(-1, 0) == null, "a size the picker didn't give");
            String shortfall = Troubleshooting.spaceShortfall(1400 * mb, 1500 * mb);
            check(shortfall != null && shortfall.contains("1656 MB") && shortfall.contains("1500 MB free"), "an image that doesn't fit");
            check(Troubleshooting.spaceShortfall(Long.MAX_VALUE, Long.MAX_VALUE) != null,
                "adding the storage reserve cannot wrap to an image that fits");
            check(Troubleshooting.megabytes(Long.MAX_VALUE) == 1L << 43, "round up a large file size without integer overflow");
            check(Troubleshooting.copyProgress(Long.MAX_VALUE / 2, Long.MAX_VALUE).endsWith("(50%)"),
                "large byte counts cannot overflow the copy percentage");
            check(Troubleshooting.copyProgress(700 * mb, 1400 * mb).equals("Copying your game image… 700 of 1400 MB (50%)"), "progress with a size");
            check(Troubleshooting.copyProgress(8 * mb, -1).equals("Copying your game image… 8 MB"), "progress without one");
            // Free space before a build: the kit's room only while it isn't unpacked.
            check(Troubleshooting.buildSpaceShortfall(false, 1000 * mb, 0) == null, "a build that fits");
            check(Troubleshooting.buildSpaceShortfall(true, 450 * mb, 0) == null, "a build with its kit unpacked already");
            check(Troubleshooting.buildSpaceShortfall(true, -1, 0) == null, "free space unknown");
            check(Troubleshooting.buildSpaceShortfall(true, 350 * mb, 0) != null && Troubleshooting.buildSpaceShortfall(true, 350 * mb, 150 * mb) == null,
                "what is compiled already takes no more room");
            check(Troubleshooting.buildSpaceShortfall(true, 200 * mb, 900 * mb) != null, "the game and its library always do");
            String build = Troubleshooting.buildSpaceShortfall(false, 450 * mb, 0);
            check(build != null && build.contains("608 MB") && build.contains("450 MB free") && build.contains("Build game"), "a build that doesn't fit: " + build);
            check("qilin/rt/cpu.hpp".equals(Troubleshooting.includedHeader("#include \"qilin/rt/cpu.hpp\"")) &&
                Troubleshooting.includedHeader("#include <vector>") == null && Troubleshooting.includedHeader("#include \"../x.hpp\"") == null &&
                Troubleshooting.includedHeader("namespace qilin {") == null, "a file's first header");
            check("a.hpp".equals(Troubleshooting.sharedHeader(java.util.Arrays.asList("b.hpp", "a.hpp", null, "a.hpp", "b.hpp", "a.hpp"))) &&
                Troubleshooting.sharedHeader(java.util.Arrays.asList("a.hpp", "a.hpp", null)) == null, "the header worth reading once");
            check(Troubleshooting.compileProgress(3, 96, 0, 4).equals("Compiling the game: 3 of 96 files, 4 at a time…"), "compile progress");
            check(Troubleshooting.compileProgress(50, 96, 40, 1).equals("Compiling the game: 50 of 96 files (40 kept from last time)…"), "compile progress, resumed");
            check(Troubleshooting.compileProgress(96, 96, 0, 4).equals("Compiling the game: 96 of 96 files…"), "compile progress, done");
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
