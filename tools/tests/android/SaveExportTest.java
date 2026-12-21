package io.github.qilin1066.mkdd;

import java.io.ByteArrayInputStream;
import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.List;
import java.util.zip.ZipEntry;
import java.util.zip.ZipInputStream;

// The Android app's "Export saves" (SaveExport.java) on a desktop JVM: what goes in the zip.
public final class SaveExportTest {
    static int checks;
    static void check(boolean value, String message) {
        ++checks;
        if (!value) throw new AssertionError(message);
    }
    static List<String> names(byte[] zip) throws Exception {
        List<String> out = new ArrayList<>();
        try (ZipInputStream in = new ZipInputStream(new ByteArrayInputStream(zip))) {
            for (ZipEntry e; (e = in.getNextEntry()) != null;) out.add(e.getName() + "=" + new String(in.readAllBytes(), StandardCharsets.UTF_8));
        }
        return out;
    }
    public static void main(String[] args) throws Exception {
        Path dir = Files.createTempDirectory("qilin-saves");
        try {
            Path game = dir.resolve("mkdd");
            ByteArrayOutputStream out = new ByteArrayOutputStream();
            check(SaveExport.write(game.toFile(), "qilin/mkdd/", out) == 0, "no data folder yet: nothing");
            check(names(out.toByteArray()).size() == 1 && names(out.toByteArray()).get(0).startsWith("qilin/mkdd/NO-SAVES-YET.txt="), "... and a note says so");
            Path regularFile = dir.resolve("not a save folder");
            Files.writeString(regularFile, "do not overwrite");
            boolean rejected = false;
            try {
                SaveExport.write(regularFile.toFile(), "qilin/mkdd/", new ByteArrayOutputStream());
            } catch (IOException error) {
                rejected = error.getMessage().contains("Cannot list save folder");
            }
            check(rejected, "an existing non-directory does not masquerade as an empty save export");
            for (String f : new String[] {"card-a/01-GM4E-MarioKart Double Dash!!.gci", "card-b/x.gci", "mkdd.ini", "Previous saves/a.gci",
                                          "mkdd.log", "mkdd.old.log", "pipelines.bin", "pipelines.keys", "captures/c.ppm", "textures/load/t.png", "mkdd.lock"}) {
                Path p = game.resolve(f);
                Files.createDirectories(p.getParent());
                Files.write(p, f.getBytes(StandardCharsets.UTF_8));
            }
            out.reset();
            check(SaveExport.write(game.toFile(), "qilin/mkdd/", out) == 4, "four files exported");
            List<String> got = names(out.toByteArray());
            check(got.equals(List.of("qilin/mkdd/Previous saves/a.gci=Previous saves/a.gci", "qilin/mkdd/card-a/01-GM4E-MarioKart Double Dash!!.gci=card-a/01-GM4E-MarioKart Double Dash!!.gci",
                                     "qilin/mkdd/card-b/x.gci=card-b/x.gci", "qilin/mkdd/mkdd.ini=mkdd.ini")), "the cards, previous saves and settings, whole; no logs, caches, captures or packs: " + got);
        } finally {
            try (var files = Files.walk(dir)) {
                files.sorted(java.util.Comparator.reverseOrder()).forEach(p -> p.toFile().delete());
            }
        }
        System.out.println("save export: " + checks + " checks passed");
    }
}
