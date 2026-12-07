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
        if (getWidth() <= 0 || getHeight() <= 0) return;
        layout = new TouchLayout(getWidth(),getHeight(),getResources().getDisplayMetrics().density,safe.left,safe.top,safe.right,safe.bottom);
        layout.mode(enabled,menu);
        layout.driving(driving);
    }
    @Override public WindowInsets onApplyWindowInsets(WindowInsets insets) {
        safe=insets.getInsets(WindowInsets.Type.systemBars() | WindowInsets.Type.displayCutout());
        rebuild(); return super.onApplyWindowInsets(insets);
    }
    @Override protected void onSizeChanged(int w, int h, int oldw, int oldh) { super.onSizeChanged(w,h,oldw,oldh); rebuild(); }
    void release() { if (layout != null) layout.clear(); GameActivity.nativeTouch(0,0,0); invalidate(); }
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
        if (layout == null) return false;
        sync();
        int action=event.getActionMasked(), at=event.getActionIndex();
        if (action == MotionEvent.ACTION_DOWN || action == MotionEvent.ACTION_POINTER_DOWN) {
            if (!layout.down(event.getPointerId(at),event.getX(at),event.getY(at)) && action == MotionEvent.ACTION_DOWN) return false;
        } else if (action == MotionEvent.ACTION_MOVE) {
            for (int i=0;i<event.getPointerCount();++i) layout.move(event.getPointerId(i),event.getX(i),event.getY(i));
        } else if (action == MotionEvent.ACTION_UP || action == MotionEvent.ACTION_POINTER_UP) {
            layout.move(event.getPointerId(at),event.getX(at),event.getY(at));
            layout.up(event.getPointerId(at));
            if (action == MotionEvent.ACTION_UP) performClick();
        } else if (action == MotionEvent.ACTION_CANCEL) layout.clear();
        GameActivity.nativeTouch(layout.held,layout.stickX,layout.stickY); invalidate(); return true;
    }
    @Override public boolean performClick() { super.performClick(); return true; }
    private void button(Canvas canvas, TouchLayout.Button b, String label, boolean pressed) {
        paint.setStyle(Paint.Style.FILL); paint.setColor(pressed ? Color.argb(215,70,145,110) : Color.argb(145,24,28,35));
        canvas.drawCircle(b.x,b.y,b.radius,paint);
        paint.setStyle(Paint.Style.STROKE); paint.setStrokeWidth(1.5f*layout.scale); paint.setColor(Color.argb(210,240,240,245));
        canvas.drawCircle(b.x,b.y,b.radius,paint);
        paint.setStyle(Paint.Style.FILL); paint.setTextAlign(Paint.Align.CENTER); paint.setTextSize((label.length()>2 ? 12 : 20)*layout.scale);
        canvas.drawText(label,b.x,b.y-(paint.ascent()+paint.descent())/2,paint);
    }
    @Override protected void onDraw(Canvas canvas) {
        super.onDraw(canvas);
        if (layout == null) return;
        sync();
        if (enabled && !layout.menu) {
            button(canvas,layout.stick,"",false);
            paint.setColor(Color.argb(200,220,225,235));
            canvas.drawCircle(layout.stick.x+layout.stickX/100f*layout.stick.radius*.6f,
                              layout.stick.y-layout.stickY/100f*layout.stick.radius*.6f,25*layout.scale,paint);
            for (TouchLayout.Button b : layout.buttons) button(canvas,b,b.label,(layout.held & b.code) != 0);
            if (!layout.driving) button(canvas,layout.confirm,"Confirm",(layout.held & 0x100) != 0);
            if (layout.driving) {
                paint.setTextSize(12*layout.scale); paint.setTextAlign(Paint.Align.CENTER); paint.setColor(Color.WHITE);
                canvas.drawText("Auto accel",getWidth()/2f,getHeight()-safe.bottom-90*layout.scale,paint);
            }
        }
    }
    @Override protected void onDetachedFromWindow() { release(); super.onDetachedFromWindow(); }
}
