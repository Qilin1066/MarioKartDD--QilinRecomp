package io.github.qilin1066.mkdd;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.Context;
import android.content.Intent;
import android.database.Cursor;
import android.net.Uri;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.provider.OpenableColumns;
import android.view.WindowManager;
import android.widget.Button;
import android.widget.CheckBox;
import android.widget.LinearLayout;
import android.widget.TextView;
import java.io.File;
import java.io.FileOutputStream;
import java.io.InputStream;
import java.io.OutputStream;

public final class LauncherActivity extends Activity {
    private static final int IMPORT = 1, EXPORT_LOG = 2, NOTIFICATIONS = 3, EXPORT_SAVES = 4, IMPORT_SAVES = 5;
    private Button play, choose, log, stop, saves, restore, remove;
    private TextView status;
    // A copy, build or self-test runs on its own thread and can outlast this screen (Android
    // re-creates it, or the player leaves and comes back): its state is the process's, and its
    // progress and result go to whichever screen is shown then (main thread only).
    private static boolean busy;
    private static String busyStatus = "";
    private static final LauncherPresentation presentation = new LauncherPresentation();
    private static LauncherActivity current;
    private static Context app;  // the application's (never one screen's)
    // The copy or build under way, for the Stop button: interrupted, which ends the compiler running
    // (DeviceBuild.run) or the copy; what is compiled already is kept.
    private static Thread work;
    private static volatile boolean stopped;
    private static File noted;    // where that copy or build is noted (WorkNote)
    private static String doing;  // and which of the two it is
    private boolean resumed;
    private static final Handler main = new Handler(Looper.getMainLooper());
    private static void progress(String text) {
        main.post(() -> {
            busyStatus = text;
            if (current != null && current.foreground() && busy) current.status.setText(Say.text(text));
            if (busy) WorkService.progress(text);
        });
    }
    private static void finished(String title, String text) {
        main.post(() -> {
            busy = false;
            work = null;
            busyStatus = "";
            WorkService.stop();
            if (noted != null) {
                WorkNote.end(noted);
                // How it ended, for a player who is in another app: the message waits until they come back.
                if (app != null && !stopped && (current == null || !current.foreground()))
                    WorkService.done(app, title != null ? Say.text(title) : "Double Dash", title != null ? Say.text(text)
                        : doing.equals(WorkNote.BUILD) ? Say.text("The game is built: ready to play.") : Say.text("The game image is copied. The game can be built now."));
                noted = null;
            }
            presentation.remember(Say.text(title), Say.text(text));
            if (current != null) current.refreshPresentation();
        });
    }
    // A copy, build or self-test starting (main thread, from the screen the player is using): it
    // runs under a foreground service (WorkService, its notification), so Android doesn't end the
    // app while the player is in another one or the screen is off. Before it, a build left in the
    // background could be lost halfway.
    private static void start(String text, boolean longWork) { start(text, longWork, WorkNote.BUILD); }
    private static void start(String text, boolean longWork, String what) {
        busy = true;
        busyStatus = text;
        if (current != null) {
            current.update();
            if (!longWork) return;  // (saving the log: a moment)
            WorkService.start(current, text);
            if (work != null) {
                noted = current.getFilesDir();
                doing = what;
                WorkNote.begin(noted, what);
            }
            current.askForNotifications();
        }
    }
    // The service's notification shows the progress only with this permission (Android 13+);
    // the work goes on without it. Asked once a run of the app, never in the way.
    private static boolean askedForNotifications;
    private void askForNotifications() {
        if (askedForNotifications || getIntent().getBooleanExtra("qilin.selftest", false)  // (CI's emulator: no dialog)
            || checkSelfPermission(android.Manifest.permission.POST_NOTIFICATIONS) == android.content.pm.PackageManager.PERMISSION_GRANTED) return;
        askedForNotifications = true;
        requestPermissions(new String[] {android.Manifest.permission.POST_NOTIFICATIONS}, NOTIFICATIONS);
    }
    static File discFile(Context c) {
        return DeviceBuild.importedImage(c, importDestination(c));
    }
    private static File importDestination(Context c) {
        File dir = c.getExternalFilesDir(null);
        return new File(dir != null ? dir : c.getFilesDir(), "disc.iso");
    }
    private int vulkan = -1;  // the driver's Vulkan version, read once per screen
    private boolean hasVulkan13() {
        if (vulkan < 0) vulkan = AppLog.vulkanVersion(this);
        return vulkan >= 0x00403000;
    }
    @Override public void onCreate(Bundle state) {
        AppLog.catchErrors(this);
        Phrases.open(this);
        super.onCreate(state);
        current = this;
        app = getApplicationContext();
        // A copy or a build that the app was ended in the middle of.
        String[] left = busy ? null : WorkNote.left(getFilesDir());
        if (left != null) presentation.remember(Say.text(left[0]), Say.text(left[1]));
        LinearLayout view = new LinearLayout(this);
        view.setOrientation(LinearLayout.VERTICAL);
        int pad = Math.round(20 * getResources().getDisplayMetrics().density);
        view.setPadding(pad, pad, pad, pad);
        TextView title = new TextView(this);
        title.setText("Double Dash"); title.setTextSize(28);
        title.setTypeface(null, android.graphics.Typeface.BOLD); view.addView(title);
        TextView notice = new TextView(this);
        notice.setText(Say.text("Experimental Android build\nAndroid 13+ · ARM64 · Vulkan 1.3"));
        notice.setTextSize(14); notice.setPadding(0, 8, 0, pad); view.addView(notice);
        status = new TextView(this); status.setTextSize(18);
        status.setTypeface(null, android.graphics.Typeface.BOLD); view.addView(status);
        TextView instruction = new TextView(this);
        instruction.setText(DeviceBuild.installed(this)
            ? Say.text("Choose your own supported game image. Tap Build game, then tap Play when it finishes.")
            : Say.text("Choose the same USA game image you used on your PC. It is saved on this phone, so allow space for a full copy."));
        instruction.setPadding(0, 8, 0, 12); view.addView(instruction);
        choose = new Button(this); choose.setAllCaps(false); view.addView(choose);
        choose.setOnClickListener(v -> {
            if (gameOpen()) return;  // (it reads its image as it plays)
            Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT).setType("*/*").addCategory(Intent.CATEGORY_OPENABLE);
            pick(i, IMPORT);
        });
        play = new Button(this); play.setText(Say.text("Play")); play.setAllCaps(false); view.addView(play);
        play.setOnClickListener(v -> {
            if (!foreground() || busy || !presentation.canLaunch()) return;
            if (!hasVulkan13() || !discFile(this).isFile()) { update(); return; }
            if (DeviceBuild.ready(this)) launchGame();
            else buildGame();
        });
        stop = new Button(this); stop.setText(Say.text("Stop")); stop.setAllCaps(false); view.addView(stop);
        stop.setOnClickListener(v -> {
            if (work == null) return;
            stopped = true;
            work.interrupt();
            stop.setEnabled(false);
        });
        android.content.SharedPreferences preferences = getSharedPreferences("controls", MODE_PRIVATE);
        CheckBox touch = new CheckBox(this); touch.setText(Say.text("Use touch controls"));
        touch.setChecked(preferences.getBoolean("touch", true)); view.addView(touch);
        touch.setOnCheckedChangeListener((button, checked) -> preferences.edit().putBoolean("touch", checked).apply());
        slider(view, preferences, Say.text("Touch controls' size"), "touch-size", GameActivity.LEAST_SIZE, GameActivity.MOST_SIZE);
        slider(view, preferences, Say.text("Touch controls' strength"), "touch-opacity", GameActivity.LEAST_OPACITY, 100);
        CheckBox buzz = new CheckBox(this); buzz.setText(Say.text("Feel each press"));
        buzz.setChecked(preferences.getBoolean("touch-buzz", false)); view.addView(buzz);
        buzz.setOnCheckedChangeListener((button, checked) -> preferences.edit().putBoolean("touch-buzz", checked).apply());
        Button arrange = new Button(this); arrange.setText(Say.text("Arrange the touch controls…")); arrange.setAllCaps(false); view.addView(arrange);
        arrange.setOnClickListener(v -> { if (foreground()) startActivity(new Intent(this, ArrangeActivity.class)); });
        remove = new Button(this); remove.setText(Say.text("Remove the game from this device…")); remove.setAllCaps(false); view.addView(remove);
        remove.setOnClickListener(v -> confirmRemove());
        Button help = new Button(this); help.setText(Say.text("Controls & setup help")); help.setAllCaps(false); view.addView(help);
        help.setOnClickListener(v -> message(Say.text("Playing Double Dash"),
            (DeviceBuild.installed(this)
              ? Say.text("Choose your own USA GM4E01 revision 0 image (ISO, GCM, CISO, GCZ, RVZ or WIA; the European GM4P01 revision 0 is taken too, experimental) and tap Build game. The app copies it, so it needs that much free space. The build takes a while; it goes on if you switch to another app (its notification shows how far it is), and if it is interrupted, Build game goes on from where it stopped.")
              : Say.text("Game image: choose your own USA GM4E01 revision 0 image (ISO, GCM, CISO, GCZ, RVZ or WIA; or the European GM4P01 revision 0, experimental), the same one used to create this app."))
            + "\n\n" + Say.text("Touch driving accelerates automatically. Hold B during the countdown to release the accelerator, then let go at your boost timing. B also brakes. Drift handles drifting; Item uses an item; Swap switches characters.")
            + "\n\n" + Say.text("In game menus, steer to choose and tap Confirm; B goes back. Tap Settings in-game for the touch-operated settings menu.")
            + "\n\n" + Say.text("With a controller in use the touch controls step aside until you touch the screen again; they can also be switched off altogether. Settings stays available either way.")
            + "\n\n" + Say.text("Back opens the settings menu (Quit the game is there). The game's reset and restoring a save close the game for a moment and open it again.")));
        log = new Button(this); log.setText(Say.text("Save troubleshooting log")); log.setAllCaps(false); view.addView(log);
        // Everything in one file (AppLog.save): this phone, the app's events, the build's and the
        // game's logs, and the app's logcat. Always there, even before a build.
        log.setOnClickListener(v -> pick(new Intent(Intent.ACTION_CREATE_DOCUMENT).setType("text/plain")
            .addCategory(Intent.CATEGORY_OPENABLE).putExtra(Intent.EXTRA_TITLE, "double-dash-troubleshooting.txt"), EXPORT_LOG));
        // The saves (the memory cards' .gci files, which Dolphin reads too, the previous saves and
        // mkdd.ini) in one zip kept where the player likes: the app's own folder goes with the app
        // when it is uninstalled (SaveExport).
        saves = new Button(this); saves.setText(Say.text("Export saves")); saves.setAllCaps(false); view.addView(saves);
        saves.setOnClickListener(v -> pick(new Intent(Intent.ACTION_CREATE_DOCUMENT).setType("application/zip")
            .addCategory(Intent.CATEGORY_OPENABLE).putExtra(Intent.EXTRA_TITLE, "double-dash-saves.zip"), EXPORT_SAVES));
        // And that zip read back, on this phone or another (SaveImport). Not under a running game,
        // which would write its own saves over them.
        restore = new Button(this); restore.setText(Say.text("Import saves")); restore.setAllCaps(false); view.addView(restore);
        restore.setOnClickListener(v -> {
            if (gameRunning()) {
                message(Say.text("Close the game first"), Say.text("The game is still open. Quit it from its settings menu, then import the saves."));
                return;
            }
            new AlertDialog.Builder(this).setTitle(Say.text("Import saves"))
                .setMessage(Say.text("Choose a zip made by Export saves, or one save of the game (.gci). Its saves and settings replace the ones here; the replaced files are kept in the app's before-restore folder."))
                .setPositiveButton(Say.text("Choose the file"), (dialog, which) -> pick(
                    new Intent(Intent.ACTION_OPEN_DOCUMENT).setType("*/*").addCategory(Intent.CATEGORY_OPENABLE), IMPORT_SAVES))
                .setNegativeButton(Say.text("Cancel"), null).show();
        });
        android.widget.ScrollView scroll = new android.widget.ScrollView(this);
        scroll.addView(view); setContentView(scroll);
        // Android 15 draws apps under the status bar, the navigation bar and a camera's cut-out.
        scroll.setOnApplyWindowInsetsListener((v, insets) -> {
            android.graphics.Insets bars = insets.getInsets(
                android.view.WindowInsets.Type.systemBars() | android.view.WindowInsets.Type.displayCutout());
            v.setPadding(bars.left, bars.top, bars.right, bars.bottom);
            return android.view.WindowInsets.CONSUMED;
        });
        // CI's check of the toolchain in an emulator (a debug APK only): see DeviceBuild.selfTest.
        // Once per launch: not again when the activity is recreated (a rotation, say).
        if (BuildConfig.DEBUG && state == null && getIntent().getBooleanExtra("qilin.selftest", false)) {
            String run = getIntent().getStringExtra("qilin.selftest.run");
            selfTest(run != null && run.matches("[0-9-]{1,64}") ? " " + run : "");
        }
    }
    // A percentage kept in the controls' preferences, in steps of 5.
    private void slider(LinearLayout view, android.content.SharedPreferences preferences, String name, String key, int least, int most) {
        TextView words = new TextView(this); view.addView(words);
        android.widget.SeekBar bar = new android.widget.SeekBar(this); bar.setContentDescription(name); view.addView(bar);
        int now = Math.max(least, Math.min(most, preferences.getInt(key, 100)));
        words.setText(name + ": " + now + "%");
        bar.setMax((most - least) / 5); bar.setProgress((now - least) / 5);
        bar.setOnSeekBarChangeListener(new android.widget.SeekBar.OnSeekBarChangeListener() {
            @Override public void onProgressChanged(android.widget.SeekBar b, int step, boolean byPlayer) {
                words.setText(name + ": " + (least + step * 5) + "%");
                if (byPlayer) preferences.edit().putInt(key, least + step * 5).apply();
            }
            @Override public void onStartTrackingTouch(android.widget.SeekBar b) {}
            @Override public void onStopTrackingTouch(android.widget.SeekBar b) {}
        });
    }
    private void selfTest(String runMarker) {
        if (busy) return;
        start("Self-test…", true);
        Context app = getApplicationContext();
        new Thread(() -> {
            String result;
            try {
                DeviceBuild.selfTest(app, LauncherActivity::progress);
                result = "SELFTEST OK" + runMarker + "\n";
            } catch (Exception e) {
                result = "SELFTEST FAILED" + runMarker + ": " + e + "\n";
            }
            try {
                java.nio.file.Files.write(DeviceBuild.log(app).toPath(), result.getBytes(java.nio.charset.StandardCharsets.UTF_8),
                    java.nio.file.StandardOpenOption.CREATE, java.nio.file.StandardOpenOption.APPEND);
            } catch (java.io.IOException ignored) {}
            String shown = result.trim();
            main.post(() -> { busy = false; WorkService.stop(); if (current != null) { current.update(); current.status.setText(shown); } });
        }, "self-test").start();
    }
    // The game was built here and its disc's copy is on the shared storage, which Android doesn't give now. The app
    // asked for the disc again, as if it had never been there.
    private boolean storageAway() {
        return getExternalFilesDir(null) == null && DeviceBuild.library(this).isFile();
    }
    static final String STORAGE_AWAY = "The device's storage isn't available right now, and the game is on it. If this stays so, restart the device.";
    private void update() {
        // The screen stays on while a copy or build runs: a phone that goes to sleep stops the
        // app's work, and Android may close it in the background, losing the build.
        if (busy) getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        else getWindow().clearFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        choose.setEnabled(!busy); log.setEnabled(!busy); saves.setEnabled(!busy); restore.setEnabled(!busy);
        remove.setEnabled(!busy && discFile(this).isFile());
        stop.setVisibility(busy && work != null ? android.view.View.VISIBLE : android.view.View.GONE);
        stop.setEnabled(!stopped);
        if (busy) { play.setEnabled(false); status.setText(Say.text(busyStatus)); return; }
        boolean supported = hasVulkan13();
        boolean imported = discFile(this).isFile();
        boolean ready = imported && DeviceBuild.ready(this), away = !imported && storageAway();
        if (away) choose.setEnabled(false);
        status.setText(Say.text(!supported ? Troubleshooting.vulkanMissing(vulkan)
            : ready ? "Ready to play" : imported ? buildStatus()
            : away ? STORAGE_AWAY : "Choose your game to get started"));
        choose.setText(Say.text(imported ? "Change game image" : "Choose game image"));
        play.setText(Say.text(DeviceBuild.installed(this) && !ready ? "Build game" : "Play"));
        play.setEnabled(supported && imported && presentation.canLaunch());
    }

    private String buildStatus() {
        if (DeviceBuild.halfBuilt(this)) return "The build was interrupted: Build game goes on from there";
        if (DeviceBuild.library(this).isFile()) return "Tap Build game to rebuild for this app version. Your saves and settings are kept.";
        return "Ready to build your game";
    }
    // The image's copy and the build take gigabytes, and only removing the app, with its saves, freed them.
    // The game still running: said, and true.
    private boolean gameOpen() {
        if (!gameRunning()) return false;
        message(Say.text("Close the game first"), Say.text("The game is still open. Quit it from its settings menu first."));
        return true;
    }
    private void confirmRemove() {
        if (busy || gameOpen()) return;
        long mb = (discFile(this).length() + DeviceBuild.library(this).length()) / (1024 * 1024);
        new AlertDialog.Builder(this).setTitle(Say.text("Remove the game?"))
            .setMessage(Say.text("The app's copy of the game image and the build are taken off this device (about " + mb + " MB). Your saves and "
                + "settings are kept: choose the game image again to play on."))
            .setPositiveButton(Say.text("Remove"), (d, which) -> removeGame()).setNegativeButton(Say.text("Cancel"), null).show();
    }
    private void removeGame() {
        if (busy) return;
        Context app = getApplicationContext();
        start("Removing the game…", false);
        new Thread(() -> {
            try {
                DeviceBuild.removeGame(app, importDestination(app));
                AppLog.event(app, "the game was removed by the player");
                finished("Game removed", "Your saves and settings are kept.");
            } catch (Exception e) {
                AppLog.event(app, "removing the game failed: " + Troubleshooting.describe(e));
                finished("Could not remove the game", Troubleshooting.errorText(e));
            }
        }, "game-remove").start();
    }
    private void buildGame() {
        if (busy) return;
        Context app = getApplicationContext();
        stopped = false;
        work = new Thread(() -> {
            try {
                DeviceBuild.build(app, LauncherActivity::progress);
                AppLog.event(app, "the build finished");
                finished(null, null);
            } catch (Exception e) {
                if (stopped) {
                    Thread.interrupted();  // (cleared, for the log)
                    AppLog.event(app, "the build was stopped by the player");
                    finished("Build stopped", "What is already compiled is kept: tap Build game to go on from there.");
                    return;
                }
                AppLog.event(app, "the build failed: " + Troubleshooting.describe(e));
                finished("Could not build the game", Troubleshooting.errorText(e));
            }
        }, "device-build");
        start("Starting the build…", true);
        work.start();
    }
    // The game, told whether to show the touch controls: the game runs in a process of its own
    // (:game), which read "Use touch controls" from its own copy of the preferences file, and a
    // change made just before Play (written to the file in the background, apply()) could reach it
    // too late, the game starting with the old setting.
    private Intent gameIntent() {
        android.content.SharedPreferences controls = getSharedPreferences("controls", MODE_PRIVATE);
        return new Intent(this, GameActivity.class)
            .putExtra(GameActivity.TOUCH, controls.getBoolean("touch", true))
            .putExtra(GameActivity.TOUCH_SIZE, controls.getInt("touch-size", 100))
            .putExtra(GameActivity.TOUCH_OPACITY, controls.getInt("touch-opacity", 100))
            .putExtra(GameActivity.TOUCH_PLACES, controls.getString("touch-places", null))
            .putExtra(GameActivity.TOUCH_BUZZ, controls.getBoolean("touch-buzz", false));
    }
    // Android's own file screen. (A few devices have none: that closed the app.)
    private void pick(Intent intent, int request) {
        try {
            startActivityForResult(intent, request);
        } catch (android.content.ActivityNotFoundException e) {
            AppLog.event(this, "no file screen: " + e.getMessage());
            message(Say.text("No file screen"), Say.text("This device has no app to choose or save files with. Turn on or install Android's Files app, then try again."));
        }
    }
    // Room for the copy, before it starts. Android counts the space its cached data holds (other
    // apps', freed when asked) as taken: the free space alone refused a copy that fits once that
    // cache is cleared. What can be allocated is checked, then the system asked to free that much.
    private static void makeRoom(Context c, File folder, long size) throws java.io.IOException {
        if (folder == null || size < 0) return;
        long free = folder.getUsableSpace();
        android.os.storage.StorageManager storage = c.getSystemService(android.os.storage.StorageManager.class);
        java.util.UUID volume = null;
        if (storage != null) {
            try {
                volume = storage.getUuidForPath(folder);
                free = Math.max(free, storage.getAllocatableBytes(volume));
            } catch (java.io.IOException e) {
                android.util.Log.w("QilinImport", "Cannot ask what storage can be freed", e);
                volume = null;
            }
        }
        String shortfall = Troubleshooting.spaceShortfall(size, free);
        if (shortfall != null) throw new java.io.IOException(shortfall);
        long needed = size + Troubleshooting.SPARE;
        if (volume != null && folder.getUsableSpace() < needed) storage.allocateBytes(volume, needed);
    }
    // The game's own process (:game) is there.
    private boolean gameRunning() {
        android.app.ActivityManager manager = getSystemService(android.app.ActivityManager.class);
        java.util.List<android.app.ActivityManager.RunningAppProcessInfo> all = manager != null ? manager.getRunningAppProcesses() : null;
        if (all != null)
            for (android.app.ActivityManager.RunningAppProcessInfo p : all)
                if (p.processName != null && p.processName.endsWith(":game")) return true;
        return false;
    }
    private boolean foreground() {
        return resumed && current == this && !isFinishing() && !isDestroyed();
    }
    private void launchGame() {
        if (!presentation.beginLaunch(foreground())) return;
        startGame(80);
    }
    private Runnable waiting;  // for the last game's end

    // The game just left takes some seconds to end (its save is written last), and one started in its process
    // meanwhile ended with it: that end is waited for, eight seconds at most.
    private void startGame(int looks) {
        waiting = null;
        if (busy) { presentation.resume(); return; }
        play.setEnabled(false);
        if (looks > 0 && gameRunning()) {
            status.setText(Say.text("The last game is still ending…"));
            waiting = () -> startGame(looks - 1);
            play.postDelayed(waiting, 100);
            return;
        }
        startActivity(gameIntent());
    }
    // The game's reset (or a save restore) ends the game's process after writing this file
    // (mkdd/src/restart.cpp): the game is opened again rather than leaving the player here.
    static File restartMarker(Context c) { return new File(c.getFilesDir(), "restart-game"); }
    @Override protected void onResume() {
        super.onResume();
        WorkService.seen(this);
        current = this;
        resumed = true;
        presentation.resume();
        refreshPresentation();
        main.postDelayed(this::tellGameExit, 1000);  // (Android notes a process's end a moment after it)
    }
    // A game that has just stopped by itself, said once.
    private void tellGameExit() {
        if (!foreground()) return;
        java.util.List<android.app.ApplicationExitInfo> runs = GameExit.last(this);
        if (runs.isEmpty()) return;
        android.app.ApplicationExitInfo run = runs.get(0);
        android.content.SharedPreferences seen = getSharedPreferences("launcher", MODE_PRIVATE);
        if (run.getTimestamp() <= seen.getLong("exit", 0)) return;
        seen.edit().putLong("exit", run.getTimestamp()).apply();
        String text = GameExit.text(run.getReason(), run.getStatus(), run.getImportance());
        if (text.isEmpty() || System.currentTimeMillis() - run.getTimestamp() >= 10 * 60 * 1000) return;
        AppLog.event(this, "the game ended by itself (reason " + run.getReason() + ", status " + run.getStatus() + ")");
        message(Say.text("The game stopped"), Say.text(text));
    }
    private void refreshPresentation() {
        if (!foreground()) return;
        if (presentation.takeRestart(restartMarker(this), true, busy,
                () -> hasVulkan13() && discFile(this).isFile() && DeviceBuild.ready(this))) {
            AppLog.event(this, "the game reset itself: opening it again");
            launchGame();
            return;
        }
        update();
        LauncherPresentation.Message shown = presentation.takeMessage(true);
        if (shown != null) message(shown.title, shown.text);
    }
    @Override protected void onPause() {
        play.removeCallbacks(waiting);
        resumed = false;
        super.onPause();
    }
    @Override protected void onDestroy() {
        if (current == this) current = null;
        super.onDestroy();
    }
    // The picked file's size, as its provider tells it (-1: not told).
    private static long selectedSize(Context context, Uri uri) {
        try (Cursor c = context.getContentResolver().query(uri, new String[] {OpenableColumns.SIZE}, null, null, null)) {
            if (c != null && c.moveToFirst() && !c.isNull(0)) return c.getLong(0);
        } catch (RuntimeException ignored) {}
        return -1;
    }
    private void message(String title, String text) {
        // A build or copy can end after Android has closed this screen (the app left during a long
        // build): a dialog on a closed screen would crash the app.
        if (isFinishing() || isDestroyed()) return;
        new AlertDialog.Builder(this).setTitle(title).setMessage(text).setPositiveButton(Say.text("OK"), null).show();
    }
    @Override protected void onActivityResult(int request, int result, Intent data) {
        super.onActivityResult(request, result, data);
        if (result != RESULT_OK || data == null || data.getData() == null) return;
        if (busy || (request != IMPORT && request != EXPORT_LOG && request != EXPORT_SAVES && request != IMPORT_SAVES)) return;
        Uri uri = data.getData();
        stopped = false;
        String what = request == IMPORT ? "Copying your game image…" : request == EXPORT_SAVES ? "Exporting your saves…" : request == IMPORT_SAVES ? "Importing your saves…" : "Saving the troubleshooting log…";
        Context app = getApplicationContext();
        Thread copying = new Thread(() -> {
            try {
                if (request == IMPORT) {
                    File destination = importDestination(app);
                    long size = selectedSize(app, uri);
                    DeviceBuild.clearStaleImports(app, destination, "disc.importing");
                    // The whole image is copied before the old one goes: it must fit beside it.
                    File folder = destination.getParentFile();
                    if (size > 0) DeviceBuild.clearKept(app, folder, size + Troubleshooting.SPARE);
                    makeRoom(app, folder, size);
                    DeviceBuild.importImage(app, destination, "disc.importing", temporary -> {
                        try (InputStream in = app.getContentResolver().openInputStream(uri);
                             OutputStream out = new FileOutputStream(temporary)) {
                            if (in == null) throw new java.io.IOException("Cannot open the selected file.");
                            byte[] buffer = new byte[1024 * 1024];
                            int n, first = 0;
                            while (first < Troubleshooting.IMAGE_HEAD && (n = in.read(buffer, first, buffer.length - first)) > 0) first += n;
                            String wrong = Troubleshooting.wrongImage(buffer, first);
                            if (wrong != null) throw new java.io.IOException(wrong);
                            out.write(buffer, 0, first);
                            long copied = first, shown = -1, lastUpdate = 0;
                            while ((n = in.read(buffer)) != -1) {
                                if (stopped) throw new InterruptedException("The copy was stopped.");
                                out.write(buffer, 0, n);
                                copied += n;
                                long units = copied / (8 * 1024 * 1024);
                                if (units == shown) continue;
                                long now = System.nanoTime();
                                // Don't flood the main thread and notification service on fast storage.
                                if (shown >= 0 && now - lastUpdate < 125_000_000L) continue;
                                shown = units;
                                lastUpdate = now;
                                progress(Troubleshooting.copyProgress(copied, size));
                            }
                            // Some cloud and USB providers end the stream early instead of failing:
                            // a shortened image would only fail later, when the game reads it.
                            if (size > 0 && copied != size)
                                throw new java.io.IOException("The copy ended early (" + copied + " of " + size + " bytes). Choose the image again.");
                        }
                        if (DeviceBuild.installed(app)) {
                            progress("Checking your game image…");
                            DeviceBuild.checkDisc(app, temporary);
                        }
                    });
                    AppLog.event(app, "a game image was copied (" + size + " bytes)");
                } else if (request == EXPORT_SAVES) {
                    int files;
                    try (OutputStream out = app.getContentResolver().openOutputStream(uri, "wt")) {
                        if (out == null) throw new java.io.IOException("Cannot write the saves' file.");
                        files = SaveExport.write(new File(app.getFilesDir(), "qilin/mkdd"), "qilin/mkdd/", out);
                    }
                    AppLog.event(app, "saves exported (" + files + " files)");
                    finished(files == 0 ? "No saves yet" : "Saves exported",
                        files == 0 ? "The game hasn't saved anything yet: play it first." : files + " files saved in the zip: the memory cards (.gci, which Dolphin reads too), previous saves and settings.");
                    return;
                } else if (request == IMPORT_SAVES) {
                    int files;
                    try (InputStream in = app.getContentResolver().openInputStream(uri)) {
                        if (in == null) throw new java.io.IOException("Cannot open the saves' file.");
                        files = SaveImport.read(in, app.getFilesDir().toPath(), "qilin/mkdd/",
                            new java.text.SimpleDateFormat("yyyy-MM-dd HH-mm-ss", java.util.Locale.ROOT).format(new java.util.Date()));
                    }
                    AppLog.event(app, "saves imported (" + files + " files)");
                    finished("Saves imported", files == 1 ? "One file restored. The game uses it the next time you play." : files + " files restored. The game uses them the next time you play.");
                    return;
                } else {
                    try (OutputStream out = app.getContentResolver().openOutputStream(uri, "wt")) {
                        if (out == null) throw new java.io.IOException("Cannot write the log.");
                        AppLog.save(app, out);
                    }
                }
                finished(null, null);
            } catch (Exception e) {
                if (stopped && request == IMPORT) {
                    Thread.interrupted();  // (cleared, for the log)
                    AppLog.event(app, "the image copy was stopped by the player");
                    finished("Copy stopped", "The game image that was here before, if any, is still in place.");
                    return;
                }
                AppLog.event(app, (request == IMPORT ? "the image copy failed: " : request == EXPORT_SAVES ? "exporting saves failed: " : request == IMPORT_SAVES ? "importing saves failed: " : "saving the log failed: ")
                    + Troubleshooting.describe(e));
                finished(request == IMPORT ? "Could not copy the game image" : request == EXPORT_SAVES ? "Could not export the saves" : request == IMPORT_SAVES ? "Could not import the saves" : "Could not save the troubleshooting log",
                    Troubleshooting.errorText(e));
            }
        }, "disc-copy");
        work = request == IMPORT ? copying : null;  // (the others take a moment: no Stop)
        start(what, request == IMPORT, WorkNote.COPY);
        copying.start();
    }
}
