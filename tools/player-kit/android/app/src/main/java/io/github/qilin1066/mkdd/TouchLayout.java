package io.github.qilin1066.mkdd;

import java.util.HashMap;
import java.util.Map;

// Geometry and multi-pointer input without Android dependencies: the same
// implementation is exercised by the desktop JVM tests.
final class TouchLayout {
    static final int STICK = -1;
    static final class Button {
        final String label;
        final int code;
        final float x, y, radius;
        Button(String label, int code, float x, float y, float radius) {
            this.label = label; this.code = code; this.x = x; this.y = y; this.radius = radius;
        }
        boolean contains(float px, float py) { return radius > 0 && (px-x)*(px-x)+(py-y)*(py-y) <= radius*radius; }
    }
    private static final class Pointer {
        final Button button;
        float x, y;
        Pointer(Button button, float x, float y) { this.button = button; this.x = x; this.y = y; }
    }
    // A window narrower than the controls' usual size asks for (split screen, a window upright): the same scale made
    // them half a thumb wide. Android advises 48 dp for one, so there they keep that and stand closer together.
    private static final float NARROW = .7f;
    final float scale;
    final Button stick, confirm;
    final Button[] buttons;
    private final Map<Integer, Pointer> pointers = new HashMap<>();
    boolean menu, enabled, driving;
    int held, stickX, stickY;
    TouchLayout(float width, float height, float density, float left, float top, float right, float bottom) {
        this(width, height, density, left, top, right, bottom, 1);
    }
    // `size`: the player's own, as a part of the usual (GameActivity.LEAST_SIZE to MOST_SIZE percent).
    TouchLayout(float width, float height, float density, float left, float top, float right, float bottom, float size) {
        float w = width-left-right, h = height-top-bottom, edge = height-bottom;
        float fit = Math.min(w/800, h/420);
        boolean narrow = fit > 0 && fit < NARROW*density;
        // (Narrow: a dp, times the player's size, as far as 340 by 226 of them fit.)
        float u = Math.min(density*size, Math.min(w/340, h/226));
        float usableScale = narrow ? .76f*u : Math.min(density*1.1f, fit) * size;
        scale = Float.isFinite(usableScale) && usableScale > 0 ? usableScale : 0;
        if (narrow) {
            // Each in dp from its corner; Start and Confirm at the top, beside Settings.
            float end = width-right;
            stick = new Button("Steer", STICK, left+64*u, edge-64*u, 56*u);
            confirm = new Button("Confirm", 0x100, left+92*u, top+36*u, 28*u);
            buttons = new Button[] {
                new Button("Drift", 0x20, end-44*u, edge-66*u, 34*u),
                new Button("Item", 0x400, end-112*u, edge-94*u, 24*u),
                new Button("Swap", 0x10, end-112*u, edge-34*u, 24*u),
                new Button("B", 0x200, end-44*u, edge-140*u, 24*u),
                new Button("Start", 0x1000, left+32*u, top+36*u, 24*u)
            };
        } else {
            stick = new Button("Steer", STICK, left+96*scale, edge-104*scale, 74*scale);
            confirm = new Button("Confirm", 0x100, left+w/2+90*scale, edge-48*scale, 36*scale);
            float spacing=100*scale, secondaryRadius=30*scale, driftRadius=40*scale, margin=20*scale;
            float mainX=width-right-margin-driftRadius;
            float mainY=edge-margin-secondaryRadius-spacing*.5f;
            float sideX=mainX-spacing*(float)Math.sqrt(3)*.5f;
            buttons = new Button[] {
                new Button("Drift", 0x20, mainX, mainY, driftRadius),
                new Button("Item", 0x400, sideX, mainY-spacing*.5f, secondaryRadius),
                new Button("Swap", 0x10, sideX, mainY+spacing*.5f, secondaryRadius),
                new Button("B", 0x200, mainX, mainY-spacing, secondaryRadius),
                new Button("Start", 0x1000, left+w/2, edge-48*scale, 29*scale)
            };
        }
    }
    boolean holding() { return !pointers.isEmpty(); }
    void mode(boolean enabled, boolean menu) {
        if (this.enabled != enabled || this.menu != menu) clear();
        this.enabled = enabled; this.menu = menu;
    }
    void driving(boolean onTrack) {
        if (driving == onTrack) return;
        driving=onTrack;
        if (onTrack) pointers.entrySet().removeIf(e -> e.getValue().button == confirm);
        sample();
    }
    boolean down(int id, float x, float y) {
        Button found = null;
        if (enabled && !menu) {
            if (stick.contains(x,y) && pointers.values().stream().noneMatch(p -> p.button == stick)) found = stick;
            for (Button b : buttons) if (b.contains(x,y)) found = b;
            if (!driving && confirm.contains(x,y)) found=confirm;
        }
        if (found == null) return false;
        pointers.put(id,new Pointer(found,x,y)); sample(); return true;
    }
    void move(int id, float x, float y) {
        if (position(id, x, y)) sample();
    }
    // Android delivers all pointers in one motion event. Update their positions before sampling.
    boolean position(int id, float x, float y) {
        Pointer p = pointers.get(id);
        if (p == null || (p.x == x && p.y == y)) return false;
        p.x = x;
        p.y = y;
        return true;
    }
    void up(int id) {
        pointers.remove(id);
        sample();
    }
    void clear() { pointers.clear(); held=stickX=stickY=0; }
    void sample() {
        held=stickX=stickY=0;
        for (Pointer p : pointers.values()) {
            if (p.button == stick) {
                float x=(p.x-stick.x)/stick.radius, y=(stick.y-p.y)/stick.radius;
                float length=(float)Math.sqrt(x*x+y*y), divisor=Math.max(1,length);
                stickX=Math.round(x/divisor*100); stickY=Math.round(y/divisor*100);
            } else if (p.button.code > 0 && p.button.contains(p.x,p.y)) held |= p.button.code;
        }
    }
}
