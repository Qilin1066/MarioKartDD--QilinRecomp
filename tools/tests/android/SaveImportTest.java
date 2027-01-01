package io.github.qilin1066.mkdd;

import java.io.ByteArrayInputStream;
import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.zip.ZipEntry;
import java.util.zip.ZipOutputStream;

// The Android app's "Import saves" (SaveImport.java) on a desktop JVM, with zips SaveExport makes and
// ones it never would.
public final class SaveImportTest {
    static final String PREFIX = "qilin/mkdd/";
    static int checks;
    static void check(boolean value, String message) {
        ++checks;
        if (!value) throw new AssertionError(message);
    }
    static void put(Path file, String text) throws IOException {
        Files.createDirectories(file.getParent());
        Files.write(file, text.getBytes(StandardCharsets.UTF_8));
    }
    static String read(Path file) throws IOException { return new String(Files.readAllBytes(file), StandardCharsets.UTF_8); }
    static byte[] zip(String... namesAndTexts) throws IOException {
        ByteArrayOutputStream bytes = new ByteArrayOutputStream();
        try (ZipOutputStream zip = new ZipOutputStream(bytes)) {
            for (int i = 0; i < namesAndTexts.length; i += 2) {
                zip.putNextEntry(new ZipEntry(namesAndTexts[i]));
                zip.write(namesAndTexts[i + 1].getBytes(StandardCharsets.UTF_8));
                zip.closeEntry();
            }
        }
        return bytes.toByteArray();
    }
    static int restore(byte[] archive, Path root) throws IOException {
        return SaveImport.read(new ByteArrayInputStream(archive), root, PREFIX, "1");
    }
    static boolean refused(byte[] archive, Path root) {
        try {
            restore(archive, root);
            return false;
        } catch (IOException e) {
            return true;
        }
    }
    public static void main(String[] args) throws Exception {
        Path dir = Files.createTempDirectory("qilin-import");
        try {
            Path phone = dir.resolve("phone"), other = dir.resolve("other");
            Path from = phone.resolve("qilin/mkdd"), to = other.resolve("qilin/mkdd");
            put(from.resolve("card-a/kart.gci"), "gold");
            put(from.resolve("mkdd.ini"), "[video]");
            put(from.resolve("mkdd.log"), "log");
            ByteArrayOutputStream exported = new ByteArrayOutputStream();
            SaveExport.write(from.toFile(), PREFIX, exported);
            put(to.resolve("card-a/kart.gci"), "older");
            put(to.resolve("card-b/keep.gci"), "kept");
            check(restore(exported.toByteArray(), other) == 2, "the card and the settings restored");
            check(read(to.resolve("card-a/kart.gci")).equals("gold"), "a save replaces the older one");
            check(read(to.resolve("before-restore/1/card-a/kart.gci")).equals("older"), "... which is kept");
            check(read(to.resolve("card-b/keep.gci")).equals("kept"), "a file the zip doesn't hold is left alone");
            check(!Files.exists(other.resolve("saves.restoring")), "no staging folder left behind");
            exported.reset();
            check(SaveExport.write(to.toFile(), PREFIX, exported) == 3, "the replaced files aren't exported");

            check(refused(zip("../evil.so", "x"), other) && !Files.exists(dir.resolve("evil.so")), "a path out of the folder is refused");
            check(refused(zip(PREFIX + "../../evil", "x"), other), "a path that climbs out is refused");
            check(refused(zip("qilin/other/x", "x"), other), "another folder's file is refused");
            check(refused(zip(PREFIX + "card-a/kart.gci", "new", "other/x", "y"), other)
                  && read(to.resolve("card-a/kart.gci")).equals("gold"), "a refused zip leaves the saves as they were");
            check(refused(zip(PREFIX + "NO-SAVES-YET.txt", "x"), other), "an export with no saves in it says so");
            Files.write(to.resolve("file"), new byte[] {'y'});
            check(refused(zip(PREFIX + "card-a/kart.gci", "half", PREFIX + "new.gci", "n", PREFIX + "file/x.gci", "z"), other)
                  && read(to.resolve("card-a/kart.gci")).equals("gold") && !Files.exists(to.resolve("new.gci")) && read(to.resolve("file")).equals("y"),
                  "an import that fails half way puts everything back");
            check(refused(zip(PREFIX + "card-a/kart.gci", "half", PREFIX + "card-b", "z"), other)
                  && read(to.resolve("card-a/kart.gci")).equals("gold") && read(to.resolve("card-b/keep.gci")).equals("kept"),
                  "a folder in a save's place is left alone, and nothing else changed");
            check(refused("not a zip".getBytes(StandardCharsets.UTF_8), other), "a file that isn't a zip is refused");
            // Cut off anywhere before its list of files: also exactly between two files, where no file is cut (WholeZip).
            byte[] whole = zip(PREFIX + "card-a/kart.gci", "new", PREFIX + "card-a/b.gci", "new b");
            int list = new String(whole, StandardCharsets.ISO_8859_1).indexOf("PK\1\2"), taken = 0;
            for (int size = 1; size <= list; ++size) if (!refused(java.util.Arrays.copyOf(whole, size), other)) ++taken;
            check(taken == 0 && read(to.resolve("card-a/kart.gci")).equals("gold"), "a zip cut off anywhere is refused, and nothing changed (" + taken + " taken)");
            byte[] odd = zip(PREFIX + "\u00e9.gci", "x");
            for (int i = 0; i < odd.length; ++i) if (odd[i] == (byte) 0xC3 || odd[i] == (byte) 0xA9) odd[i] = (byte) 0xFF;
            check(refused(odd, other), "a name in no encoding it knows is refused, not an unexpected error");
            check(restore(zip(PREFIX + "card-a/b.gci", "s", PREFIX + "x.log", "l"), other) == 1 && !Files.exists(to.resolve("x.log")),
                  "a zip with a log restores the rest");
            // One save, as a PC keeps it: under the game's own name for it, over the one there.
            byte[] save = new byte[0x40 + 2 * 0x2000];
            byte[] name = "GM4E01\u00ff\0MarioKart: a/b".getBytes(StandardCharsets.ISO_8859_1);
            System.arraycopy(name, 0, save, 0, name.length);
            save[0x39] = 2; save[save.length - 1] = 7;
            Path one = to.resolve("card-a/GM4E01-MarioKart%3A a%2Fb.gci");
            put(one, "the old one");
            check(restore(save, other) == 1 && java.util.Arrays.equals(Files.readAllBytes(one), save)
                  && read(to.resolve("before-restore/1/card-a/GM4E01-MarioKart%3A a%2Fb.gci")).equals("the old one"), "a single save goes on card A, and the one it replaces is kept");
            check(refused(java.util.Arrays.copyOf(save, save.length - 1), other) && refused(java.util.Arrays.copyOf(save, save.length + 1), other)
                  && java.util.Arrays.equals(Files.readAllBytes(one), save), "a save that isn't whole is refused, and nothing changed");
            save[2] = '5';
            check(refused(save, other), "another game's save is refused");
        } finally {
            try (var files = Files.walk(dir)) {
                files.sorted(java.util.Comparator.reverseOrder()).forEach(p -> p.toFile().delete());
            }
        }
        System.out.println("save import: " + checks + " checks passed");
    }
}
