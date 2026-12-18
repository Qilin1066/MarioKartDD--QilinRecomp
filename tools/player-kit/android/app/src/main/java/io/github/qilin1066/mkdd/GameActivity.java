package io.github.qilin1066.mkdd;

import org.libsdl.app.SDLActivity;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.graphics.Insets;
import android.graphics.Color;
import android.content.res.ColorStateList;
import android.view.ViewGroup;
import android.view.WindowInsets;
import android.widget.Button;
import android.widget.RelativeLayout;

public final class GameActivity extends SDLActivity {
    static native void nativeTouch(int buttons, int x, int y);
    static native void nativeConfigure(boolean touch);
    static native void nativeResumed(boolean resumed);
    static native int nativeUiState();
    static native void nativeSettings();
    private TouchControls controls;
    private Button settings;
    private final Handler handler = new Handler(Looper.getMainLooper());
    private final Runnable refresh = new Runnable() {
        @Override public void run() {
            if (controls == null || isFinishing()) return;
            int state=nativeUiState();
            boolean open = (state & 1) != 0;
            controls.setState(open,(state & 2) != 0);
            String caption=open ? "Close" : "Settings";
            if (!caption.contentEquals(settings.getText())) settings.setText(caption);
            handler.postDelayed(this,33);
        }
    };
    // SDL's activity runs the game once per process: created again in the same process (Android
    // re-creating the screen), SDL ends the process at once (SDLActivity.onCreate), which looks
    // like the app not opening. The manifest's configChanges keep that rare; this says when.
    private static boolean created;
    @Override protected void onCreate(Bundle state) {
        AppLog.catchErrors(this);
        if (created) AppLog.event(this, "the game's screen was created again in the same process: SDL closes the app (open it again)");
        else AppLog.event(this, "the game starts: " + LauncherActivity.discFile(this).getAbsolutePath());
        created = true;
        super.onCreate(state);
        if (mLayout == null) {
            AppLog.event(this, "SDL couldn't start the game (its library didn't load, or the screen was re-created)");
            return;
        }
        boolean enabled = getSharedPreferences("controls", MODE_PRIVATE).getBoolean("touch", true);
        nativeConfigure(enabled);
        controls = new TouchControls(this, enabled);
        mLayout.addView(controls, new ViewGroup.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
        float density=getResources().getDisplayMetrics().density;
        settings=new Button(this); settings.setText("Settings"); settings.setAllCaps(false); settings.setTextSize(12);
        settings.setFocusable(false); settings.setTextColor(Color.WHITE);
        settings.setBackgroundTintList(ColorStateList.valueOf(Color.argb(185,24,28,35)));
        RelativeLayout.LayoutParams position=new RelativeLayout.LayoutParams(Math.round(96*density),Math.round(48*density));
        position.addRule(RelativeLayout.ALIGN_PARENT_TOP); position.addRule(RelativeLayout.ALIGN_PARENT_RIGHT);
        position.topMargin=Math.round(8*density); position.rightMargin=Math.round(12*density);
        mLayout.addView(settings,position);
        settings.setOnClickListener(view -> { controls.release(); nativeSettings(); });
        settings.setOnApplyWindowInsetsListener((view,insets) -> {
            Insets safe=insets.getInsets(WindowInsets.Type.systemBars() | WindowInsets.Type.displayCutout());
            RelativeLayout.LayoutParams p=(RelativeLayout.LayoutParams)view.getLayoutParams();
            p.topMargin=safe.top+Math.round(8*density); p.rightMargin=safe.right+Math.round(12*density);
            view.setLayoutParams(p); return insets;
        });
    }
    @Override protected void onResume() {
        super.onResume();
        if (controls != null) { nativeResumed(true); handler.post(refresh); }
    }
    @Override protected void onPause() {
        handler.removeCallbacks(refresh);
        if (controls != null) { controls.release(); nativeResumed(false); }
        super.onPause();
    }
    @Override protected void onDestroy() {
        AppLog.event(this, isFinishing() ? "the game closes" : "Android closes the game's screen (not finishing)");
        super.onDestroy();
        // The game's own process (the manifest's :game, both APKs): SDL runs its main once per
        // process, so the next Play starts a fresh one.
        if (isFinishing()) android.os.Process.killProcess(android.os.Process.myPid());
    }
    // Back (the edge swipe, easy to make by accident while steering) opens or closes the settings
    // menu, which pauses the game and has Quit the game, instead of closing the game at once,
    // unsaved progress and all. With the game not started (SDL failed), Back closes as before.
    @Override public void onBackPressed() {
        if (controls == null || isFinishing()) { super.onBackPressed(); return; }
        controls.release();
        nativeSettings();
    }
    @Override protected String[] getLibraries() { return new String[] { "main" }; }
    @Override public void loadLibraries() {
        if (DeviceBuild.installed(this)) System.load(getMainSharedObject());
        else super.loadLibraries();
    }
    @Override protected String getMainSharedObject() {
        return DeviceBuild.installed(this) ? DeviceBuild.library(this).getAbsolutePath() : super.getMainSharedObject();
    }
    @Override protected String[] getArguments() {
        return new String[] { LauncherActivity.discFile(this).getAbsolutePath() };
    }
}
