package io.github.qilin1066.mkdd;

import android.app.Activity;
import android.content.SharedPreferences;
import android.graphics.Color;
import android.os.Bundle;
import android.view.Gravity;
import android.view.WindowInsets;
import android.view.WindowInsetsController;
import android.widget.Button;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.TextView;

// The touch controls moved about with a finger: the same layer the game shows (TouchControls), at the
// same size and on the whole screen, over nothing. Kept as each one is let go; the next Play has them.
public final class ArrangeActivity extends Activity {
    @Override protected void onCreate(Bundle state) {
        super.onCreate(state);
        Phrases.open(this);
        SharedPreferences preferences = getSharedPreferences("controls", MODE_PRIVATE);
        FrameLayout screen = new FrameLayout(this);
        screen.setBackgroundColor(Color.rgb(40, 52, 60));
        TouchControls controls = new TouchControls(this, true, preferences.getInt("touch-size", 100), 100,
            preferences.getString("touch-places", null), false, places -> {
                SharedPreferences.Editor edit = preferences.edit();
                if (places == null || places.isEmpty()) edit.remove("touch-places");
                else edit.putString("touch-places", places);
                edit.apply();
            });
        screen.addView(controls, new FrameLayout.LayoutParams(FrameLayout.LayoutParams.MATCH_PARENT, FrameLayout.LayoutParams.MATCH_PARENT));
        LinearLayout above = new LinearLayout(this);
        above.setOrientation(LinearLayout.HORIZONTAL);
        above.setGravity(Gravity.CENTER);
        TextView words = new TextView(this);
        words.setText(Say.text("Drag each control to where your thumbs are."));
        words.setTextColor(Color.WHITE);
        above.addView(words);
        Button usual = new Button(this);
        usual.setText(Say.text("Usual places")); usual.setAllCaps(false);
        usual.setOnClickListener(v -> controls.usualPlaces());
        above.addView(usual);
        Button done = new Button(this);
        done.setText(Say.text("Done")); done.setAllCaps(false);
        done.setOnClickListener(v -> finish());
        above.addView(done);
        screen.addView(above, new FrameLayout.LayoutParams(FrameLayout.LayoutParams.WRAP_CONTENT, FrameLayout.LayoutParams.WRAP_CONTENT, Gravity.TOP | Gravity.CENTER_HORIZONTAL));
        above.setOnApplyWindowInsetsListener((v, insets) -> {
            v.setPadding(0, insets.getInsets(WindowInsets.Type.systemBars() | WindowInsets.Type.displayCutout()).top, 0, 0);
            return insets;
        });
        setContentView(screen);
        // The whole screen, as in the game (SDL hides the bars there).
        getWindow().setDecorFitsSystemWindows(false);
        getWindow().getAttributes().layoutInDisplayCutoutMode = android.view.WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_ALWAYS;
        WindowInsetsController bars = screen.getWindowInsetsController();
        if (bars != null) {
            bars.setSystemBarsBehavior(WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE);
            bars.hide(WindowInsets.Type.systemBars());
        }
    }
}
