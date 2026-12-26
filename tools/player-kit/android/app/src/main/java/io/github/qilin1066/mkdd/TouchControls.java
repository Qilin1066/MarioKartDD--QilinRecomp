package io.github.qilin1066.mkdd;

import android.content.Context;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.Insets;
import android.graphics.Paint;
import android.view.MotionEvent;
import android.view.View;
import android.view.WindowInsets;

final class TouchControls extends View {
    private final boolean enabled;
    private final Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private Insets safe = Insets.NONE;
    private TouchLayout layout;
    private Label[] buttonLabels;
    private Label confirmLabel;
    private boolean menu, driving;

    private static final class Label {
        final String text;
        final float size, shift;

        Label(String text, float size, float shift) {
            this.text = text;
            this.size = size;
            this.shift = shift;
        }
    }
    // The player's own size of the controls (the launcher's slider), as a part of the usual.
    private final float size;
    // A controller is being played with: not drawn until the next touch.
    private boolean idle;
    TouchControls(Context context, boolean enabled, int sizePercent, int opacityPercent) {
        super(context); this.enabled=enabled;
        size = Math.max(GameActivity.LEAST_SIZE, Math.min(GameActivity.MOST_SIZE, sizePercent)) / 100f;
        setAlpha(Math.max(GameActivity.LEAST_OPACITY, Math.min(100, opacityPercent)) / 100f);
        setContentDescription("Game controls and settings");
        setFocusable(false);
        setVisibility(enabled ? VISIBLE : INVISIBLE);
    }
    private void rebuild() {
        if (!enabled) return;
        release();
        if (getWidth() <= 0 || getHeight() <= 0) {
            layout = null;
            return;
        }
        layout = new TouchLayout(getWidth(),getHeight(),getResources().getDisplayMetrics().density,safe.left,safe.top,safe.right,safe.bottom,size);
        layout.mode(enabled,menu);
        layout.driving(driving);
        buttonLabels = new Label[layout.buttons.length];
        for (int i = 0; i < layout.buttons.length; ++i) buttonLabels[i] = measure(layout.buttons[i]);
        confirmLabel = measure(layout.confirm);
    }

    // The buttons' labels in the player's language, looked up once each.
    private final java.util.Map<String, String> words = new java.util.HashMap<>();
    private String word(String label) { return words.computeIfAbsent(label, text -> Say.it(getContext(), text)); }
    private Label measure(TouchLayout.Button button) {
        paint.setTextSize(button.radius * .55f);
        String label = word(button.label);
        float width = paint.measureText(label);
        if (width > button.radius * 1.5f) paint.setTextSize(paint.getTextSize() * button.radius * 1.5f / width);
        return new Label(label, paint.getTextSize(), -(paint.ascent() + paint.descent()) / 2);
    }
    @Override public WindowInsets onApplyWindowInsets(WindowInsets insets) {
        Insets updated = insets.getInsets(WindowInsets.Type.systemBars() | WindowInsets.Type.displayCutout());
        if (!safe.equals(updated)) {
            safe = updated;
            rebuild();
        }
        return super.onApplyWindowInsets(insets);
    }
    @Override protected void onSizeChanged(int w, int h, int oldw, int oldh) { super.onSizeChanged(w,h,oldw,oldh); rebuild(); }
    // The controls step aside, unless a finger is on one now.
    void controllerUsed() {
        if (idle || !enabled || (layout != null && layout.holding())) return;
        idle = true;
        invalidate();
    }
    void release() {
        if (layout != null) layout.clear();
        GameActivity.nativeCancelTouch();
        invalidate();
    }
    void setState(boolean open, boolean onTrack) {
        if (!enabled || (menu == open && driving == onTrack)) return;
        boolean menuChanged = menu != open;
        menu = open;
        driving = onTrack;
        if (menuChanged) release();
        // A separate Android Settings button stays visible. Making this
        // layer invisible also lets new fingers reach SDL's menu surface
        // even if another finger was holding the steering stick.
        setVisibility(enabled && !open ? VISIBLE : INVISIBLE);
        if (layout != null) {
            int held = layout.held, stickX = layout.stickX, stickY = layout.stickY;
            layout.mode(enabled, open);
            layout.driving(onTrack);
            sendTouchIfChanged(held, stickX, stickY);
        }
        invalidate();
    }
    private boolean sendTouchIfChanged(int held, int stickX, int stickY) {
        if (held == layout.held && stickX == layout.stickX && stickY == layout.stickY) return false;
        GameActivity.nativeTouch(layout.held, layout.stickX, layout.stickY);
        return true;
    }
    @Override public boolean onTouchEvent(MotionEvent event) {
        if (layout == null || layout.scale == 0) return false;
        int held = layout.held, stickX = layout.stickX, stickY = layout.stickY;
        int action=event.getActionMasked(), at=event.getActionIndex();
        if (idle && action == MotionEvent.ACTION_DOWN) { idle = false; invalidate(); }  // (and the touch is taken as ever)
        if (action == MotionEvent.ACTION_DOWN || action == MotionEvent.ACTION_POINTER_DOWN) {
            // The gesture's first finger is taken even off the buttons (a thumb resting on the
            // screen): Android sends a gesture's later fingers only to the view that took its
            // first, so declining it left every button dead until that finger lifted. The layer
            // is shown only while driving controls are (invisible with the menu open or touch off).
            layout.down(event.getPointerId(at),event.getX(at),event.getY(at));
        } else if (action == MotionEvent.ACTION_MOVE) {
            boolean moved = false;
            for (int i = 0; i < event.getPointerCount(); ++i)
                moved |= layout.position(event.getPointerId(i), event.getX(i), event.getY(i));
            if (moved) layout.sample();
        } else if (action == MotionEvent.ACTION_UP || action == MotionEvent.ACTION_POINTER_UP) {
            layout.up(event.getPointerId(at));
            if (action == MotionEvent.ACTION_UP) performClick();
        } else if (action == MotionEvent.ACTION_CANCEL) {
            release();
            return true;
        }
        if (sendTouchIfChanged(held, stickX, stickY)) invalidate();
        return true;
    }
    @Override public boolean performClick() { super.performClick(); return true; }
    private void button(Canvas canvas, TouchLayout.Button b, Label label, boolean pressed) {
        paint.setStyle(Paint.Style.FILL);
        paint.setColor(pressed ? Color.argb(215,70,145,110)
            : b.code == 0x20 ? Color.argb(185,35,48,65) : Color.argb(145,24,28,35));
        canvas.drawCircle(b.x,b.y,b.radius,paint);
        paint.setStyle(Paint.Style.STROKE); paint.setStrokeWidth(1.5f*layout.scale); paint.setColor(Color.argb(210,240,240,245));
        canvas.drawCircle(b.x,b.y,b.radius,paint);
        paint.setStyle(Paint.Style.FILL);
        if (label == null) return;
        paint.setTextAlign(Paint.Align.CENTER);
        paint.setTextSize(label.size);
        canvas.drawText(label.text, b.x, b.y + label.shift, paint);
    }
    @Override protected void onDraw(Canvas canvas) {
        super.onDraw(canvas);
        if (layout == null || layout.scale == 0 || idle) return;
        if (enabled && !layout.menu) {
            button(canvas, layout.stick, null, false);
            paint.setColor(Color.argb(200,220,225,235));
            canvas.drawCircle(layout.stick.x+layout.stickX/100f*layout.stick.radius*.6f,
                              layout.stick.y-layout.stickY/100f*layout.stick.radius*.6f,25*layout.scale,paint);
            for (int i = 0; i < layout.buttons.length; ++i) {
                TouchLayout.Button b = layout.buttons[i];
                button(canvas, b, buttonLabels[i], (layout.held & b.code) != 0);
            }
            if (!layout.driving) button(canvas, layout.confirm, confirmLabel, (layout.held & 0x100) != 0);
        }
    }
    @Override protected void onDetachedFromWindow() { release(); super.onDetachedFromWindow(); }
}
