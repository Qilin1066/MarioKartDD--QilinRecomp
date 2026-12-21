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
    private boolean menu, driving;
    TouchControls(Context context, boolean enabled) {
        super(context); this.enabled=enabled;
        setContentDescription("Game controls and settings");
        setFocusable(false);
        setVisibility(enabled ? VISIBLE : INVISIBLE);
    }
    private void rebuild() {
        release();
        if (getWidth() <= 0 || getHeight() <= 0) {
            layout = null;
            return;
        }
        layout = new TouchLayout(getWidth(),getHeight(),getResources().getDisplayMetrics().density,safe.left,safe.top,safe.right,safe.bottom);
        layout.mode(enabled,menu);
        layout.driving(driving);
    }
    @Override public WindowInsets onApplyWindowInsets(WindowInsets insets) {
        safe=insets.getInsets(WindowInsets.Type.systemBars() | WindowInsets.Type.displayCutout());
        rebuild(); return super.onApplyWindowInsets(insets);
    }
    @Override protected void onSizeChanged(int w, int h, int oldw, int oldh) { super.onSizeChanged(w,h,oldw,oldh); rebuild(); }
    void release() {
        if (layout != null) layout.clear();
        GameActivity.nativeCancelTouch();
        invalidate();
    }
    void setState(boolean open, boolean onTrack) {
        boolean changed=menu != open || driving != onTrack;
        if (menu != open) { menu=open; release(); }
        driving=onTrack;
        // A separate Android Settings button stays visible. Making this
        // layer invisible also lets new fingers reach SDL's menu surface
        // even if another finger was holding the steering stick.
        setVisibility(enabled && !open ? VISIBLE : INVISIBLE);
        if (layout != null) { layout.mode(enabled,open); layout.driving(onTrack); }
        if (changed) invalidate();
    }
    private void sync() {
        if (layout == null) return;
        layout.mode(enabled,menu);
        GameActivity.nativeTouch(layout.held,layout.stickX,layout.stickY);
    }
    @Override public boolean onTouchEvent(MotionEvent event) {
        if (layout == null || layout.scale == 0) return false;
        sync();
        int action=event.getActionMasked(), at=event.getActionIndex();
        if (action == MotionEvent.ACTION_DOWN || action == MotionEvent.ACTION_POINTER_DOWN) {
            // The gesture's first finger is taken even off the buttons (a thumb resting on the
            // screen): Android sends a gesture's later fingers only to the view that took its
            // first, so declining it left every button dead until that finger lifted. The layer
            // is shown only while driving controls are (invisible with the menu open or touch off).
            layout.down(event.getPointerId(at),event.getX(at),event.getY(at));
        } else if (action == MotionEvent.ACTION_MOVE) {
            for (int i=0;i<event.getPointerCount();++i) layout.move(event.getPointerId(i),event.getX(i),event.getY(i));
        } else if (action == MotionEvent.ACTION_UP || action == MotionEvent.ACTION_POINTER_UP) {
            layout.move(event.getPointerId(at),event.getX(at),event.getY(at));
            layout.up(event.getPointerId(at));
            if (action == MotionEvent.ACTION_UP) performClick();
        } else if (action == MotionEvent.ACTION_CANCEL) {
            release();
            return true;
        }
        GameActivity.nativeTouch(layout.held,layout.stickX,layout.stickY); invalidate(); return true;
    }
    @Override public boolean performClick() { super.performClick(); return true; }
    private void button(Canvas canvas, TouchLayout.Button b, String label, boolean pressed) {
        paint.setStyle(Paint.Style.FILL);
        paint.setColor(pressed ? Color.argb(215,70,145,110)
            : b.code == 0x20 ? Color.argb(185,35,48,65) : Color.argb(145,24,28,35));
        canvas.drawCircle(b.x,b.y,b.radius,paint);
        paint.setStyle(Paint.Style.STROKE); paint.setStrokeWidth(1.5f*layout.scale); paint.setColor(Color.argb(210,240,240,245));
        canvas.drawCircle(b.x,b.y,b.radius,paint);
        paint.setStyle(Paint.Style.FILL); paint.setTextAlign(Paint.Align.CENTER); paint.setTextSize(b.radius*.55f);
        float width=paint.measureText(label);
        if (width > b.radius*1.5f) paint.setTextSize(paint.getTextSize()*b.radius*1.5f/width);
        canvas.drawText(label,b.x,b.y-(paint.ascent()+paint.descent())/2,paint);
    }
    @Override protected void onDraw(Canvas canvas) {
        super.onDraw(canvas);
        if (layout == null || layout.scale == 0) return;
        sync();
        if (enabled && !layout.menu) {
            button(canvas,layout.stick,"",false);
            paint.setColor(Color.argb(200,220,225,235));
            canvas.drawCircle(layout.stick.x+layout.stickX/100f*layout.stick.radius*.6f,
                              layout.stick.y-layout.stickY/100f*layout.stick.radius*.6f,25*layout.scale,paint);
            for (TouchLayout.Button b : layout.buttons) button(canvas,b,b.label,(layout.held & b.code) != 0);
            if (!layout.driving) button(canvas,layout.confirm,"Confirm",(layout.held & 0x100) != 0);
        }
    }
    @Override protected void onDetachedFromWindow() { release(); super.onDetachedFromWindow(); }
}
