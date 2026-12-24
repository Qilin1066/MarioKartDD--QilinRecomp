package io.github.qilin1066.mkdd;

import java.io.File;
import java.io.FileInputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.file.Files;
import java.nio.file.LinkOption;
import java.util.Arrays;
import java.util.zip.ZipEntry;
import java.util.zip.ZipOutputStream;

// "Export saves": the game's data folder (qilin/mkdd: the memory cards' .gci files, the previous
// saves, mkdd.ini) in one zip the player keeps where they like. The app's own storage is private
// (no backup, no file manager) and goes with the app when it is uninstalled. Left out: logs, the
// pipeline cache (made again by itself), bug-report captures, what an import replaced and texture packs (large, and the
// player's own copies elsewhere). Plain Java: tools/tests/android/SaveExportTest.java runs it on a
// desktop JVM.
final class SaveExport {
    private SaveExport() {}

    // Writes the zip; returns how many files it holds (0: nothing to export).
    static int write(File data, String prefix, OutputStream out) throws IOException {
        try (ZipOutputStream zip = new ZipOutputStream(out)) {
            int files = add(data, prefix, zip, new byte[65536]);
            if (files == 0) {  // (a zip with no entry is refused by some readers: a note instead)
                zip.putNextEntry(new ZipEntry(prefix + "NO-SAVES-YET.txt"));
                zip.write("The game hasn't saved anything yet.\n".getBytes(java.nio.charset.StandardCharsets.UTF_8));
                zip.closeEntry();
            }
            return files;
        }
    }

    static boolean kept(String name, boolean directory) {
        if (directory) return !name.equals("captures") && !name.equals("textures") && !name.equals(SaveImport.BEFORE);
        return !name.endsWith(".log") && !name.startsWith("pipelines.") && !name.equals("mkdd.lock");
    }

    private static int add(File folder, String prefix, ZipOutputStream out, byte[] buffer) throws IOException {
        File[] entries = folder.listFiles();
        if (entries == null) {
            if (Files.notExists(folder.toPath(), LinkOption.NOFOLLOW_LINKS)) return 0;
            throw new IOException("Cannot list save folder: " + folder);
        }
        Arrays.sort(entries, java.util.Comparator.comparing(File::getName));  // (the same order on every system)
        int files = 0;
        for (File entry : entries) {
            String name = entry.getName();
            if (entry.isDirectory()) {
                if (kept(name, true)) files += add(entry, prefix + name + "/", out, buffer);
                continue;
            }
            if (!entry.isFile() || !kept(name, false)) continue;
            out.putNextEntry(new ZipEntry(prefix + name));
            try (InputStream in = new FileInputStream(entry)) {
                for (int n; (n = in.read(buffer)) != -1;) out.write(buffer, 0, n);
            }
            out.closeEntry();
            ++files;
        }
        return files;
    }
}
