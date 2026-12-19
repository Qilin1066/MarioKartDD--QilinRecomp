package io.github.qilin1066.mkdd;

import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.io.PrintWriter;
import java.io.RandomAccessFile;
import java.io.StringWriter;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.StandardOpenOption;
import java.security.MessageDigest;
import java.security.NoSuchAlgorithmException;
import java.text.SimpleDateFormat;
import java.util.Date;
import java.util.List;
import java.util.Locale;

// The app's troubleshooting log: what "Save troubleshooting log" writes, and the app's own
// events (app-events.log: start-up errors, uncaught exceptions) that the game's log can't hold.
// Plain Java, no Android classes: tools/tests/android/TroubleshootingTest.java runs it on a
// desktop JVM.
final class Troubleshooting {
    private Troubleshooting() {}

    static final long EVENTS_LIMIT = 256 * 1024;   // app-events.log: past this, its older half goes
    static final long SECTION_LIMIT = 768 * 1024;  // of each log in the saved one: its end, where a hang or crash is

    static final class Section {
        final String title;
        final Path file;
        Section(String title, Path file) { this.title = title; this.file = file; }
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

    // The last `keep` bytes of a file, from the start of a line.
    static void keepEnd(Path file, long keep) throws IOException {
        byte[] end = readEnd(file, keep);
        int from = 0;
        while (from < end.length && end[from] != '\n') ++from;
        Files.write(file, java.util.Arrays.copyOfRange(end, Math.min(end.length, from + 1), end.length));
    }

    static byte[] readEnd(Path file, long limit) throws IOException {
        try (RandomAccessFile in = new RandomAccessFile(file.toFile(), "r")) {
            long size = in.length(), from = Math.max(0, size - limit);
            byte[] data = new byte[(int) (size - from)];
            in.seek(from);
            in.readFully(data);
            return data;
        }
    }

    // The saved log: the summary, then each file (its end, past SECTION_LIMIT), then what
    // `extra` gives (the app's own logcat), each under a heading. A file that isn't there says so.
    static void write(OutputStream out, String summary, List<Section> sections, String extraTitle, InputStream extra)
            throws IOException {
        out.write(summary.getBytes(StandardCharsets.UTF_8));
        for (Section s : sections) {
            StringBuilder head = new StringBuilder("\n===== ").append(s.title);
            byte[] body = null;
            if (!Files.isRegularFile(s.file)) {
                head.append(": none");
            } else {
                long size = Files.size(s.file);
                body = readEnd(s.file, SECTION_LIMIT);
                head.append(" (").append(size).append(" bytes");
                if (body.length < size) head.append(", the last ").append(body.length);
                head.append(")");
            }
            out.write(head.append(" =====\n").toString().getBytes(StandardCharsets.UTF_8));
            if (body != null) out.write(body);
        }
        if (extra != null) {
            out.write(("\n===== " + extraTitle + " =====\n").getBytes(StandardCharsets.UTF_8));
            byte[] buffer = new byte[65536];
            for (int n; (n = extra.read(buffer)) != -1;) out.write(buffer, 0, n);
        }
    }

    // ---- messages for the player (the launcher's dialogs and status line)

    // An error's own words, never an empty dialog: its message, or its kind when it has none.
    static String errorText(Throwable error) {
        String text = error.getMessage();
        if (text != null && !text.trim().isEmpty()) {
            // Android's file errors read "write failed: ENOSPC (No space left on device)".
            if (text.contains("ENOSPC")) return "This phone ran out of storage space. Free some space, then try again.";
            return text.trim();
        }
        return error.getClass().getSimpleName();
    }

    // What a tool said about its failure, from its output: a disc check's "message" (qilin
    // identify --json), or else its last non-empty line. At most 400 characters; "" if nothing.
    static String failureDetail(byte[] output) {
        String text = new String(output, StandardCharsets.UTF_8);
        int key = text.lastIndexOf("\"message\": \"");
        if (key >= 0) {
            StringBuilder message = new StringBuilder();
            for (int i = key + 12; i < text.length(); ++i) {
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
                    message.append(e == 'n' ? ' ' : e == 't' ? ' ' : e);
                } else {
                    message.append(c);
                }
            }
        }
        String[] lines = text.split("\r?\n");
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
    static String stageFailure(String stage, int code, String detail) {
        String text;
        if (code == 137 || code == 9 || code == -9)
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
        if (size < 0 || size + SPARE <= free) return null;
        return "Copying this image needs about " + megabytes(size + SPARE) + " MB of free storage; this phone has "
            + megabytes(free) + " MB free. Free some space, then choose the image again.";
    }

    // The room a build takes in the app's own storage: the compiler kit unpacked (146 MB from
    // device-kit.zip, measured) when it isn't already, and the job (the game's recompiled source,
    // about 60 MB; its compiled files, kept until the build ends so an interrupted build goes on
    // where it stopped; the linked game), with room to spare. Null when `free` has it (or is
    // unknown, negative), else the message that says what is needed.
    static final long BUILD_KIT = 160L * 1024 * 1024, BUILD_JOB = 448L * 1024 * 1024;
    static String buildSpaceShortfall(boolean kitUnpacked, long free) {
        long needed = BUILD_JOB + (kitUnpacked ? 0 : BUILD_KIT);
        if (free < 0 || needed <= free) return null;
        return "Building the game needs about " + megabytes(needed) + " MB of free storage; this phone has "
            + megabytes(free) + " MB free. Free some space, then tap Build game again.";
    }

    // How many of the game's files the device build compiles at once: half the cores (the rest for
    // the system), at most four, and only as many as fit in the memory free above the system's
    // low-memory line with 512 MB to spare, 1.2 GB each; at least one, at most the files there are.
    static int compileWorkers(long availableMemory, long lowMemoryLine, int cores, int files) {
        long perCompile = 1200L << 20;
        long byMemory = (availableMemory - lowMemoryLine - (512L << 20)) / perCompile;
        long workers = Math.min(Math.min(byMemory, cores / 2), Math.min(4, files));
        return (int) Math.max(1, workers);
    }

    // The name a compiled file is kept under by an interrupted build (DeviceBuild.compileAndLink):
    // SHA-256 of its source, how it is compiled and the app that compiled it (another APK's kit,
    // another name), so only the same compile of the same source is ever taken from it.
    static final class ObjectNames {
        private static final String HEX = "0123456789abcdef";
        private final MessageDigest digest;
        private final byte[] recipe;
        private final byte[] buffer = new byte[64 * 1024];

        ObjectNames(List<String> compile, String kit) {
            try {
                digest = MessageDigest.getInstance("SHA-256");
            } catch (NoSuchAlgorithmException e) {
                throw new IllegalStateException(e);
            }
            recipe = (String.join("\0", compile) + "\0" + kit).getBytes(StandardCharsets.UTF_8);
        }

        String name(Path source) throws IOException {
            digest.reset();
            try (InputStream in = Files.newInputStream(source)) {
                for (int read; (read = in.read(buffer)) != -1;) digest.update(buffer, 0, read);
            }
            digest.update(recipe);
            byte[] hash = digest.digest();
            StringBuilder name = new StringBuilder(hash.length * 2 + 2);
            for (byte b : hash) {
                name.append(HEX.charAt((b & 0xff) >>> 4));
                name.append(HEX.charAt(b & 15));
            }
            return name.append(".o").toString();
        }
    }

    // The build's progress line while compiling: `reused` of them compiled by a build that was
    // interrupted (kept, not compiled again).
    static String compileProgress(int done, int files, int reused, int workers) {
        String text = "Compiling the game: " + done + " of " + files + " files";
        if (reused > 0) text += " (" + reused + " kept from the last try)";
        return text + (done < files && workers > 1 ? ", " + workers + " at a time…" : "…");
    }

    static long megabytes(long bytes) { return (bytes + 1024 * 1024 - 1) / (1024 * 1024); }

    // The copy's progress line: with the whole size when the picker said it.
    static String copyProgress(long copied, long size) {
        long mb = copied / (1024 * 1024);
        if (size <= 0) return "Copying your game image… " + mb + " MB";
        return "Copying your game image… " + mb + " of " + megabytes(size) + " MB (" + Math.min(100, copied * 100 / size) + "%)";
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
            // The disc's own first block follows the 0x8000-byte header (when the first block is stored).
            if (length < IMAGE_HEAD) return "CISO, cut short";
            return "CISO holding " + imageKind(java.util.Arrays.copyOfRange(head, 0x8000, IMAGE_HEAD), 0x20);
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
}
