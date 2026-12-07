package io.github.qilin1066.mkdd;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.Context;
import android.content.Intent;
import android.content.pm.FeatureInfo;
import android.content.pm.PackageManager;
import android.net.Uri;
import android.os.Bundle;
import android.widget.Button;
import android.widget.CheckBox;
import android.widget.LinearLayout;
import android.widget.TextView;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.file.Files;
import java.nio.file.StandardCopyOption;

public final class LauncherActivity extends Activity {
    private static final int IMPORT = 1, EXPORT_LOG = 2;
    private Button play, choose, log;
    private boolean copying;
    private TextView status;
    static File discFile(Context c) {
        File dir = c.getExternalFilesDir(null);
        return new File(dir != null ? dir : c.getFilesDir(), "disc.iso");
    }
    private boolean hasVulkan13() {
        for (FeatureInfo f : getPackageManager().getSystemAvailableFeatures())
            if (PackageManager.FEATURE_VULKAN_HARDWARE_VERSION.equals(f.name) && f.version >= 0x00403000) return true;
        return false;
    }
    @Override public void onCreate(Bundle state) {
        super.onCreate(state);
        LinearLayout view = new LinearLayout(this);
        view.setOrientation(LinearLayout.VERTICAL);
        int pad = Math.round(20 * getResources().getDisplayMetrics().density);
        view.setPadding(pad, pad, pad, pad);
        TextView notice = new TextView(this);
        notice.setText("Double Dash — experimental Android build\n\n"
            + "Requires Android 13 or newer, a 64-bit ARM device, and a GPU driver supporting Vulkan 1.3. "
            + "Device testing is still needed.\n\n"
            + "Touch controls or a controller can be used. Tap Settings in-game to open the F1 menu; its controls accept touch. "
            + "Import your own USA GM4E01 revision 0 disc image (.iso, .gcm or .ciso), the same disc used to build this APK. "
            + "Import makes a local copy and needs space for it. No game data is included.\n\n"
            + "Reset and save restoration close the app; open it again to restart.\n");
        view.addView(notice);
        android.content.SharedPreferences preferences = getSharedPreferences("controls", MODE_PRIVATE);
        CheckBox touch = new CheckBox(this); touch.setText("Touch driving controls");
        touch.setChecked(preferences.getBoolean("touch", true)); view.addView(touch);
        touch.setOnCheckedChangeListener((button, checked) -> preferences.edit().putBoolean("touch", checked).apply());
        TextView help = new TextView(this);
        help.setText("Touch driving auto-accelerates. Hold B before the start countdown to release the accelerator, then let B go at your boost timing. "
            + "B also brakes while driving. Use Drift to drift. Steer to choose in game menus, then tap Confirm; B goes back. "
            + "Settings stays accessible by touch with driving controls switched off.\n");
        view.addView(help);
        status = new TextView(this);
        view.addView(status);
        choose = new Button(this); choose.setText("Import disc image"); view.addView(choose);
        choose.setOnClickListener(v -> {
            Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT).setType("*/*").addCategory(Intent.CATEGORY_OPENABLE);
            startActivityForResult(i, IMPORT);
        });
        play = new Button(this); play.setText("Play"); view.addView(play);
        play.setOnClickListener(v -> startActivity(new Intent(this, GameActivity.class)));
        log = new Button(this); log.setText("Export last run's log"); view.addView(log);
        log.setOnClickListener(v -> {
            if (!logFile().isFile()) { message("No log yet", "Start the game first."); return; }
            startActivityForResult(new Intent(Intent.ACTION_CREATE_DOCUMENT).setType("text/plain")
                .addCategory(Intent.CATEGORY_OPENABLE).putExtra(Intent.EXTRA_TITLE, "mkdd.log"), EXPORT_LOG);
        });
        android.widget.ScrollView scroll = new android.widget.ScrollView(this);
        scroll.addView(view); setContentView(scroll);
        update();
    }
    private File logFile() { return new File(getFilesDir(), "qilin/mkdd/mkdd.log"); }
    private void update() {
        choose.setEnabled(!copying); log.setEnabled(!copying);
        if (copying) { play.setEnabled(false); return; }
        boolean supported = hasVulkan13();
        status.setText(!supported ? "Vulkan 1.3 is not advertised by this device. Play is unavailable."
            : discFile(this).isFile() ? "Disc imported. Choose touch controls or connect a controller, then press Play." : "Import your disc image to start.");
        play.setEnabled(supported && discFile(this).isFile());
    }
    private void message(String title, String text) {
        new AlertDialog.Builder(this).setTitle(title).setMessage(text).setPositiveButton("OK", null).show();
    }
    @Override protected void onActivityResult(int request, int result, Intent data) {
        super.onActivityResult(request, result, data);
        if (result != RESULT_OK || data == null || data.getData() == null) return;
        if (copying) return;
        Uri uri = data.getData();
        copying = true; update();
        status.setText(request == IMPORT ? "Copying disc image…" : "Exporting log…");
        new Thread(() -> {
            File temporary = new File(discFile(this).getParentFile(), "disc.importing");
            try {
                if (request == IMPORT) {
                    try (InputStream in = getContentResolver().openInputStream(uri);
                         OutputStream out = new FileOutputStream(temporary)) {
                        if (in == null) throw new java.io.IOException("Cannot open the selected file.");
                        byte[] buffer = new byte[1024 * 1024]; int n;
                        while ((n = in.read(buffer)) != -1) out.write(buffer, 0, n);
                    }
                    Files.move(temporary.toPath(), discFile(this).toPath(), StandardCopyOption.REPLACE_EXISTING);
                } else if (request == EXPORT_LOG) {
                    try (InputStream in = new FileInputStream(logFile());
                         OutputStream out = getContentResolver().openOutputStream(uri)) {
                        if (out == null) throw new java.io.IOException("Cannot write the log.");
                        byte[] buffer = new byte[65536]; int n;
                        while ((n = in.read(buffer)) != -1) out.write(buffer, 0, n);
                    }
                }
                runOnUiThread(() -> { copying = false; update(); });
            } catch (Exception e) {
                if (request == IMPORT) temporary.delete();
                runOnUiThread(() -> { copying = false; update(); message("Could not complete the copy", e.toString()); });
            }
        }, "disc-copy").start();
    }
}
