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
    private static final int IMPORT = 1, EXPORT_LOG = 2;
    private Button play, choose, log;
    private TextView status;
    // A copy, build or self-test runs on its own thread and can outlast this screen (Android
    // re-creates it, or the player leaves and comes back): its state is the process's, and its
    // progress and result go to whichever screen is shown then (main thread only).
    private static boolean busy;
    private static String busyStatus = "";
    private static String[] pendingMessage;  // {title, text}: a result that came while no screen was shown
    private static LauncherActivity current;
    private static final Handler main = new Handler(Looper.getMainLooper());
    private static void progress(String text) {
        main.post(() -> {
            busyStatus = text;
            if (current != null && busy) current.status.setText(text);
        });
    }
    private static void finished(String title, String text) {
        main.post(() -> {
            busy = false;
            busyStatus = "";
            if (current == null) {
                if (title != null) pendingMessage = new String[] {title, text};
                return;
            }
            current.update();
            if (title != null) current.message(title, text);
        });
    }
    private static void start(String text) {
        busy = true;
        busyStatus = text;
        if (current != null) current.update();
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
        super.onCreate(state);
        current = this;
        LinearLayout view = new LinearLayout(this);
        view.setOrientation(LinearLayout.VERTICAL);
        int pad = Math.round(20 * getResources().getDisplayMetrics().density);
        view.setPadding(pad, pad, pad, pad);
        TextView title = new TextView(this);
        title.setText("Double Dash"); title.setTextSize(28);
        title.setTypeface(null, android.graphics.Typeface.BOLD); view.addView(title);
        TextView notice = new TextView(this);
        notice.setText("Experimental Android build\nAndroid 13+ · ARM64 · Vulkan 1.3");
        notice.setTextSize(14); notice.setPadding(0, 8, 0, pad); view.addView(notice);
        status = new TextView(this); status.setTextSize(18);
        status.setTypeface(null, android.graphics.Typeface.BOLD); view.addView(status);
        TextView instruction = new TextView(this);
        instruction.setText(DeviceBuild.installed(this)
            ? "Choose your own USA game image. The app will copy it and build the game on this device."
            : "Choose the same USA game image you used on your PC. It is saved on this phone, so allow space for a full copy.");
        instruction.setPadding(0, 8, 0, 12); view.addView(instruction);
        choose = new Button(this); choose.setAllCaps(false); view.addView(choose);
        choose.setOnClickListener(v -> {
            Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT).setType("*/*").addCategory(Intent.CATEGORY_OPENABLE);
            startActivityForResult(i, IMPORT);
        });
        play = new Button(this); play.setText("Play"); play.setAllCaps(false); view.addView(play);
        play.setOnClickListener(v -> {
            if (DeviceBuild.ready(this)) startActivity(new Intent(this, GameActivity.class));
            else buildGame();
        });
        android.content.SharedPreferences preferences = getSharedPreferences("controls", MODE_PRIVATE);
        CheckBox touch = new CheckBox(this); touch.setText("Use touch controls");
        touch.setChecked(preferences.getBoolean("touch", true)); view.addView(touch);
        touch.setOnCheckedChangeListener((button, checked) -> preferences.edit().putBoolean("touch", checked).apply());
        Button help = new Button(this); help.setText("Controls & setup help"); help.setAllCaps(false); view.addView(help);
        help.setOnClickListener(v -> message("Playing Double Dash",
            (DeviceBuild.installed(this)
              ? "Choose your own USA GM4E01 revision 0 image (ISO, GCM, CISO, GCZ, RVZ or WIA; the European GM4P01 revision 0 is taken too, unchecked) and tap Build game. The app copies it, so it needs that much free space. Keep the app open during the build: the screen stays on meanwhile.\n\n"
              : "Game image: choose your own USA GM4E01 revision 0 image (ISO, GCM, CISO, GCZ, RVZ or WIA; or the European GM4P01 revision 0, unchecked), the same one used to create this app.\n\n")
            + "Touch driving accelerates automatically. Hold B during the countdown to release the accelerator, then let go at your boost timing. B also brakes. Drift handles drifting; Item uses an item; Swap switches characters.\n\n"
            + "In game menus, steer to choose and tap Confirm; B goes back. Tap Settings in-game for the touch-operated settings menu.\n\n"
            + "Switch off touch controls to use a controller. Settings stays available either way.\n\n"
            + "Back opens the settings menu (Quit the game is there). The game's reset and restoring a save close the game for a moment and open it again. Device testing is still needed."));
        log = new Button(this); log.setText("Save troubleshooting log"); log.setAllCaps(false); view.addView(log);
        // Everything in one file (AppLog.save): this phone, the app's events, the build's and the
        // game's logs, and the app's logcat. Always there, even before a build.
        log.setOnClickListener(v -> startActivityForResult(new Intent(Intent.ACTION_CREATE_DOCUMENT).setType("text/plain")
            .addCategory(Intent.CATEGORY_OPENABLE).putExtra(Intent.EXTRA_TITLE, "double-dash-troubleshooting.txt"), EXPORT_LOG));
        android.widget.ScrollView scroll = new android.widget.ScrollView(this);
        scroll.addView(view); setContentView(scroll);
        update();
        // CI's check of the toolchain in an emulator (a debug APK only): see DeviceBuild.selfTest.
        // Once per launch: not again when the activity is recreated (a rotation, say).
        if (BuildConfig.DEBUG && state == null && getIntent().getBooleanExtra("qilin.selftest", false)) selfTest();
    }
    private void selfTest() {
        if (busy) return;
        start("Self-test…");
        Context app = getApplicationContext();
        new Thread(() -> {
            String result;
            try {
                DeviceBuild.selfTest(app, LauncherActivity::progress);
                result = "SELFTEST OK\n";
            } catch (Exception e) {
                result = "SELFTEST FAILED: " + e + "\n";
            }
            try {
                java.nio.file.Files.write(DeviceBuild.log(app).toPath(), result.getBytes(java.nio.charset.StandardCharsets.UTF_8),
                    java.nio.file.StandardOpenOption.CREATE, java.nio.file.StandardOpenOption.APPEND);
            } catch (java.io.IOException ignored) {}
            String shown = result.trim();
            main.post(() -> { busy = false; if (current != null) { current.update(); current.status.setText(shown); } });
        }, "self-test").start();
    }
    private void update() {
        // The screen stays on while a copy or build runs: a phone that goes to sleep stops the
        // app's work, and Android may close it in the background, losing the build.
        if (busy) getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        else getWindow().clearFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        choose.setEnabled(!busy); log.setEnabled(!busy);
        if (busy) { play.setEnabled(false); status.setText(busyStatus); return; }
        boolean supported = hasVulkan13();
        boolean imported = discFile(this).isFile();
        boolean ready = imported && DeviceBuild.ready(this);
        status.setText(!supported ? Troubleshooting.vulkanMissing(vulkan)
            : ready ? "Ready to play" : imported ? "Ready to build your game" : "Choose your game to get started");
        choose.setText(discFile(this).isFile() ? "Change game image" : "Choose game image");
        play.setText(DeviceBuild.installed(this) && !ready ? "Build game" : "Play");
        play.setEnabled(supported && imported);
    }
    private void buildGame() {
        if (busy) return;
        start("Starting the build…");
        Context app = getApplicationContext();
        new Thread(() -> {
            try {
                DeviceBuild.build(app, LauncherActivity::progress);
                AppLog.event(app, "the build finished");
                finished(null, null);
            } catch (Exception e) {
                AppLog.event(app, "the build failed: " + Troubleshooting.describe(e));
                finished("Could not build the game", Troubleshooting.errorText(e));
            }
        }, "device-build").start();
    }
    // The game's reset (or a save restore) ends the game's process after writing this file
    // (mkdd/src/restart.cpp): the game is opened again rather than leaving the player here.
    static File restartMarker(Context c) { return new File(c.getFilesDir(), "restart-game"); }
    @Override protected void onResume() {
        super.onResume();
        current = this;
        File restart = restartMarker(this);
        if (restart.isFile() && restart.delete() && !busy && hasVulkan13() && discFile(this).isFile() && DeviceBuild.ready(this)) {
            AppLog.event(this, "the game reset itself: opening it again");
            startActivity(new Intent(this, GameActivity.class));
            return;
        }
        update();
        if (pendingMessage != null) {
            String[] shown = pendingMessage;
            pendingMessage = null;
            message(shown[0], shown[1]);
        }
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
        new AlertDialog.Builder(this).setTitle(title).setMessage(text).setPositiveButton("OK", null).show();
    }
    @Override protected void onActivityResult(int request, int result, Intent data) {
        super.onActivityResult(request, result, data);
        if (result != RESULT_OK || data == null || data.getData() == null) return;
        if (busy || (request != IMPORT && request != EXPORT_LOG)) return;
        Uri uri = data.getData();
        start(request == IMPORT ? "Copying your game image…" : "Saving the troubleshooting log…");
        Context app = getApplicationContext();
        new Thread(() -> {
            try {
                if (request == IMPORT) {
                    File destination = importDestination(app);
                    long size = selectedSize(app, uri);
                    // The whole image is copied before the old one goes: it must fit beside it.
                    File folder = destination.getParentFile();
                    String shortfall = Troubleshooting.spaceShortfall(size, folder != null ? folder.getUsableSpace() : -1);
                    if (shortfall != null) throw new java.io.IOException(shortfall);
                    DeviceBuild.importImage(app, destination, "disc.importing", temporary -> {
                        try (InputStream in = app.getContentResolver().openInputStream(uri);
                             OutputStream out = new FileOutputStream(temporary)) {
                            if (in == null) throw new java.io.IOException("Cannot open the selected file.");
                            byte[] buffer = new byte[1024 * 1024]; int n; long copied = 0, shown = -1;
                            while ((n = in.read(buffer)) != -1) {
                                out.write(buffer, 0, n); copied += n;
                                long mb = copied / (1024 * 1024);
                                if (mb / 8 != shown) {
                                    shown = mb / 8;
                                    progress(Troubleshooting.copyProgress(copied, size));
                                }
                            }
                        }
                        if (DeviceBuild.installed(app)) {
                            progress("Checking your game image…");
                            DeviceBuild.checkDisc(app, temporary);
                        }
                    });
                    AppLog.event(app, "a game image was copied (" + size + " bytes)");
                } else {
                    try (OutputStream out = app.getContentResolver().openOutputStream(uri)) {
                        if (out == null) throw new java.io.IOException("Cannot write the log.");
                        AppLog.save(app, out);
                    }
                }
                finished(null, null);
            } catch (Exception e) {
                AppLog.event(app, (request == IMPORT ? "the image copy failed: " : "saving the log failed: ") + Troubleshooting.describe(e));
                finished(request == IMPORT ? "Could not copy the game image" : "Could not save the troubleshooting log", Troubleshooting.errorText(e));
            }
        }, "disc-copy").start();
    }
}
