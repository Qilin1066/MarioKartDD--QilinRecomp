package io.github.qilin1066.mkdd;

import android.app.ActivityManager;
import android.content.Context;
import android.content.pm.FeatureInfo;
import android.content.pm.PackageManager;
import android.os.Build;
import android.os.Process;
import java.io.File;
import java.io.FileInputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.List;

// The app's side of the troubleshooting log (Troubleshooting.java): its own events, uncaught
// exceptions in either process (the launcher's and the game's), and the saved log that puts
// them together with the build's and the game's logs and the app's own logcat.
final class AppLog {
    private AppLog() {}

    static File events(Context context) { return new File(context.getFilesDir(), "app-events.log"); }

    static void event(Context context, String text) {
        Troubleshooting.event(events(context).toPath(), "[" + processName() + "] " + text);
    }

    private static String processName() {
        String name = android.app.Application.getProcessName();
        int colon = name == null ? -1 : name.lastIndexOf(':');
        return colon < 0 ? "app" : name.substring(colon + 1);
    }

    // An exception nothing caught closes the app without a word: written down first, then
    // handed on (Android's own handler ends the process as before). Once per process.
    private static boolean installed;
    static synchronized void catchErrors(Context context) {
        if (installed) return;
        installed = true;
        Context app = context.getApplicationContext();
        Thread.UncaughtExceptionHandler next = Thread.getDefaultUncaughtExceptionHandler();
        Thread.setDefaultUncaughtExceptionHandler((thread, error) -> {
            event(app, "closed by an uncaught exception on thread \"" + thread.getName() + "\": " + Troubleshooting.describe(error));
            if (next != null) next.uncaughtException(thread, error);
            else { Process.killProcess(Process.myPid()); System.exit(10); }
        });
    }

    // The highest Vulkan version the phone's driver declares (0: none).
    static int vulkanVersion(Context context) {
        int version = 0;
        for (FeatureInfo f : context.getPackageManager().getSystemAvailableFeatures())
            if (PackageManager.FEATURE_VULKAN_HARDWARE_VERSION.equals(f.name)) version = Math.max(version, f.version);
        return version;
    }

    private static String vulkan(Context context) {
        return Troubleshooting.vulkanVersion(vulkanVersion(context));
    }

    private static String image(File disc) {
        if (!disc.isFile()) return "none (" + disc + ")";
        byte[] head = new byte[Troubleshooting.IMAGE_HEAD];
        int n = 0;
        try (InputStream in = new FileInputStream(disc)) {
            for (int r; n < head.length && (r = in.read(head, n, head.length - n)) > 0;) n += r;
        } catch (IOException e) {
            return disc + ", " + disc.length() + " bytes, unreadable: " + e;
        }
        return disc + ", " + disc.length() + " bytes, " + Troubleshooting.imageKind(head, n);
    }

    static String summary(Context context) {
        String version = "?";
        try {
            version = context.getPackageManager().getPackageInfo(context.getPackageName(), 0).versionName;
        } catch (PackageManager.NameNotFoundException ignored) {}
        ActivityManager.MemoryInfo memory = new ActivityManager.MemoryInfo();
        ActivityManager am = context.getSystemService(ActivityManager.class);
        if (am != null) am.getMemoryInfo(memory);
        File data = context.getFilesDir();
        File disc = LauncherActivity.discFile(context);
        return "Double Dash troubleshooting log\n"
            + "App: " + context.getPackageName() + " " + version + "\n"
            + "Device: " + Build.MANUFACTURER + " " + Build.MODEL + " (" + Build.DEVICE + "), " + Build.HARDWARE
            + (Build.VERSION.SDK_INT >= 31 ? ", " + Build.SOC_MANUFACTURER + " " + Build.SOC_MODEL : "") + "\n"
            + "Android: " + Build.VERSION.RELEASE + " (API " + Build.VERSION.SDK_INT + "), ABIs " + String.join(" ", Build.SUPPORTED_ABIS) + "\n"
            + "Vulkan: " + vulkan(context) + "\n"
            + "Memory: " + memory.totalMem / (1024 * 1024) + " MB, " + memory.availMem / (1024 * 1024) + " MB free"
            + (memory.lowMemory ? " (low)" : "") + "\n"
            + "Storage free: " + data.getUsableSpace() / (1024 * 1024) + " MB (app data), "
            + (disc.getParentFile() != null ? disc.getParentFile().getUsableSpace() / (1024 * 1024) : 0) + " MB (the image's folder)\n"
            + "Game image: " + image(disc) + "\n"
            + "Game built: " + (DeviceBuild.ready(context) ? "yes" : "no") + "\n";
    }

    // The saved log, to `out`: the summary, the app's events, the build's log, the game's log and
    // the one before it, and the app's own recent logcat (both processes: the system, SDL and the
    // GPU driver write there).
    static void save(Context context, OutputStream out) throws IOException {
        File files = context.getFilesDir();
        List<Troubleshooting.Section> sections = new ArrayList<>();
        sections.add(new Troubleshooting.Section("App events (app-events.log)", events(context).toPath()));
        sections.add(new Troubleshooting.Section("Build on this device (device-build.log)", DeviceBuild.log(context).toPath()));
        sections.addAll(DeviceBuild.unfinishedLogs(context));
        sections.add(new Troubleshooting.Section("The game (mkdd.log)", new File(files, "qilin/mkdd/mkdd.log").toPath()));
        sections.add(new Troubleshooting.Section("The game, the start before (mkdd.old.log)", new File(files, "qilin/mkdd/mkdd.old.log").toPath()));
        Path logcat = null;
        try {
            String captureNote = "";
            try {
                logcat = Files.createTempFile(context.getCacheDir().toPath(), "qilin-logcat-", ".txt");
                captureNote = Troubleshooting.captureLog(new ProcessBuilder("logcat", "-d", "-v", "threadtime", "-t", "4000"),
                    logcat, 2000);
            } catch (IOException e) {
                captureNote = "couldn't capture: " + Troubleshooting.errorText(e);
            } catch (InterruptedException e) {
                Thread.currentThread().interrupt();
                captureNote = "interrupted";
            }
            if (!captureNote.isEmpty()) event(context, "logcat: " + captureNote);
            if (logcat != null) {
                String title = "The app's logcat (the last 4000 lines)";
                if (!captureNote.isEmpty()) title += " [" + captureNote + "]";
                sections.add(new Troubleshooting.Section(title, logcat));
            }
            Troubleshooting.write(out, summary(context), sections);
        } finally {
            if (logcat != null) {
                try { Files.deleteIfExists(logcat); }
                catch (IOException e) { event(context, "couldn't remove the temporary logcat file: " + e); }
            }
        }
    }
}
