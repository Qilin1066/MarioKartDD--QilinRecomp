package io.github.qilin1066.mkdd;

// Geometry and multi-pointer input without Android dependencies: the same
// implementation is exercised by the desktop JVM tests. Fingers are kept in
// plain arrays: a screen reports them up to 240 times a second while steering,
// and nothing is made for the garbage collector then.
final class TouchLayout {
    static final int STICK = -1;
    static final class Button {
        final String label, name;  // shown; kept under (the player's own places)
        final int code;
        final float x, y, radius;
        Button(String label, int code, float x, float y, float radius) { this(label, label, code, x, y, radius); }
        Button(String label, String name, int code, float x, float y, float radius) {
            this.label = label; this.name = name; this.code = code; this.x = x; this.y = y; this.radius = radius;
        }
        boolean contains(float px, float py) { return radius > 0 && (px-x)*(px-x)+(py-y)*(py-y) <= radius*radius; }
    }
    private static final int MOST_FINGERS = 16;
    private final int[] ids = new int[MOST_FINGERS];
    private final Button[] owners = new Button[MOST_FINGERS];
    private final float[] xs = new float[MOST_FINGERS], ys = new float[MOST_FINGERS];
    private int fingers;
    // A window narrower than the controls' usual size asks for (split screen, a window upright): the same scale made
    // them half a thumb wide. Android advises 48 dp for one, so there they keep that and stand closer together.
    private static final float NARROW = .7f;
    final float scale;
    final Button stick, confirm;
    final Button[] buttons;
    // The part of the screen the controls may take (inside a cut-out and the system's bars).
    private final float left, top, width, height, density;
    boolean menu, enabled, driving;
    int held, stickX, stickY;
    TouchLayout(float width, float height, float density, float left, float top, float right, float bottom) {
        this(width, height, density, left, top, right, bottom, 1);
    }
    // `size`: the player's own, as a part of the usual (GameActivity.LEAST_SIZE to MOST_SIZE percent).
    TouchLayout(float width, float height, float density, float left, float top, float right, float bottom, float size) {
        this(width, height, density, left, top, right, bottom, size, null);
    }
    // `places`: where the player put the controls (placesWith), or null.
    TouchLayout(float width, float height, float density, float left, float top, float right, float bottom, float size, String places) {
        float w = width-left-right, h = height-top-bottom, edge = height-bottom;
        float fit = Math.min(w/800, h/420);
        boolean narrow = fit > 0 && fit < NARROW*density;
        // (Narrow: a dp, times the player's size, as far as 340 by 226 of them fit.)
        float u = Math.min(density*size, Math.min(w/340, h/226));
        float usableScale = narrow ? .76f*u : Math.min(density*1.1f, fit) * size;
        scale = Float.isFinite(usableScale) && usableScale > 0 ? usableScale : 0;
        this.left = left; this.top = top; this.width = w; this.height = h; this.density = density;
        if (narrow) {
            // Each in dp from its corner; Start and Confirm at the top, beside Settings.
            float end = width-right;
            stick = placed(places, new Button("Steer", STICK, left+64*u, edge-64*u, 56*u));
            confirm = placed(places, new Button("Confirm", 0x100, left+92*u, top+36*u, 28*u));
            buttons = new Button[] {
                placed(places, new Button("Drift", 0x20, end-44*u, edge-66*u, 34*u)),
                placed(places, new Button("Item", 0x400, end-112*u, edge-94*u, 24*u)),
                placed(places, new Button("Swap", 0x10, end-112*u, edge-34*u, 24*u)),
                placed(places, new Button("B", 0x200, end-44*u, edge-140*u, 24*u)),
                placed(places, new Button("Start", 0x1000, left+32*u, top+36*u, 24*u))
            };
        } else {
            stick = placed(places, new Button("Steer", STICK, left+96*scale, edge-104*scale, 74*scale));
            confirm = placed(places, new Button("Confirm", 0x100, left+w/2+90*scale, edge-48*scale, 36*scale));
            float spacing=100*scale, secondaryRadius=30*scale, driftRadius=40*scale, margin=20*scale;
            float mainX=width-right-margin-driftRadius;
            float mainY=edge-margin-secondaryRadius-spacing*.5f;
            float sideX=mainX-spacing*(float)Math.sqrt(3)*.5f;
            buttons = new Button[] {
                placed(places, new Button("Drift", 0x20, mainX, mainY, driftRadius)),
                placed(places, new Button("Item", 0x400, sideX, mainY-spacing*.5f, secondaryRadius)),
                placed(places, new Button("Swap", 0x10, sideX, mainY+spacing*.5f, secondaryRadius)),
                placed(places, new Button("B", 0x200, mainX, mainY-spacing, secondaryRadius)),
                placed(places, new Button("Start", 0x1000, left+w/2, edge-48*scale, 29*scale))
            };
        }
    }
    // A control at the player's own place: "name=across,down;" each, its centre as parts of the usable
    // screen, so it fits another screen too. Beside or under the Settings button, never beneath it: that lies over
    // the controls and took their touches. What doesn't read, or isn't there, stays at its usual place.
    private Button placed(String places, Button usual) {
        float[] at = scale > 0 ? place(places, usual.name) : null;
        if (at == null) return usual;
        float r = usual.radius, x = inside(left+at[0]*width, left, width, r), y = inside(top+at[1]*height, top, height, r);
        // (GameActivity's: 96 by 48 dp, 8 dp down and 12 dp in from the top right.)
        float beside = left+width-108*density-r, under = top+56*density+r;
        if (x > beside && y < under) {
            boolean down = under+r <= top+height, across = beside-r >= left;
            if (!down && !across) return usual;
            if (down && (!across || under-y <= x-beside)) y = under;
            else x = beside;
        }
        return new Button(usual.label, usual.name, usual.code, x, y, r);
    }
    private static float inside(float at, float from, float length, float radius) {
        return length < 2*radius ? from+length/2 : Math.max(from+radius, Math.min(from+length-radius, at));
    }
    static float[] place(String places, String name) {
        if (places == null) return null;
        for (String item : places.split(";")) {
            int equals = item.indexOf('='), comma = item.indexOf(',');
            if (equals < 0 || comma < equals || !item.substring(0, equals).equals(name)) continue;
            try {
                float x = Float.parseFloat(item.substring(equals+1, comma)), y = Float.parseFloat(item.substring(comma+1));
                if (x >= 0 && x <= 1 && y >= 0 && y <= 1) return new float[] {x, y};
            } catch (NumberFormatException e) { return null; }
        }
        return null;
    }
    // `places` with one control moved to a point of the screen.
    String placesWith(String places, String name, float x, float y) {
        StringBuilder out = new StringBuilder();
        if (places != null)
            for (String item : places.split(";"))
                if (!item.isEmpty() && !item.startsWith(name + "=")) out.append(item).append(';');
        if (width <= 0 || height <= 0) return out.toString();
        return out.append(name).append('=').append(part((x-left)/width)).append(',').append(part((y-top)/height)).append(';').toString();
    }
    private static float part(float v) { return Math.round(Math.max(0, Math.min(1, v))*10000)/10000f; }
    // The control under a point, whichever are shown now (arranging them).
    Button at(float x, float y) {
        for (int i = buttons.length; i-- > 0; ) if (buttons[i].contains(x, y)) return buttons[i];
        return confirm.contains(x, y) ? confirm : stick.contains(x, y) ? stick : null;
    }
    boolean holding() { return fingers > 0; }
    boolean holds(Button button) {
        for (int i = 0; i < fingers; ++i) if (owners[i] == button) return true;
        return false;
    }
    void mode(boolean enabled, boolean menu) {
        if (this.enabled != enabled || this.menu != menu) clear();
        this.enabled = enabled; this.menu = menu;
    }
    void driving(boolean onTrack) {
        if (driving == onTrack) return;
        driving=onTrack;
        if (onTrack)
            for (int i = fingers; i-- > 0; ) if (owners[i] == confirm) drop(i);
        sample();
    }
    private void drop(int i) {
        --fingers;
        ids[i] = ids[fingers]; owners[i] = owners[fingers]; xs[i] = xs[fingers]; ys[i] = ys[fingers];
        owners[fingers] = null;
    }
    private int finger(int id) {
        for (int i = 0; i < fingers; ++i) if (ids[i] == id) return i;
        return -1;
    }
    boolean down(int id, float x, float y) {
        Button found = null;
        if (enabled && !menu) {
            if (stick.contains(x,y) && !holds(stick)) found = stick;
            for (Button b : buttons) if (b.contains(x,y)) found = b;
            if (!driving && confirm.contains(x,y)) found=confirm;
        }
        if (found == null) return false;
        int i = finger(id);
        if (i < 0) {
            if (fingers == MOST_FINGERS) return false;
            i = fingers++;
        }
        ids[i] = id; owners[i] = found; xs[i] = x; ys[i] = y;
        sample(); return true;
    }
    void move(int id, float x, float y) {
        if (position(id, x, y)) sample();
    }
    // Android delivers all pointers in one motion event. Update their positions before sampling.
    boolean position(int id, float x, float y) {
        int i = finger(id);
        if (i < 0 || (xs[i] == x && ys[i] == y)) return false;
        xs[i] = x;
        ys[i] = y;
        return true;
    }
    void up(int id) {
        int i = finger(id);
        if (i >= 0) drop(i);
        sample();
    }
    void clear() {
        while (fingers > 0) owners[--fingers] = null;
        held=stickX=stickY=0;
    }
    void sample() {
        held=stickX=stickY=0;
        for (int i = 0; i < fingers; ++i) {
            Button owner = owners[i];
            if (owner == stick) {
                float x=(xs[i]-stick.x)/stick.radius, y=(stick.y-ys[i])/stick.radius;
                float length=(float)Math.sqrt(x*x+y*y), divisor=Math.max(1,length);
                stickX=Math.round(x/divisor*100); stickY=Math.round(y/divisor*100);
            } else if (owner.code > 0 && owner.contains(xs[i],ys[i])) held |= owner.code;
        }
    }
}
