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
