package io.github.qilin1066.mkdd;

import org.libsdl.app.SDLActivity;
import android.hardware.display.DisplayManager;
import android.net.wifi.WifiManager;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.graphics.Insets;
import android.graphics.Color;
import android.content.res.ColorStateList;
import android.view.Display;
import android.view.InputDevice;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.ViewGroup;
import android.view.WindowInsets;
import android.widget.Button;
import android.widget.RelativeLayout;
import android.window.OnBackInvokedCallback;
import android.window.OnBackInvokedDispatcher;

public final class GameActivity extends SDLActivity {
    // How long the game is given to end in when Android closes its screen (onDestroy).
    private static final long EXIT_WAIT_MS = 5000;
    // Whether the touch controls are shown, from the launcher's "Use touch controls".
    static final String TOUCH = "io.github.qilin1066.mkdd.touch";
    // Their size and strength in percent, from its sliders. (TouchLayoutTest checks both ends of the size.)
    static final String TOUCH_SIZE = "io.github.qilin1066.mkdd.touch-size", TOUCH_OPACITY = "io.github.qilin1066.mkdd.touch-opacity";
    static final int LEAST_SIZE = 60, MOST_SIZE = 120, LEAST_OPACITY = 20;
    static native void nativeTouch(int buttons, int x, int y);
    static native void nativeCancelTouch();
    static native void nativeConfigure(boolean touch);
    static native void nativeResumed(boolean resumed);
    static native int nativeUiState();
    static native void nativeSettings();
    static native void nativeDisplayRefresh(float hz);
    private TouchControls controls;
    // The display's refresh, told to the game as it changes (mkdd/src/priority.cpp): the game asks for
    // 60 Hz on a 90 Hz screen, for frames shown evenly, and paces itself by what the screen then runs at.
    private DisplayManager displays;
    private float toldRefresh;
    private boolean refreshUnknown;  // a game built before the app knew this (built on the phone): not asked again
    private final DisplayManager.DisplayListener displayChanged = new DisplayManager.DisplayListener() {
        @Override public void onDisplayAdded(int id) {}
        @Override public void onDisplayRemoved(int id) {}
        @Override public void onDisplayChanged(int id) {
            Display display = getDisplay();
            if (display != null && display.getDisplayId() == id) tellRefresh();
        }
    };
    private void tellRefresh() {
        Display display = getDisplay();
        if (display == null || refreshUnknown) return;
        float hz = display.getRefreshRate();
        if (hz == toldRefresh) return;
        try {
            nativeDisplayRefresh(hz);
        } catch (UnsatisfiedLinkError e) {
            refreshUnknown = true;
            return;
        }
        toldRefresh = hz;
        AppLog.event(this, "the display refreshes at " + hz + " Hz");
    }
    private Button settings;
    private boolean resumed;
    private final GameBackInput backPress = new GameBackInput();
    private final OnBackInvokedCallback systemBack = this::openSettings;
    private String launchDisc;
    private final Handler handler = new Handler(Looper.getMainLooper());
    private int lastUiState = -1;
    private final Runnable refresh = new Runnable() {
        @Override public void run() {
            if (controls == null || isFinishing()) return;
            int state = nativeUiState();
            if (state != lastUiState) {
                boolean open = (state & 1) != 0;
                controls.setState(open, (state & 2) != 0);
                if (lastUiState < 0 || ((state ^ lastUiState) & 1) != 0)
                    settings.setText(Say.it(GameActivity.this, open ? "Close" : "Settings"));
                lastUiState = state;
            }
            handler.postDelayed(this, 33);
        }
    };
    // SDL's activity runs the game once per process: created again in the same process (Android
    // re-creating the screen), SDL ends the process at once (SDLActivity.onCreate), which looks
    // like the app not opening. The manifest's configChanges keep that rare; this says when.
    private static boolean created;
    // LAN play's multicast group (mkdd/src/lan.hpp): Wi-Fi drivers drop multicast to save power
    // unless an app holds this, so the other consoles on the network would never be heard.
    // Held while the game is in front.
    private WifiManager.MulticastLock multicast;
    private void holdMulticast(boolean hold) {
        try {
            if (multicast == null) {
                WifiManager wifi = (WifiManager) getApplicationContext().getSystemService(WIFI_SERVICE);
                if (wifi == null) return;
                multicast = wifi.createMulticastLock("mkdd-lan");
                multicast.setReferenceCounted(false);
            }
            if (hold) multicast.acquire();
            else if (multicast.isHeld()) multicast.release();
        } catch (RuntimeException e) {
            AppLog.event(this, "LAN: the Wi-Fi multicast lock can't be " + (hold ? "held" : "let go") + " (" + e + ")");
        }
    }
    @Override protected void onCreate(Bundle state) {
        AppLog.catchErrors(this);
        launchDisc = LauncherActivity.discFile(this).getAbsolutePath();
        if (created) AppLog.event(this, "the game's screen was created again in the same process: SDL closes the app (open it again)");
        else AppLog.event(this, "the game starts: " + launchDisc);
        created = true;
        super.onCreate(state);
        if (stale) {
            if (isTaskRoot()) startActivity(new android.content.Intent(this, LauncherActivity.class));
            finish();
            return;
        }
        if (mLayout == null) {
            AppLog.event(this, "SDL couldn't start the game (its library didn't load, or the screen was re-created)");
            return;
        }
        boolean enabled = getIntent().getBooleanExtra(TOUCH, true);  // (LauncherActivity.gameIntent)
        nativeConfigure(enabled);
        controls = new TouchControls(this, enabled, getIntent().getIntExtra(TOUCH_SIZE, 100), getIntent().getIntExtra(TOUCH_OPACITY, 100));
        mLayout.addView(controls, new ViewGroup.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
        float density=getResources().getDisplayMetrics().density;
        settings=new Button(this); settings.setText(Say.it(this, "Settings")); settings.setAllCaps(false); settings.setTextSize(12);
        settings.setFocusable(false); settings.setTextColor(Color.WHITE);
        settings.setBackgroundTintList(ColorStateList.valueOf(Color.argb(185,24,28,35)));
        RelativeLayout.LayoutParams position=new RelativeLayout.LayoutParams(Math.round(96*density),Math.round(48*density));
        position.addRule(RelativeLayout.ALIGN_PARENT_TOP); position.addRule(RelativeLayout.ALIGN_PARENT_RIGHT);
        position.topMargin=Math.round(8*density); position.rightMargin=Math.round(12*density);
        mLayout.addView(settings,position);
        settings.setOnClickListener(view -> openSettings());
        settings.setOnApplyWindowInsetsListener((view,insets) -> {
            Insets safe=insets.getInsets(WindowInsets.Type.systemBars() | WindowInsets.Type.displayCutout());
            RelativeLayout.LayoutParams p=(RelativeLayout.LayoutParams)view.getLayoutParams();
            int top = safe.top + Math.round(8 * density), right = safe.right + Math.round(12 * density);
            if (p.topMargin != top || p.rightMargin != right) {
                p.topMargin = top;
                p.rightMargin = right;
                view.setLayoutParams(p);
            }
            return insets;
        });
    }
    @Override protected void onResume() {
        super.onResume();
        resumed = true;
        holdMulticast(true);
        if (controls != null) {
            getOnBackInvokedDispatcher().registerOnBackInvokedCallback(OnBackInvokedDispatcher.PRIORITY_DEFAULT, systemBack);
            nativeResumed(true);
            handler.post(refresh);
            if (displays == null) displays = (DisplayManager) getSystemService(DISPLAY_SERVICE);
            if (displays != null) displays.registerDisplayListener(displayChanged, handler);
            tellRefresh();
        }
    }
    @Override protected void onPause() {
        resumed = false;
        holdMulticast(false);
        backPress.clear();
        handler.removeCallbacks(refresh);
        if (controls != null) {
            getOnBackInvokedDispatcher().unregisterOnBackInvokedCallback(systemBack);
            controls.release();
            nativeResumed(false);
            if (displays != null) displays.unregisterDisplayListener(displayChanged);
        }
        super.onPause();
    }
    @Override protected void onDestroy() {
        AppLog.event(this, isFinishing() ? "the game closes" : "Android closes the game's screen (not finishing)");
        // The game is told to end and given EXIT_WAIT_MS to do so (a save under way) before SDL's
        // onDestroy, which waits 1 s only and then frees what a running SDL thread would use.
        Thread game = mSDLThread;
        if (isFinishing() && !mBrokenLibraries && game != null && game.isAlive()) {
            nativeSendQuit();
            try {
                game.join(EXIT_WAIT_MS);
            } catch (InterruptedException e) {
                Thread.currentThread().interrupt();
            }
            if (!game.isAlive()) mSDLThread = null;  // (SDL's onDestroy then doesn't tell it again)
        }
        super.onDestroy();
        // The game's own process (the manifest's :game, both APKs): SDL runs its main once per
        // process, so the next Play starts a fresh one.
        if (isFinishing()) android.os.Process.killProcess(android.os.Process.myPid());
    }
    // Back (the edge swipe, easy to make by accident while steering) opens or closes the settings
    // menu, which pauses the game and has Quit the game. The system callback
    // handles gestures. Keep physical Back keys that SDL would otherwise
    // consume, while gamepad and mouse buttons still reach SDL.
    @Override public boolean dispatchKeyEvent(KeyEvent event) {
        if (controls != null && event.getAction() == KeyEvent.ACTION_DOWN && fromController(event.getSource())) controls.controllerUsed();
        if (event.getKeyCode() == KeyEvent.KEYCODE_BACK && resumed && controls != null && !isFinishing() && navigationBack(event)) {
            if (event.getAction() == KeyEvent.ACTION_DOWN) backPress.press(event.getDeviceId(), event.getRepeatCount() != 0);
            else if (event.getAction() == KeyEvent.ACTION_UP && backPress.release(event.getDeviceId(), event.isCanceled())) openSettings();
            return true;
        }
        return super.dispatchKeyEvent(event);
    }
    // A controller's left stick or cross pad pushed well over (a resting stick's drift isn't play): the touch
    // controls step aside until the next touch. (Not its triggers or right stick: on some controllers those
    // rest at an end, not in the middle.)
    private static final int[] CONTROLLER_AXES = { MotionEvent.AXIS_X, MotionEvent.AXIS_Y, MotionEvent.AXIS_HAT_X, MotionEvent.AXIS_HAT_Y };
    @Override public boolean dispatchGenericMotionEvent(MotionEvent event) {
        if (controls != null && event.getActionMasked() == MotionEvent.ACTION_MOVE && fromController(event.getSource()))
            for (int axis : CONTROLLER_AXES)
                if (Math.abs(event.getAxisValue(axis)) > 0.5f) { controls.controllerUsed(); break; }
        return super.dispatchGenericMotionEvent(event);
    }
    // A gamepad or a joystick (not a keyboard: a phone's own volume keys are one).
    private static boolean fromController(int source) {
        return (source & InputDevice.SOURCE_GAMEPAD) == InputDevice.SOURCE_GAMEPAD
            || (source & InputDevice.SOURCE_JOYSTICK) == InputDevice.SOURCE_JOYSTICK;
    }
    private static boolean navigationBack(KeyEvent event) {
        int source = event.getSource();
        return !org.libsdl.app.SDLControllerManager.isDeviceSDLJoystick(event.getDeviceId())
            && (source & InputDevice.SOURCE_GAMEPAD) != InputDevice.SOURCE_GAMEPAD
            && (source & InputDevice.SOURCE_JOYSTICK) != InputDevice.SOURCE_JOYSTICK
            && (source & InputDevice.SOURCE_DPAD) != InputDevice.SOURCE_DPAD
            && (source & InputDevice.SOURCE_MOUSE) != InputDevice.SOURCE_MOUSE;
    }
    @Override public void onBackPressed() {  // (should the key ever reach Android's own handling)
        if (controls == null || isFinishing()) { super.onBackPressed(); return; }
        openSettings();
    }
    private void openSettings() {
        if (!resumed || controls == null || isFinishing()) return;
        controls.release();
        nativeSettings();
    }
    @Override protected String[] getLibraries() { return new String[] { "main" }; }
    // Opened again from the recent apps after the game was removed, or after an update that needs a new build: there is
    // nothing to start, and the app's own screen says what to do.
    private boolean stale;

    @Override public void loadLibraries() {
        stale = !DeviceBuild.ready(this);
        if (stale) throw new UnsatisfiedLinkError("The game has to be built first.");  // (SDL starts nothing then)
        if (DeviceBuild.installed(this)) System.load(getMainSharedObject());
        else super.loadLibraries();
    }
    @Override protected String getMainSharedObject() {
        return DeviceBuild.installed(this) ? DeviceBuild.library(this).getAbsolutePath() : super.getMainSharedObject();
    }
    @Override protected String[] getArguments() {
        return new String[] { launchDisc };
    }
}
