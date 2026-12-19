package io.github.qilin1066.mkdd;

import android.content.Context;
import android.util.Log;
import java.io.BufferedInputStream;
import java.io.File;
import java.io.IOException;
import java.io.OutputStream;
import java.nio.channels.FileChannel;
import java.nio.channels.FileLock;
import java.nio.channels.OverlappingFileLockException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.FileVisitResult;
import java.nio.file.LinkOption;
import java.nio.file.NoSuchFileException;
import java.nio.file.SimpleFileVisitor;
import java.nio.file.Path;
import java.nio.file.StandardCopyOption;
import java.nio.file.StandardOpenOption;
import java.nio.file.attribute.BasicFileAttributes;
import java.util.ArrayList;
import java.util.Comparator;
import java.util.List;
import java.util.UUID;
import java.util.function.Consumer;
import java.util.stream.Collectors;
import java.util.stream.Stream;
import java.util.zip.ZipEntry;
import java.util.zip.ZipInputStream;

final class DeviceBuild {
    // The CPU the app's libraries were installed for: ARM64 on a phone, x86_64 in CI's emulator
    // (the self-test APK). Everything the build compiles and links is for that CPU.
    private static final boolean X86_64 = System.getProperty("os.arch", "").contains("x86_64");
    private static final String TRIPLE = X86_64 ? "x86_64-linux-android" : "aarch64-linux-android";
    private static final String PLATFORM = TRIPLE + "33";

    private DeviceBuild() {}

    static File tool(Context context, String name) {
        return new File(context.getApplicationInfo().nativeLibraryDir, "lib" + name + ".so");
    }

    static boolean installed(Context context) { return context.getPackageName().endsWith(".device"); }

    static File log(Context context) { return new File(context.getFilesDir(), "device-build.log"); }

    private static Path work(Context context) {
        return context.getDir("recompile", Context.MODE_PRIVATE).toPath();
    }

    static File library(Context context) { return work(context).resolve("libmain.so").toFile(); }

    private static String kitId(Context context) {
        File apk = new File(context.getApplicationInfo().sourceDir);
        return apk.getPath() + ":" + apk.length() + ":" + apk.lastModified();
    }

    private static String inputId(Context context) throws IOException {
        String selection = imageSelection(context);
        String apk = kitId(context);
        if (!selection.isEmpty()) apk += ":" + selection;
        File disc = DeviceRecipe.identityFile(context);
        return apk + ":" + disc.length() + ":" + disc.lastModified();
    }

    private static String readText(Path file) throws IOException {
        return new String(Files.readAllBytes(file), StandardCharsets.UTF_8);
    }

    private static void writeText(Path file, String contents) throws IOException {
        Files.write(file, contents.getBytes(StandardCharsets.UTF_8));
    }

    static boolean ready(Context context) {
        if (!installed(context)) return true;
        try {
            File built = library(context);
            return DeviceRecipe.identityFile(context).exists() && built.isFile() && built.length() > 0 &&
                   readText(work(context).resolve("complete")).equals(inputId(context));
        } catch (IOException e) {
            return false;
        }
    }

    private static boolean kitComplete(Path kit) {
        return presentFile(kit.resolve("runtime.a")) && presentFile(kit.resolve("builtins.a")) &&
               presentFile(kit.resolve("sysroot/usr/lib").resolve(TRIPLE).resolve("33/crtbegin_so.o")) &&
               Files.isDirectory(kit.resolve("sysroot/usr/include/c++/v1")) &&
               Files.isDirectory(kit.resolve("clang/include")) && Files.isDirectory(kit.resolve("include"));
    }

    private static boolean presentFile(Path path) {
        File file = path.toFile();
        return file.isFile() && file.length() > 0;
    }

    private static boolean kitUnpacked(Context context, Path kit) throws IOException {
        Path marker = kit.resolve("apk-version");
        return presentFile(marker) && readText(marker).equals(kitId(context)) && kitComplete(kit);
    }

    private static void unpack(Context context, Path kit) throws IOException {
        Path marker = kit.resolve("apk-version");
        String version = kitId(context);
        // An interrupted extraction or an APK update can leave files the new kit no longer supplies.
        clearTree(kit);
        byte[] buffer = new byte[128 * 1024];
        try (ZipInputStream zip = new ZipInputStream(new BufferedInputStream(
                context.getAssets().open("device-kit.zip"), buffer.length))) {
            Path lastParent = null;
            for (ZipEntry entry = zip.getNextEntry(); entry != null; entry = zip.getNextEntry()) {
                Path output = kit.resolve(entry.getName()).normalize();
                if (!output.startsWith(kit) || output.equals(marker) || output.equals(kit))
                    throw new IOException("Invalid path in the compiler kit");
                if (entry.isDirectory()) Files.createDirectories(output);
                else {
                    // The compiler headers arrive grouped by directory.
                    Path parent = output.getParent();
                    if (!parent.equals(lastParent)) {
                        Files.createDirectories(parent);
                        lastParent = parent;
                    }
                    try (OutputStream file = Files.newOutputStream(output, StandardOpenOption.CREATE,
                            StandardOpenOption.TRUNCATE_EXISTING, StandardOpenOption.WRITE, LinkOption.NOFOLLOW_LINKS)) {
                        for (int read; (read = zip.read(buffer)) != -1;) file.write(buffer, 0, read);
                    }
                }
            }
        }
        if (!kitComplete(kit)) throw new IOException("The compiler kit is incomplete. Reinstall the app.");
        writeText(marker, version);
    }

    static void run(Context context, Path directory, String stage, List<String> args)
            throws IOException, InterruptedException {
        // The self-test APK runs each program under its tracer (selftest-trace.c): a call the system
        // call filter refuses is named in the log.
        File tracer = tool(context, "qilin_trace");
        if (BuildConfig.DEBUG && tracer.exists()) {
            List<String> traced = new ArrayList<>(args);
            traced.add(0, tracer.getPath());
            args = traced;
        }
        ProcessBuilder process = new ProcessBuilder(args);
        process.directory(directory.toFile());
        process.environment().put("TMPDIR", directory.toString());
        // An app has no home folder; zig's compiler wants one, and its caches, somewhere it can write.
        String home = context.getFilesDir().getPath();
        process.environment().put("HOME", home);
        process.environment().put("ZIG_GLOBAL_CACHE_DIR", home + "/zig-cache");
        process.environment().put("ZIG_LOCAL_CACHE_DIR", home + "/zig-cache");
        process.redirectErrorStream(true);
        process.redirectOutput(ProcessBuilder.Redirect.appendTo(log(context)));
        Files.write(log(context).toPath(), ("\n" + stage + "\n").getBytes(StandardCharsets.UTF_8),
            StandardOpenOption.CREATE, StandardOpenOption.APPEND);
        // Where this stage's output starts in the log: a failure quotes what the tool said (the
        // disc check's own message: another game, another revision), not only its exit code.
        final long outputStart = log(context).length();
        Process child;
        try {
            child = process.start();
        } catch (IOException e) {
            throw new IOException(stage + " could not start: " + e.getMessage(), e);
        }
        try {
            int code = child.waitFor();
            if (code != 0) throw new IOException(Troubleshooting.stageFailure(stage, code, stageOutput(context, outputStart)));
        } catch (InterruptedException e) {
            child.destroyForcibly();
            // Keep the job directory and lock until the native process has actually stopped.
            for (;;) {
                try {
                    child.waitFor();
                    break;
                } catch (InterruptedException repeated) {
                    e.addSuppressed(repeated);
                }
            }
            Thread.currentThread().interrupt();
            throw e;
        }
    }

    // What a failed stage wrote to the log from `start` (its last 64 KB at most), as one line.
    private static String stageOutput(Context context, long start) {
        try {
            Path file = log(context).toPath();
            long size = Files.size(file);
            byte[] end = Troubleshooting.readEnd(file, Math.min(64 * 1024, Math.max(0, size - start)));
            return Troubleshooting.failureDetail(end);
        } catch (IOException | RuntimeException e) {
            return "";
        }
    }

    static void checkDisc(Context context, File disc) throws IOException, InterruptedException {
        DeviceRecipe.checkDisc(context, work(context), disc);
    }

    interface LockedOperation {
        void run() throws IOException, InterruptedException;
    }

    private static void withBuildLock(Path root, LockedOperation operation) throws IOException, InterruptedException {
        try (FileChannel channel = FileChannel.open(root.resolve("build.lock"),
                StandardOpenOption.CREATE, StandardOpenOption.WRITE);
             FileLock lock = channel.tryLock()) {
            if (lock == null) throw new IOException("A build or game import is already running.");
            operation.run();
        } catch (OverlappingFileLockException e) {
            throw new IOException("A build or game import is already running.", e);
        }
    }

    private static String imageSelection(Context context) throws IOException {
        try {
            String selection = readText(work(context).resolve("image-selection"));
            if (!selection.matches("[01]:[0-9a-f-]{36}")) throw new IOException("Invalid imported game selection.");
            return selection;
        } catch (NoSuchFileException e) {
            return "";  // An image installed before imports used two destinations.
        }
    }

    private static Path imagePath(File original, String selection) {
        Path primary = original.toPath();
        return selection.startsWith("1:") ? primary.resolveSibling(".qilin-alternate").resolve(primary.getFileName()) : primary;
    }

    static File importedImage(Context context, File original) {
        try {
            return imagePath(original, imageSelection(context)).toFile();
        } catch (IOException e) {
            Log.w("QilinImport", "Cannot read the imported game selection", e);
            return work(context).resolve("unavailable-image").toFile();
        }
    }

    interface ImportCopy {
        void copy(File temporary) throws IOException, InterruptedException;
    }

    static void importImage(Context context, File original, String stagingName, ImportCopy copy)
            throws IOException, InterruptedException {
        Path root = work(context);
        withBuildLock(root, () -> {
            String selection = imageSelection(context);
            Path active = imagePath(original, selection);
            String nextSelection = (selection.startsWith("1:") ? "0:" : "1:") + UUID.randomUUID();
            Path next = imagePath(original, nextSelection);
            Path staged = next.resolveSibling(stagingName);
            Path receipt = root.resolve("image-selection.pending");
            Files.createDirectories(next.getParent());
            clearTree(staged);
            clearTree(next);

            boolean copied = false;
            try {
                copy.copy(staged.toFile());
                if (!Files.isDirectory(staged) && !presentFile(staged))
                    throw new IOException("The game copy is empty or missing.");
                Files.move(staged, next, StandardCopyOption.ATOMIC_MOVE);
                copied = true;
                writeText(receipt, nextSelection);
                Files.move(receipt, root.resolve("image-selection"), StandardCopyOption.ATOMIC_MOVE, StandardCopyOption.REPLACE_EXISTING);
            } catch (IOException | InterruptedException | RuntimeException error) {
                discardFailedImport(staged, error);
                discardFailedImport(receipt, error);
                if (copied) discardFailedImport(next, error);
                throw error;
            }
            try {
                clearTree(active);
            } catch (IOException e) {
                Log.w("QilinImport", "Cannot remove the previous game copy", e);
            }
        });
    }

    private static void discardFailedImport(Path file, Exception failure) {
        try {
            clearTree(file);
        } catch (IOException error) {
            failure.addSuppressed(error);
        }
    }

    static void build(Context context, Consumer<String> progress) throws IOException, InterruptedException {
        Path root = work(context);
        withBuildLock(root, () -> {
            if (!ready(context)) buildLocked(context, root, progress);
        });
    }

    private static void clearTree(Path root) throws IOException {
        if (Files.notExists(root, LinkOption.NOFOLLOW_LINKS)) return;
        Files.walkFileTree(root, new SimpleFileVisitor<Path>() {
            @Override public FileVisitResult visitFile(Path file, BasicFileAttributes attributes) throws IOException {
                Files.delete(file);
                return FileVisitResult.CONTINUE;
            }

            @Override public FileVisitResult postVisitDirectory(Path directory, IOException error) throws IOException {
                if (error != null) throw error;
                Files.delete(directory);
                return FileVisitResult.CONTINUE;
            }
        });
    }

    private static final class BuildJob implements AutoCloseable {
        private final Path stage;

        BuildJob(Path stage) throws IOException {
            clearTree(stage);
            this.stage = Files.createDirectory(stage);
        }

        @Override public void close() throws IOException {
            clearTree(stage);
        }
    }

    private static final class PendingCompile {
        final List<String> command;
        final Path output, cached;
        final long sourceBytes;

        PendingCompile(List<String> command, Path output, Path cached, long sourceBytes) {
            this.command = command;
            this.output = output;
            this.cached = cached;
            this.sourceBytes = sourceBytes;
        }
    }

    // The generated code compiled and linked with the runtime into libmain.so in the stage folder:
    // the same steps for the game and for the self-test. `kept` (the game's build; null for the
    // self-test): a folder where each compiled file stays, named by what it was compiled from,
    // until the build is done, so a build interrupted (the app closed, the phone restarted) goes
    // on where it stopped instead of compiling every file again.
    private static Path compileAndLink(Context context, Path kit, Path stage, Path generated, Path kept, Consumer<String> progress)
            throws IOException, InterruptedException {
        List<Path> sources;
        try (Stream<Path> entries = Files.list(generated)) {
            sources = entries.filter(file -> file.toString().endsWith(".cpp")).sorted()
                .collect(Collectors.toList());
        }
        if (sources.size() < 2) throw new IOException("The recompiler did not generate game code.");
        String clang = tool(context, "qilin_clang").getPath();
        Path include = kit.resolve("sysroot/usr/include");
        List<String> objects = new ArrayList<>(sources.size());
        List<PendingCompile> compiles = new ArrayList<>(sources.size());
        List<String> flags = new ArrayList<>(List.of(clang, "clang", "--target=" + PLATFORM,
                "-std=c++23", "-O2", "-DNDEBUG", "-fPIC", "-ffp-contract=off", "-w", "-nostdinc",
                "-isystem", include.resolve("c++/v1").toString(),
                "-isystem", kit.resolve("clang/include").toString(),
                "-isystem", include.resolve(TRIPLE).toString(), "-isystem", include.toString(),
                "-I", kit.resolve("include").toString()));
        flags.addAll(DeviceRecipe.compilerFlags());
        Troubleshooting.ObjectNames names = kept != null ? new Troubleshooting.ObjectNames(flags, kitId(context)) : null;
        int reused = 0;
        for (int i = 0; i < sources.size(); ++i) {
            Path source = sources.get(i);
            Path object = stage.resolve("chunk-" + i + ".o");
            Path cached = names == null ? null : kept.resolve(names.name(source));
            objects.add((cached == null ? object : cached).toString());
            if (cached != null && presentFile(cached)) {
                ++reused;
                continue;
            }
            List<String> compile = new ArrayList<>(flags);
            compile.addAll(List.of("-c", source.toString(), "-o", object.toString()));
            compiles.add(new PendingCompile(compile, object, cached, Files.size(source)));
        }
        if (!compiles.isEmpty()) compilePending(context, stage, compiles, sources.size(), reused, progress);
        progress.accept("Linking the game runtime…");
        return link(context, kit, stage, clang, objects);
    }

    private static void compilePending(Context context, Path stage, List<PendingCompile> compiles, int total, int reused,
                                       Consumer<String> progress) throws IOException, InterruptedException {
        // Several files at once, as many as the processor's cores and the free memory allow
        // (Troubleshooting.compileWorkers): one at a time left most of a phone's cores idle for
        // the longest step of the build.
        android.app.ActivityManager.MemoryInfo memory = new android.app.ActivityManager.MemoryInfo();
        android.app.ActivityManager manager = context.getSystemService(android.app.ActivityManager.class);
        if (manager != null) manager.getMemoryInfo(memory);
        int workers = Troubleshooting.compileWorkers(memory.availMem, memory.threshold, Runtime.getRuntime().availableProcessors(),
            compiles.size());
        // Start larger jobs first so they overlap the smaller ones. The link still uses source order.
        if (workers > 1) compiles.sort(Comparator.comparingLong((PendingCompile job) -> job.sourceBytes).reversed());
        progress.accept(Troubleshooting.compileProgress(reused, total, reused, workers));
        java.util.concurrent.ExecutorService pool = java.util.concurrent.Executors.newFixedThreadPool(workers);
        java.util.concurrent.ExecutorCompletionService<Void> jobs = new java.util.concurrent.ExecutorCompletionService<>(pool);
        try {
            for (PendingCompile job : compiles) {
                jobs.submit(() -> {
                    run(context, stage, "Native compilation", job.command);
                    // Kept only whole: a compile cut short leaves nothing under the kept name.
                    if (job.cached != null)
                        Files.move(job.output, job.cached, StandardCopyOption.REPLACE_EXISTING, StandardCopyOption.ATOMIC_MOVE);
                    return null;
                });
            }
            for (int done = 0; done < compiles.size(); ++done) {
                try {
                    jobs.take().get();
                    progress.accept(Troubleshooting.compileProgress(reused + done + 1, total, reused, workers));
                } catch (java.util.concurrent.ExecutionException e) {
                    Throwable cause = e.getCause();
                    if (cause instanceof IOException) throw (IOException) cause;
                    if (cause instanceof InterruptedException) throw (InterruptedException) cause;
                    if (cause instanceof RuntimeException) throw (RuntimeException) cause;
                    throw new IOException(cause);
                }
            }
        } finally {
            // The others stopped (run destroys its compiler when interrupted) before the stage
            // folder they write in is removed.
            pool.shutdownNow();
            boolean interrupted = false;
            for (;;) {
                try {
                    if (pool.awaitTermination(1, java.util.concurrent.TimeUnit.MINUTES)) break;
                } catch (InterruptedException e) {
                    interrupted = true;
                }
            }
            if (interrupted) Thread.currentThread().interrupt();
        }
    }

    private static Path link(Context context, Path kit, Path stage, String clang, List<String> objects)
            throws IOException, InterruptedException {
        Path abiLib = kit.resolve("sysroot/usr/lib").resolve(TRIPLE);
        Path apiLib = abiLib.resolve("33");
        Path output = stage.resolve("libmain.so");
        List<String> link = new ArrayList<>(List.of(clang, "ld.lld", "-m", X86_64 ? "elf_x86_64" : "aarch64linux",
            "-shared", "--no-undefined", "--eh-frame-hdr"));
        if (!X86_64) link.add("--fix-cortex-a53-843419");
        link.addAll(List.of("-z", "now", "-z", "relro", "-z", "max-page-size=16384", "-soname", "libmain.so",
            "-o", output.toString(), apiLib.resolve("crtbegin_so.o").toString()));
        link.addAll(objects);
        link.addAll(List.of("--whole-archive", kit.resolve("runtime.a").toString(),
            "--no-whole-archive", "-L" + apiLib, "-L" + abiLib,
            "-landroid", "-llog", "-lOpenSLES", "--start-group", "-l:libc++_static.a",
            "-l:libc++abi.a", "-l:libunwind.a", kit.resolve("builtins.a").toString(),
            "--end-group", "-ldl", "-lm", "-lc", apiLib.resolve("crtend_so.o").toString()));
        run(context, stage, "Native linker", link);
        return output;
    }

    // The toolchain on this device, end to end, on a program that isn't the game: the recompiler,
    // the compiler and the linker, as a build runs them. CI runs it in an emulator (a debug APK,
    // LauncherActivity's qilin.selftest extra); no game data is needed.
    static void selfTest(Context context, Consumer<String> progress) throws IOException, InterruptedException {
        Path root = work(context);
        withBuildLock(root, () -> {
            writeText(log(context).toPath(), "Self-test\n");
            Path kit = root.resolve("kit");
            if (!kitUnpacked(context, kit)) unpack(context, kit);
            try (BuildJob job = new BuildJob(root.resolve("selftest"))) {
                // A DOL of one function at 0x80003100: li r3,0 ; blr. Its header: the first text
                // section's file offset (0x100), address and size, and the entry point.
                byte[] dol = new byte[0x108];
                java.nio.ByteBuffer header = java.nio.ByteBuffer.wrap(dol);
                header.putInt(0x00, 0x100).putInt(0x48, 0x80003100).putInt(0x90, 8).putInt(0xE0, 0x80003100);
                header.putInt(0x100, 0x38600000).putInt(0x104, 0x4E800020);
                Path program = job.stage.resolve("program.dol");
                Files.write(program, dol);
                // The compiler on its own first, from this app's process (Android's system call
                // filter applies to it, not to a debugging shell's).
                run(context, job.stage, "Self-test compiler version", List.of(tool(context, "qilin_clang").getPath(), "version"));
                Path generated = Files.createDirectory(job.stage.resolve("generated"));
                run(context, job.stage, "Self-test recompiler", List.of(tool(context, "qilin_lift").getPath(),
                    "lift", program.toString(), "-o", generated.toString()));
                // The program has no sound microcode for qilin-dsp: its empty table stands in.
                Files.copy(kit.resolve("selftest/dsp_no_ucode.cpp"), generated.resolve("dsp_ucode.cpp"));
                Path output = compileAndLink(context, kit, job.stage, generated, null, progress);
                if (Files.size(output) == 0) throw new IOException("The self-test linked an empty library.");
            }
        });
    }

    private static void buildLocked(Context context, Path root, Consumer<String> progress)
            throws IOException, InterruptedException {
        Path kit = root.resolve("kit");
        Path done = root.resolve("complete");
        String input = inputId(context);
        writeText(log(context).toPath(), "Preparing the game on this device\n");
        File disc = DeviceRecipe.input(context);
        // Room for the build first: a phone that fills up partway fails late, with a stranger error.
        boolean kitReady = kitUnpacked(context, kit);
        String shortfall = Troubleshooting.buildSpaceShortfall(kitReady, root.toFile().getUsableSpace());
        if (shortfall != null) throw new IOException(shortfall);
        progress.accept("Checking your game image…");
        checkDisc(context, disc);
        if (!kitReady) {
            progress.accept("Preparing compiler files…");
            unpack(context, kit);
        }
        // The compiled files an interrupted build of this same image kept (compileAndLink).
        Path kept = root.resolve("compiled");
        Path keptFor = root.resolve("compiled-for");
        if (!presentFile(keptFor) || !readText(keptFor).equals(input)) {
            clearTree(kept);
            Files.deleteIfExists(keptFor);
            writeText(keptFor, input);
        }
        Files.createDirectories(kept);
        try (BuildJob job = new BuildJob(root.resolve("job"))) {
            Path stage = job.stage;
            // Keep a complete lift so a retry can start at the native compile. The APK and disc
            // identity above clears it along with the objects if either input changes.
            Path generated = kept.resolve("generated");
            if (!Files.isDirectory(generated)) {
                Path generatedInStage = Files.createDirectory(stage.resolve("generated"));
                progress.accept("Recompiling your game image…");
                DeviceRecipe.generate(context, disc, kit, stage, generatedInStage);
                Files.move(generatedInStage, generated, StandardCopyOption.ATOMIC_MOVE);
            }
            Path output = compileAndLink(context, kit, stage, generated, kept, progress);
            if (!input.equals(inputId(context))) throw new IOException("The game image changed during compilation.");
            if (Files.size(output) == 0 || !output.toFile().setReadOnly())
                throw new IOException("Could not make the game runtime read-only.");
            Path receipt = stage.resolve("complete");
            writeText(receipt, input);
            Files.deleteIfExists(done);
            Files.move(output, library(context).toPath(), StandardCopyOption.REPLACE_EXISTING,
                StandardCopyOption.ATOMIC_MOVE);
            Files.move(receipt, done, StandardCopyOption.ATOMIC_MOVE);
        }
        // Built: the kept files are no longer needed (they'd only take the phone's space).
        try {
            clearTree(kept);
            Files.deleteIfExists(keptFor);
        } catch (IOException e) {
            Log.w("QilinBuild", "Cannot remove the kept compiled files", e);
        }
    }
}
