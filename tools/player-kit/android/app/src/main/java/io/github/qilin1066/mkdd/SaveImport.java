package io.github.qilin1066.mkdd;

import java.io.EOFException;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.StandardCopyOption;
import java.util.LinkedHashSet;
import java.util.Set;
import java.util.stream.Stream;
import java.util.zip.ZipEntry;
import java.util.zip.ZipException;

// "Import saves": the zip "Export saves" makes (SaveExport), read back into the game's data folder.
// (As Punch-Out!! QilinRecomp's SaveArchive.) Plain Java: tools/tests/android/SaveImportTest.java runs
// it on a desktop JVM.
final class SaveImport {
    private SaveImport() {}

    // The replaced files go here, in the data folder, each import's in a folder of its own.
    static final String BEFORE = "before-restore";

    // Where an entry goes under `root` (the folder holding qilin/), or null for a name an export
    // never writes: outside `prefix`, a path that climbs out (..), an absolute one, empty parts.
    static Path target(Path root, String prefix, String name) {
        if (!name.startsWith(prefix) || name.contains("\\") || name.indexOf('\0') >= 0) return null;
        for (String part : name.split("/", -1))
            if (part.isEmpty() || part.equals(".") || part.equals("..")) return null;
        Path base = root.toAbsolutePath().normalize(), out = base.resolve(name).normalize();
        return out.startsWith(base.resolve(prefix)) ? out : null;
    }
    // A file an export leaves out (a log, the cache, a capture), or its note: not restored.
    static boolean leftOut(String prefix, String name) {
        String[] parts = name.substring(prefix.length()).split("/");
        for (int i = 0; i < parts.length; ++i)
            if (!SaveExport.kept(parts[i], i < parts.length - 1)) return true;
        return parts.length == 1 && parts[0].equals("NO-SAVES-YET.txt");
    }

    // Every entry is unpacked into a staging folder first, so a damaged or foreign file changes
    // nothing; then each file takes the place of the one it replaces, which is kept (BEFORE/`when`).
    // Files the zip doesn't hold are left as they are. Returns how many files were restored.
    // A single save (.gci, from a PC's memory card folder or a save site) is taken as well: for card A.
    static int read(InputStream from, Path root, String prefix, String when) throws IOException {
        java.io.PushbackInputStream in = new java.io.PushbackInputStream(from, GCI_ENTRY);
        byte[] head = in.readNBytes(GCI_ENTRY);
        in.unread(head);
        if (head.length == GCI_ENTRY && head[0] == 'G' && letters(head, 6)) return readSave(in, head, root, prefix, when);
        Path staging = root.resolve("saves.restoring");
        clear(staging);
        Set<Path> files = new LinkedHashSet<>();  // (a name twice: the last one)
        try {
            Path base = root.toAbsolutePath().normalize();
            try (WholeZip zip = new WholeZip(in)) {
                byte[] buffer = new byte[65536];
                for (ZipEntry entry = zip.getNextEntry(); entry != null; entry = zip.getNextEntry()) {
                    if (entry.isDirectory()) continue;
                    Path out = target(root, prefix, entry.getName());
                    if (out == null) throw new IOException("This isn't a saves file exported by this app.");
                    if (leftOut(prefix, entry.getName())) continue;
                    Path relative = base.relativize(out), staged = staging.resolve(relative.toString());
                    Files.createDirectories(staged.getParent());
                    try (OutputStream file = Files.newOutputStream(staged)) {
                        for (int n; (n = zip.read(buffer)) != -1;) file.write(buffer, 0, n);
                    }
                    files.add(relative);
                }
                zip.check();
            } catch (EOFException | IllegalArgumentException | ZipException e) {  // (the second: a name in no encoding it knows)
                throw new IOException("The saves file can't be read: it is damaged, or wasn't copied whole.", e);
            }
            if (files.isEmpty()) throw new IOException("This saves file holds no saves.");
            return place(files, staging, base, prefix, when);
        } finally {
            clear(staging);
        }
    }

    private static final int GCI_ENTRY = 0x40, GCI_BLOCK = 0x2000;

    private static boolean letters(byte[] from, int count) {
        for (int i = 0; i < count; ++i)
            if (!(from[i] >= 'A' && from[i] <= 'Z' || from[i] >= '0' && from[i] <= '9')) return false;
        return true;
    }
    // The name the game keeps a save under (mkdd/src/card.cpp, host_name), so that it takes the place of the one there.
    static String saveName(byte[] entry) {
        StringBuilder name = new StringBuilder(new String(entry, 0, 6, java.nio.charset.StandardCharsets.US_ASCII)).append('-');
        for (int i = 0x08; i < 0x28 && entry[i] != 0; ++i) {
            char c = (char) (entry[i] & 0xFF);
            if (c >= '0' && c <= '9' || c >= 'A' && c <= 'Z' || c >= 'a' && c <= 'z' || " !#$&'()+,-.;=@[]^_`{}~".indexOf(c) >= 0) name.append(c);
            else name.append(String.format(java.util.Locale.ROOT, "%%%02X", (int) c));
        }
        return name + ".gci";
    }
    private static int readSave(InputStream in, byte[] entry, Path root, String prefix, String when) throws IOException {
        if (entry[1] != 'M' || entry[2] != '4') throw new IOException("This is another game's save. Choose one of Mario Kart: Double Dash!!.");
        long size = GCI_ENTRY + (long) ((entry[0x38] & 0xFF) << 8 | entry[0x39] & 0xFF) * GCI_BLOCK;
        Path staging = root.resolve("saves.restoring");
        clear(staging);
        try {
            Path relative = java.nio.file.Paths.get(prefix + "card-a/" + saveName(entry)), staged = staging.resolve(relative.toString());
            Files.createDirectories(staged.getParent());
            if (size == GCI_ENTRY || Files.copy(in, staged) != size)
                throw new IOException("The saves file can't be read: it is damaged, or wasn't copied whole.");
            return place(Set.of(relative), staging, root.toAbsolutePath().normalize(), prefix, when);
        } finally {
            clear(staging);
        }
    }

    // Each staged file takes the place of the one it replaces, which is kept.
    private static int place(Set<Path> files, Path staging, Path base, String prefix, String when) throws IOException {
        for (Path relative : files)
            if (Files.isDirectory(base.resolve(relative))) throw new IOException("A folder stands where the file " + relative + " goes.");
        Path data = base.resolve(prefix), kept = data.resolve(BEFORE).resolve(when);
        for (Path relative : files) {
            Path destination = base.resolve(relative);
            if (!Files.isRegularFile(destination)) continue;
            Path copy = kept.resolve(data.relativize(destination).toString());
            Files.createDirectories(copy.getParent());
            Files.copy(destination, copy, StandardCopyOption.REPLACE_EXISTING);
        }
        java.util.ArrayDeque<Path> moved = new java.util.ArrayDeque<>();
        try {
            for (Path relative : files) {
                Path destination = base.resolve(relative);
                Files.createDirectories(destination.getParent());
                moved.push(destination);
                Files.move(staging.resolve(relative.toString()), destination, StandardCopyOption.REPLACE_EXISTING, StandardCopyOption.ATOMIC_MOVE);
            }
        } catch (IOException e) {  // (a full phone: the saves as they were, not half of each)
            for (Path destination : moved) {
                Path copy = kept.resolve(data.relativize(destination).toString());
                try {  // (one that can't be put back doesn't keep the others from it; its copy stays)
                    if (Files.exists(copy)) Files.copy(copy, destination, StandardCopyOption.REPLACE_EXISTING);
                    else Files.deleteIfExists(destination);
                } catch (IOException again) {
                    e.addSuppressed(again);
                }
            }
            throw e;
        }
        return files.size();
    }

    private static void clear(Path folder) throws IOException {
        if (!Files.exists(folder)) return;
        try (Stream<Path> all = Files.walk(folder)) {
            for (Path p : (Iterable<Path>) all.sorted(java.util.Comparator.reverseOrder())::iterator) Files.delete(p);
        }
    }
}
