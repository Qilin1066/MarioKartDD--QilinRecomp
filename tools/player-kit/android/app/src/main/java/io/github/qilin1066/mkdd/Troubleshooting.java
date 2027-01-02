package io.github.qilin1066.mkdd;

import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.io.PrintWriter;
import java.io.RandomAccessFile;
import java.io.StringWriter;
import java.nio.charset.StandardCharsets;
import java.nio.file.DirectoryStream;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.StandardOpenOption;
import java.text.SimpleDateFormat;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Date;
import java.util.List;
import java.util.Locale;
import java.util.concurrent.TimeUnit;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

// The app's troubleshooting log: what "Save troubleshooting log" writes, and the app's own
// events (app-events.log: start-up errors, uncaught exceptions) that the game's log can't hold.
// Plain Java, no Android classes: tools/tests/android/TroubleshootingTest.java runs it on a
// desktop JVM.
final class Troubleshooting {
    private Troubleshooting() {}

    static final long EVENTS_LIMIT = 256 * 1024;   // app-events.log: past this, its older half goes
    static final int SECTION_HEAD = 64 * 1024;     // and its start, where the game says what phone and graphics driver it has
    static final long SECTION_LIMIT = 768 * 1024;  // of each log in the saved one: its end, where a hang or crash is

    static final class Section {
        final String title;
        final Path file;
        Section(String title, Path file) { this.title = title; this.file = file; }
    }

    // Parallel compilers have separate diagnostics. Append each completed
    // stage together so another compiler cannot change its failure message.
    static final class BuildStageLog implements AutoCloseable {
        private static final Object APPEND_LOCK = new Object();
        private final Path combined;
        private final String stage;
        final Path output;

        BuildStageLog(Path directory, Path combined, String stage) throws IOException {
            this.combined = combined;
            this.stage = stage;
            output = Files.createTempFile(directory, "tool-output-", ".log");
        }

        String detail() {
            try {
                return failureDetail(readEnd(output, 64 * 1024));
            } catch (IOException e) {
                return "";
            }
        }

        @Override public void close() throws IOException {
            try {
                synchronized (APPEND_LOCK) {
                    try (OutputStream log = Files.newOutputStream(combined, StandardOpenOption.CREATE, StandardOpenOption.APPEND)) {
                        log.write(("\n" + stage + "\n").getBytes(StandardCharsets.UTF_8));
                        Files.copy(output, log);
                    }
                }
            } finally {
                Files.deleteIfExists(output);
            }
        }
    }

    // If Android ended the process during a build, the current tools' logs
    // may still be in the job folders and have not reached the combined log.
    static List<Section> unfinishedBuildLogs(List<Path> directories) {
        List<Section> found = new ArrayList<>();
        for (Path directory : directories) {
            try (DirectoryStream<Path> entries = Files.newDirectoryStream(directory, "tool-output-*.log")) {
                for (Path entry : entries) {
                    if (!Files.isRegularFile(entry)) continue;
                    found.add(new Section("Unfinished build tool (" + directory.getFileName() + ")", entry));
                    if (found.size() == 8) return found;
                }
            } catch (IOException ignored) {}
        }
        return found;
    }

    private static String now() {
        return new SimpleDateFormat("yyyy-MM-dd HH:mm:ss.SSS", Locale.ROOT).format(new Date());
    }

    // One line (or a stack trace) for app-events.log, with the time. Never throws: a log that
    // can't be written mustn't become the error.
    static void event(Path log, String text) {
        try {
            if (Files.isRegularFile(log) && Files.size(log) > EVENTS_LIMIT) keepEnd(log, EVENTS_LIMIT / 2);
            Files.write(log, (now() + " " + text + "\n").getBytes(StandardCharsets.UTF_8),
                StandardOpenOption.CREATE, StandardOpenOption.APPEND);
        } catch (IOException | RuntimeException ignored) {}
    }

    static String describe(Throwable error) {
        StringWriter text = new StringWriter();
        error.printStackTrace(new PrintWriter(text));
        return text.toString().trim();
    }

    // The last `keep` bytes of a file, from the start of a line when possible.
    static void keepEnd(Path file, long keep) throws IOException {
        if (Files.size(file) <= keep) return;
        byte[] end = readEnd(file, keep + 1, false);
        if (end.length <= keep) return;
        int from = 1;
        if (end[0] != '\n') {
            int newline = from;
            while (newline < end.length && end[newline] != '\n') ++newline;
            if (newline + 1 < end.length) {
                from = newline + 1;
            } else {
                // A single long line can hold the only useful details.
                from = utf8Boundary(end, from);
            }
        }
        Files.write(file, Arrays.copyOfRange(end, from, end.length));
    }

    private static int utf8Boundary(byte[] text, int from) {
        while (from < text.length && (text[from] & 0xc0) == 0x80) ++from;
        return from;
    }

    static byte[] readEnd(Path file, long limit) throws IOException {
        return readEnd(file, limit, true);
    }

    private static byte[] readEnd(Path file, long limit, boolean alignUtf8) throws IOException {
        try (RandomAccessFile in = new RandomAccessFile(file.toFile(), "r")) {
            long size = in.length(), from = Math.max(0, size - limit);
            byte[] data = new byte[(int) (size - from)];
            in.seek(from);
            in.readFully(data);
            int first = alignUtf8 && from > 0 ? utf8Boundary(data, 0) : 0;
            return first == 0 ? data : Arrays.copyOfRange(data, first, data.length);
        }
    }

    // A file avoids waiting for EOF from an unresponsive logcat pipe. Keep
    // any output it wrote before its time limit, just as for other logs.
    static String captureLog(ProcessBuilder command, Path log, long timeoutMillis) throws IOException, InterruptedException {
        Process process = command.redirectErrorStream(true).redirectOutput(log.toFile()).start();
        try {
            if (!process.waitFor(timeoutMillis, TimeUnit.MILLISECONDS)) {
                process.destroyForcibly().waitFor(250, TimeUnit.MILLISECONDS);
                return "timed out";
            }
            int code = process.exitValue();
            return code == 0 ? "" : "exit code " + code;
        } finally {
            if (process.isAlive()) process.destroyForcibly();
        }
    }

    private static byte[] readStart(Path file, int limit) throws IOException {
        try (RandomAccessFile in = new RandomAccessFile(file.toFile(), "r")) {
            byte[] data = new byte[(int) Math.min(in.length(), limit)];
            in.readFully(data);
            int end = data.length;
            while (end > 0 && data[end - 1] != '\n') --end;  // (whole lines)
            return end == 0 ? new byte[0] : Arrays.copyOf(data, end);
        }
    }

    // The saved log: the summary, then each file (its start and its end, past SECTION_LIMIT)
    // under its heading. A file that isn't there says so.
    static void write(OutputStream out, String summary, List<Section> sections) throws IOException {
        out.write(summary.getBytes(StandardCharsets.UTF_8));
        for (Section s : sections) {
            StringBuilder head = new StringBuilder("\n===== ").append(s.title);
            byte[] body = null, start = null;
            if (!Files.isRegularFile(s.file)) {
                head.append(": none");
            } else {
                long size = Files.size(s.file);
                body = readEnd(s.file, SECTION_LIMIT);
                head.append(" (").append(size).append(" bytes");
                if (body.length < size) {
                    start = readStart(s.file, (int) Math.min(SECTION_HEAD, size - body.length));
                    if (start.length > 0) head.append(", the first ").append(start.length);
                    head.append(", the last ").append(body.length);
                }
                head.append(")");
            }
            out.write(head.append(" =====\n").toString().getBytes(StandardCharsets.UTF_8));
            if (start != null && start.length > 0) {
                out.write(start);
                out.write("[...]\n".getBytes(StandardCharsets.UTF_8));
            }
            if (body != null) out.write(body);
        }
    }

    // ---- messages for the player (the launcher's dialogs and status line)

    // An error's own words, never an empty dialog: its message, or its kind when it has none.
    static boolean outOfSpace(String text) {
        return text != null && (text.contains("ENOSPC") || text.contains("No space left on device"));
    }
    static String errorText(Throwable error) {
        if (LostSource.is(error)) return LostSource.TEXT;
        String text = error.getMessage();
        if (text != null && !text.trim().isEmpty()) {
            // Android's file errors read "write failed: ENOSPC (No space left on device)".
            // (A tool's own: "No space left on device", LLVM's among them.)
            if (outOfSpace(text)) return "This phone ran out of storage space. Free some space, then try again.";
            return text.trim();
        }
        return error.getClass().getSimpleName();
    }

    private static final Pattern MESSAGE_VALUE = Pattern.compile("\"message\"\\s*:\\s*\"");

    // What a tool said about its failure, from its output: a disc check's "message" (qilin
    // identify --json), or else its last non-empty line. At most 400 characters; "" if nothing.
    static String failureDetail(byte[] output) {
        String text = new String(output, StandardCharsets.UTF_8);
        Matcher fields = MESSAGE_VALUE.matcher(text);
        int start = -1;
        while (fields.find()) start = fields.end();
        if (start >= 0) {
            StringBuilder message = new StringBuilder();
            for (int i = start; i < text.length(); ++i) {
                char c = text.charAt(i);
                if (c == '"') return clip(message.toString());
                if (c == '\\' && i + 1 < text.length()) {
                    char e = text.charAt(++i);
                    if (e == 'u' && i + 4 < text.length()) {
                        try {
                            message.append((char) Integer.parseInt(text.substring(i + 1, i + 5), 16));
                            i += 4;
                            continue;
                        } catch (NumberFormatException ignored) {}
                    }
                    message.append(e == 'n' || e == 'r' || e == 't' ? ' ' : e);
                } else {
                    message.append(c);
                }
            }
        }
        String[] lines = text.split("\\R");
        for (int i = lines.length - 1; i >= 0; --i)
            if (!lines[i].trim().isEmpty()) return clip(lines[i].trim());
        return "";
    }

    private static String clip(String text) {
        return text.length() <= 400 ? text : text.substring(0, 397) + "...";
    }

    // A build step that ended with `code` (Process.exitValue), with what it said. A tool ended by
    // a signal (128 + its number: Android's low-memory killer sends SIGKILL, 9) says why it most
    // likely stopped, rather than a bare number.
    // Ended by signal 9: Android's low-memory killer, most likely.
    static boolean killedForMemory(int code) { return code == 137 || code == 9 || code == -9; }

    static String stageFailure(String stage, int code, String detail) {
        String text;
        if (killedForMemory(code))
            text = stage + " was stopped by Android, most likely for lack of memory. Close other apps, then try again.";
        else if (code > 128 && code < 160)
            text = stage + " stopped on signal " + (code - 128) + ".";
        else
            text = stage + " failed (exit code " + code + ").";
        if (detail != null && !detail.isEmpty()) text += "\n\n" + detail;
        return text + "\n\nTap Save troubleshooting log for the whole log.";
    }

    // Whether a copy of `size` bytes fits in `free` (with room to spare for the build), or the
    // message that says what is needed; null when it fits or the size is unknown (negative).
    static final long SPARE = 256L * 1024 * 1024;
    static String spaceShortfall(long size, long free) {
        if (size < 0 || (size <= free && free - size >= SPARE)) return null;
        long required = size > Long.MAX_VALUE - SPARE ? Long.MAX_VALUE : size + SPARE;
        return "Copying this image needs about " + megabytes(required) + " MB of free storage; this phone has "
            + megabytes(free) + " MB free. Free some space, then choose the image again.";
    }

    // The room a build takes in the app's own storage: the compiler kit unpacked (146 MB from
    // device-kit.zip, measured) when it isn't already, and the job (the game's recompiled source,
    // about 60 MB; its compiled files, kept until the build ends so an interrupted build goes on
    // where it stopped; the linked game), with room to spare. Null when `free` has it (or is
    // unknown, negative), else the message that says what is needed.
    static final long BUILD_KIT = 160L * 1024 * 1024, BUILD_JOB = 448L * 1024 * 1024;
    static String buildSpaceShortfall(boolean kitUnpacked, long free, long compiled) {
        long needed = Math.max(BUILD_JOB / 2, BUILD_JOB - compiled) + (kitUnpacked ? 0 : BUILD_KIT);
        if (free < 0 || needed <= free) return null;
        return "Building the game needs about " + megabytes(needed) + " MB of free storage; this phone has "
            + megabytes(free) + " MB free. Free some space, then tap Build game again.";
    }

    // #include "x.hpp" -> x.hpp; any other line, or a header outside the kit's folders: null.
    static String includedHeader(String line) {
        String text = line.trim();
        if (!text.startsWith("#include \"") || !text.endsWith("\"") || text.length() < 12) return null;
        String name = text.substring(10, text.length() - 1);
        return name.indexOf('"') >= 0 || name.startsWith("/") || name.contains("..") ? null : name;
    }

    // The header most of the files begin with, where at least three do (one more compile must pay); else null.
    static String sharedHeader(List<String> begins) {
        java.util.Map<String, Integer> times = new java.util.TreeMap<>();
        String most = null;
        for (String name : begins)
            if (name != null && times.merge(name, 1, Integer::sum) > (most == null ? 2 : times.get(most))) most = name;
        return most;
    }

    // The build's progress line while compiling: `reused` of them compiled by an earlier
    // build (kept, not compiled again).
    static String compileProgress(int done, int files, int reused, int workers) {
        String text = "Compiling the game: " + done + " of " + files + " files";
        if (reused > 0) text += " (" + reused + " kept from last time)";
        return text + (done < files && workers > 1 ? ", " + workers + " at a time…" : "…");
    }

    static long megabytes(long bytes) {
        long mib = 1024 * 1024;
        return bytes <= 0 ? 0 : 1 + (bytes - 1) / mib;
    }

    // The copy's progress line: with the whole size when the picker said it.
    static String copyProgress(long copied, long size) {
        long mb = copied / (1024 * 1024);
        if (size <= 0) return "Copying your game image… " + mb + " MB";
        int percent = copied >= size ? 100 : Math.min(99, (int) (copied * 100.0 / size));
        return "Copying your game image… " + mb + " of " + megabytes(size) + " MB (" + percent + "%)";
    }

    // A Vulkan version as Android's FEATURE_VULKAN_HARDWARE_VERSION gives it (VK_MAKE_API_VERSION's
    // bits), as text; "none" for 0.
    static String vulkanVersion(int version) {
        return version == 0 ? "none" : (version >>> 22) + "." + ((version >>> 12) & 0x3ff) + "." + (version & 0xfff);
    }

    // The launcher's line on a phone without Vulkan 1.3, naming what it has.
    static String vulkanMissing(int version) {
        return version == 0 ? "This phone has no Vulkan driver; the game needs Vulkan 1.3."
            : "This phone's graphics driver offers Vulkan " + vulkanVersion(version) + "; the game needs Vulkan 1.3. A system update may bring a newer driver.";
    }

    // What a disc image is by its first bytes, as the game reads it (qilin-disc): the copy is
    // always named disc.iso, whatever it holds.
    // `head`: the image's first IMAGE_HEAD bytes (fewer for a smaller file).
    static final int IMAGE_HEAD = 0x8020;

    static String imageKind(byte[] head, int length) {
        if (length >= 4 && head[0] == 'C' && head[1] == 'I' && head[2] == 'S' && head[3] == 'O') {
            // Only stored blocks occupy bytes after the CISO header.
            if (length < IMAGE_HEAD) return "CISO, cut short";
            long blockSize = (head[4] & 0xffL) | ((head[5] & 0xffL) << 8) |
                             ((head[6] & 0xffL) << 16) | ((head[7] & 0xffL) << 24);
            if (blockSize == 0 || blockSize > (1L << 30)) return "CISO with an invalid block size";
            int bootBlocks = (int) ((0x20 + blockSize - 1) / blockSize);
            for (int i = 0; i < bootBlocks; ++i) {
                if (head[8 + i] == 0) return i == 0 ? "CISO with no first block" : "CISO with a missing boot header block";
                if (head[8 + i] != 1) return "CISO with an invalid block map";
            }
            return "CISO holding " + imageKind(Arrays.copyOfRange(head, 0x8000, IMAGE_HEAD), 0x20);
        }
        if (length >= 4 && head[0] == 'R' && head[1] == 'V' && head[2] == 'Z' && head[3] == 1) return "RVZ";
        if (length >= 4 && head[0] == 'W' && head[1] == 'I' && head[2] == 'A' && head[3] == 1) return "WIA";
        if (length >= 4 && (head[0] & 0xff) == 0x01 && (head[1] & 0xff) == 0xC0 && (head[2] & 0xff) == 0x0B && (head[3] & 0xff) == 0xB1)
            return "GCZ";
        if (length >= 0x20 && (head[0x1C] & 0xff) == 0xC2 && (head[0x1D] & 0xff) == 0x33 && (head[0x1E] & 0xff) == 0x9F
            && (head[0x1F] & 0xff) == 0x3D)
            return "GameCube ISO " + new String(head, 0, 6, StandardCharsets.US_ASCII) + " revision " + (head[7] & 0xff);
        return "not a GameCube disc image this app reads";
    }

    // Why the image that begins with `head` can't be this game (null: it can, or its first bytes don't tell): said
    // before a gigabyte and a half is copied, not after.
    static String wrongImage(byte[] head, int length) {
        final String kAnother = "This is another game's image. Choose Mario Kart: Double Dash!!, USA or Europe.";
        if (length < IMAGE_HEAD) return null;  // (the full check speaks for so small a file)
        // A Wii disc as it is, too (0x5D1C9EA3 in its header).
        if ((head[0x18] & 0xff) == 0x5D && (head[0x19] & 0xff) == 0x1C && (head[0x1A] & 0xff) == 0x9E && (head[0x1B] & 0xff) == 0xA3) return kAnother;
        String kind = imageKind(head, length);
        int id = kind.startsWith("GameCube ISO") ? 0 : kind.startsWith("CISO holding GameCube ISO") ? 0x8000
            : kind.equals("RVZ") || kind.equals("WIA") ? 0x58 : -1;  // (WIA and RVZ keep the disc's own header in theirs)
        if (id < 0)
            return kind.startsWith("not a") ? "This file isn't a GameCube disc image. A zip or 7z must be unpacked first." : null;
        String game = new String(head, id, 6, StandardCharsets.US_ASCII);
        if (game.equals("GM4E01") || game.equals("GM4P01")) return null;
        return game.startsWith("GM4") ? "This is another version of the game. Choose the USA (GM4E01) or European (GM4P01) one."
            : kAnother;
    }
}
