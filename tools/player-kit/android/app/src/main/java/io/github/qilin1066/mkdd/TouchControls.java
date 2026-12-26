package io.github.qilin1066.mkdd;

import android.content.Context;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.Insets;
import android.graphics.Paint;
import android.view.HapticFeedbackConstants;
import android.view.MotionEvent;
import android.view.View;
import android.view.ViewGroup;
import android.view.WindowInsets;

// The touch controls over the game: one layer that takes every finger, with a small view for each
// control and one for the stick's knob. What a finger changes is redrawn alone: the knob only moves
// (no drawing at all), and the layer over the whole screen, which the phone's compositor lays over
// the game's picture, isn't painted anew for each step of a thumb.
final class TouchControls extends ViewGroup {
    interface Arranged { void places(String places); }
    private final boolean enabled;
    private Insets safe = Insets.NONE;
    private TouchLayout layout;
    private boolean menu, driving;
    // The player's own size of the controls (the launcher's slider), as a part of the usual, and their places.
    private final float size;
    private final float strength;
    private String places;
    private final boolean buzz;
    // Arranging them (ArrangeActivity): fingers move the controls instead of pressing them.
    private final Arranged arranged;
    private TouchLayout.Button moving;
    private float grabX, grabY;
    // A controller is being played with: not drawn until the next touch.
    private boolean idle;
    private Control[] shown = new Control[0];  // the buttons, then Confirm
    private Control ring, knob;

    // One control's picture: a disc with its rim and name.
    private static final class Control extends View {
        private final Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG);
        private TouchLayout.Button button;
        private float textSize, shift, rim;
        private boolean pressed;
        private final boolean knob;
        private String label = "";  // in the player's language
        Control(Context context, boolean knob) {
            super(context);
            this.knob = knob;
            setImportantForAccessibility(IMPORTANT_FOR_ACCESSIBILITY_NO);
        }
        void set(TouchLayout.Button b, float scale) {
            button = b;
            rim = 1.5f*scale;
            pressed = false;
            paint.setTextAlign(Paint.Align.CENTER);
            paint.setTextSize(b.radius * .55f);
            label = Say.text(b.label);
            float width = paint.measureText(label);
            if (width > b.radius * 1.5f) paint.setTextSize(paint.getTextSize() * b.radius * 1.5f / width);
            textSize = paint.getTextSize();
            shift = -(paint.ascent() + paint.descent()) / 2;
            invalidate();
        }
        void press(boolean on) {
            if (pressed == on) return;
            pressed = on;
            invalidate();
        }
        // (Each of its three shapes takes the player's strength by itself: no layer of its own for them.)
        @Override public boolean hasOverlappingRendering() { return false; }
        @Override protected void onDraw(Canvas canvas) {
            if (button == null) return;
            float x = getWidth()/2f, y = getHeight()/2f;
            paint.setStyle(Paint.Style.FILL);
            if (knob) {
                paint.setColor(Color.argb(200,220,225,235));
                canvas.drawCircle(x, y, button.radius, paint);
                return;
            }
            paint.setColor(pressed ? Color.argb(215,70,145,110)
                : button.code == 0x20 ? Color.argb(185,35,48,65) : Color.argb(145,24,28,35));
            canvas.drawCircle(x, y, button.radius, paint);
            paint.setStyle(Paint.Style.STROKE); paint.setStrokeWidth(rim); paint.setColor(Color.argb(210,240,240,245));
            canvas.drawCircle(x, y, button.radius, paint);
            if (button.code == TouchLayout.STICK) return;
            paint.setStyle(Paint.Style.FILL);
            paint.setTextSize(textSize);
            canvas.drawText(label, x, y + shift, paint);
        }
    }

    TouchControls(Context context, boolean enabled, int sizePercent, int opacityPercent, String places, boolean buzz, Arranged arranged) {
        super(context); this.enabled=enabled;
        this.places = places;
        this.buzz = buzz;
        this.arranged = arranged;
        size = Math.max(GameActivity.LEAST_SIZE, Math.min(GameActivity.MOST_SIZE, sizePercent)) / 100f;
        strength = Math.max(GameActivity.LEAST_OPACITY, Math.min(100, opacityPercent)) / 100f;
        setContentDescription(Say.text("Game controls and settings"));
        setFocusable(false);
        setMotionEventSplittingEnabled(false);
        setVisibility(enabled ? VISIBLE : INVISIBLE);
    }
    private Control add(TouchLayout.Button b, boolean isKnob) {
        Control c = new Control(getContext(), isKnob);
        c.set(b, layout.scale);
        c.setAlpha(strength);
        addView(c);
        place(c);
        return c;
    }
    private void place(Control c) {
        TouchLayout.Button b = c.button;
        int half = (int) Math.ceil(b.radius + c.rim);
        int x = Math.round(b.x), y = Math.round(b.y);
        c.layout(x-half, y-half, x+half, y+half);
    }
    private void rebuild() {
        if (!enabled) return;
        release();
        removeAllViews();
        shown = new Control[0];
        ring = knob = null;
        if (getWidth() <= 0 || getHeight() <= 0) {
            layout = null;
            return;
        }
        layout = new TouchLayout(getWidth(),getHeight(),getResources().getDisplayMetrics().density,safe.left,safe.top,safe.right,safe.bottom,size,places);
        layout.mode(enabled,menu);
        layout.driving(driving);
        if (layout.scale == 0) return;
        ring = add(layout.stick, false);
        knob = add(new TouchLayout.Button("", 0, layout.stick.x, layout.stick.y, 25*layout.scale), true);
        shown = new Control[layout.buttons.length + 1];
        for (int i = 0; i < layout.buttons.length; ++i) shown[i] = add(layout.buttons[i], false);
        shown[layout.buttons.length] = add(layout.confirm, false);
        show();
    }
    // Brings the pictures up to the layout's state; each redraws only when it changed.
    private void show() {
        if (layout == null || knob == null) return;
        int visible = idle ? INVISIBLE : VISIBLE;
        if (ring.getVisibility() != visible) {
            ring.setVisibility(visible); knob.setVisibility(visible);
            for (Control c : shown) c.setVisibility(visible);
        }
        knob.setTranslationX(layout.stickX/100f*layout.stick.radius*.6f);
        knob.setTranslationY(-layout.stickY/100f*layout.stick.radius*.6f);
        for (Control c : shown) c.press((layout.held & c.button.code) != 0);
        Control last = shown[shown.length-1];
        last.setVisibility(idle || (layout.driving && arranged == null) ? INVISIBLE : VISIBLE);
    }
    @Override protected void onMeasure(int width, int height) { setMeasuredDimension(MeasureSpec.getSize(width), MeasureSpec.getSize(height)); }
    // (The controls are placed by rebuild, from the layer's size.)
    @Override protected void onLayout(boolean changed, int l, int t, int r, int b) {}
    @Override public boolean onInterceptTouchEvent(MotionEvent event) { return true; }
    @Override public boolean shouldDelayChildPressedState() { return false; }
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
        show();
    }
    void release() {
        if (layout != null) layout.clear();
        if (arranged == null) GameActivity.nativeCancelTouch();
        show();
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
        show();
    }
    private boolean sendTouchIfChanged(int held, int stickX, int stickY) {
        if (held == layout.held && stickX == layout.stickX && stickY == layout.stickY) return false;
        GameActivity.nativeTouch(layout.held, layout.stickX, layout.stickY);
        return true;
    }
    // The controls back at their usual places.
    void usualPlaces() {
        places = null;
        moving = null;
        rebuild();
        if (arranged != null) arranged.places(null);
    }
    private boolean arrange(MotionEvent event) {
        int action = event.getActionMasked();
        if (action == MotionEvent.ACTION_DOWN) {
            moving = layout.at(event.getX(), event.getY());
            if (moving == null) return true;
            grabX = event.getX()-moving.x;
            grabY = event.getY()-moving.y;
        } else if (moving != null && (action == MotionEvent.ACTION_MOVE || action == MotionEvent.ACTION_UP)) {
            places = layout.placesWith(places, moving.name, event.getX()-grabX, event.getY()-grabY);
            rebuild();  // (kept inside the screen by the layout)
            if (action == MotionEvent.ACTION_UP) {
                moving = null;
                arranged.places(places);
                performClick();
            }
        } else if (action == MotionEvent.ACTION_CANCEL) {
            moving = null;
        }
        return true;
    }
    @Override public boolean onTouchEvent(MotionEvent event) {
        if (layout == null || layout.scale == 0) return false;
        if (arranged != null) return arrange(event);
        int held = layout.held, stickX = layout.stickX, stickY = layout.stickY;
        int action=event.getActionMasked(), at=event.getActionIndex();
        if (action == MotionEvent.ACTION_DOWN) {
            // This gesture's moves as the screen reports them. Otherwise Android keeps them for
            // its next frame, up to 16 ms, and the game reads its pads in between.
            requestUnbufferedDispatch(event);
            idle = false;  // (and the touch is taken as ever)
        }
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
        sendTouchIfChanged(held, stickX, stickY);  // (the game first, the pictures after)
        if (buzz && (layout.held & ~held) != 0) performHapticFeedback(HapticFeedbackConstants.VIRTUAL_KEY);
        show();
        return true;
    }
    @Override public boolean performClick() { super.performClick(); return true; }
    @Override protected void onDetachedFromWindow() { release(); super.onDetachedFromWindow(); }
}
