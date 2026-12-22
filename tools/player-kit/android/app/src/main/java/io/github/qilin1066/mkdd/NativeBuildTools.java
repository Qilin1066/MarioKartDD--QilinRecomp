package io.github.qilin1066.mkdd;

import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.LinkOption;
import java.nio.file.Path;
import java.util.List;
import java.util.concurrent.Callable;
import java.util.concurrent.ExecutionException;
import java.util.concurrent.ExecutorCompletionService;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.concurrent.TimeUnit;
import java.util.function.IntConsumer;

final class NativeBuildTools {
    private NativeBuildTools() {}

    static void requireOutput(Path output, String kind) throws IOException {
        if (!Files.isRegularFile(output, LinkOption.NOFOLLOW_LINKS) || Files.size(output) == 0)
            throw new IOException("The " + kind + " did not write a nonempty output file: " + output.getFileName());
    }

    static void runCompiles(int workers, List<Callable<Void>> tasks, IntConsumer completed) throws IOException, InterruptedException {
        if (Thread.currentThread().isInterrupted()) throw new InterruptedException("The build was interrupted.");
        ExecutorService pool = Executors.newFixedThreadPool(workers);
        boolean interrupted = false;
        try {
            ExecutorCompletionService<Void> completion = new ExecutorCompletionService<>(pool);
            for (Callable<Void> task : tasks) completion.submit(task);
            for (int i = 0; i < tasks.size(); ++i) {
                try {
                    completion.take().get();
                } catch (ExecutionException e) {
                    Throwable cause = e.getCause();
                    if (cause instanceof IOException) throw (IOException) cause;
                    if (cause instanceof InterruptedException) throw (InterruptedException) cause;
                    if (cause instanceof RuntimeException) throw (RuntimeException) cause;
                    throw new IOException(cause);
                }
                completed.accept(i + 1);
            }
        } catch (InterruptedException e) {
            interrupted = true;
            throw e;
        } finally {
            // DeviceBuild.run stops and waits for an interrupted compiler. Do
            // not let its caller remove the stage before the workers finish.
            pool.shutdownNow();
            for (;;) {
                try {
                    if (pool.awaitTermination(1, TimeUnit.MINUTES)) break;
                } catch (InterruptedException e) {
                    interrupted = true;
                }
            }
            if (interrupted) Thread.currentThread().interrupt();
        }
        if (Thread.currentThread().isInterrupted()) throw new InterruptedException("The build was interrupted.");
    }
}
