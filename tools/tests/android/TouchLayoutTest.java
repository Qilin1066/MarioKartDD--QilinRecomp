package io.github.qilin1066.mkdd;

public final class TouchLayoutTest {
    static int checks;
    static void check(boolean value, String message) {
        ++checks;
        if (!value) throw new AssertionError(message);
    }
    static TouchLayout.Button button(TouchLayout l, int code) {
        for (TouchLayout.Button b : l.buttons) if (b.code == code) return b;
        throw new AssertionError("missing button " + code);
    }
    public static void main(String[] args) {
        TouchLayout l=new TouchLayout(1920,1080,3,40,0,0,24);
        l.mode(true,false);
        l.driving(true);
        TouchLayout.Button b=button(l,0x200), r=button(l,0x20), item=button(l,0x400);
        TouchLayout.Button start=button(l,0x1000);
        for (TouchLayout.Button x : l.buttons) check(x.code != 0x100 && x.code != 0x40 && x.code != 0x800,
            "no accelerator or duplicate shoulder/item button in the driving layout");
        check(r.label.equals("Drift"),"one Drift button replaces the shoulders");
        check(item.label.equals("Item"),"one Item button replaces X and Y");
        check(l.down(10,l.stick.x,l.stick.y),"first finger captures the stick");
        l.move(10,l.stick.x+l.stick.radius*2,l.stick.y);
        check(l.stickX == 100 && l.stickY == 0,"dragging beyond the stick clamps its range");
        check(l.down(21,b.x,b.y) && l.down(37,r.x,r.y),"other fingers can hold B and drift together");
        check(l.held == (0x200|0x20) && l.stickX == 100,"steering, braking and drift coexist");
        l.down(99,item.x,item.y);
        check(l.held == (0x200|0x20|0x400),"Item triggers one item input while steering, braking and drifting");
        l.up(99); check(l.held == (0x200|0x20),"releasing Item preserves the other fingers");
        l.up(21); check(l.held == 0x20 && l.stickX == 100,"releasing B preserves the other fingers");
        l.down(60,b.x,b.y); check(l.held == (0x200|0x20),"B can be held while steering and drifting");
        l.move(60,b.x,b.y-b.radius*3); check(l.held == 0x20,"dragging off a button releases it");
        l.move(60,b.x,b.y); check(l.held == (0x200|0x20),"dragging back onto a held button restores it");
        l.up(60); check(l.held == 0x20,"releasing B has an independent edge");
        check(l.down(61,start.x,start.y) && l.held == (0x1000|0x20) && l.stickX == 100,
            "Start sends the GameCube button while steering and drifting");
        l.up(61); check(l.held == 0x20,"releasing Start preserves the other fingers");
        l.mode(true,true); check(l.held == 0 && l.stickX == 0,"opening F1 releases all driving fingers");
        check(!l.down(62,start.x,start.y),"Start is hidden with the F1 settings menu open");
        check(!l.down(1,b.x,b.y),"the overlay does not intercept settings taps at the B position");
        check(!l.down(2,700,300),"settings content receives touch through transparent space");
        check(!l.down(3,l.stick.x,l.stick.y),"the steering area is transparent to settings too");
        l.mode(false,false);
        check(!l.down(4,b.x,b.y),"launcher toggle disables the driving hit areas");
        l.clear(); check(l.held == 0 && l.stickX == 0 && l.stickY == 0,"cancel/background cannot leave held driving input");
        l.mode(true,false); l.driving(true);
        check(!l.down(70,l.confirm.x,l.confirm.y),"there is no confirmation hit area during driving");
        l.driving(false);
        check(l.down(73,start.x,start.y) && l.held == 0x1000,"Start is available at the title and pause menus");
        l.up(73);
        check(l.down(71,l.confirm.x,l.confirm.y) && l.held == 0x100,"Confirm is available in the game's menus");
        l.down(72,b.x,b.y); l.driving(true);
        check(l.held == 0x200,"starting a race releases Confirm while preserving a held B override");
        check(l.down(75,l.stick.x,l.stick.y), "a second pointer takes the stick");
        check(l.position(72,b.x,b.y-b.radius*2) && l.position(75,l.stick.x+l.stick.radius,l.stick.y),
            "a motion event can update two pointers");
        check(l.held == 0x200 && l.stickX == 0, "the sample stays stable until all pointers are updated");
        l.sample();
        check(l.held == 0 && l.stickX == 100, "one sample sees braking released and steering moved");
        check(!l.position(75,l.stick.x+l.stick.radius,l.stick.y) && !l.position(999,0,0),
            "identical motion and untracked fingers need no sample");
        // At the usual size and at both ends of the launcher's slider (GameActivity.LEAST_SIZE, MOST_SIZE).
        for (int[] size : new int[][] {{1280,720,2},{1920,1080,3},{2560,1600,2},{800,480,1}}) for (float part : new float[] {1, .6f, 1.2f}) {
            l=new TouchLayout(size[0],size[1],size[2],32,16,24,16,part);
            for (TouchLayout.Button x : l.buttons) {
                check(x.x-x.radius >= 32 && x.x+x.radius <= size[0]-24 && x.y-x.radius >= 16 && x.y+x.radius <= size[1]-16,
                      "buttons stay in the safe area");
                for (TouchLayout.Button y : l.buttons) if (x != y)
                    check(Math.hypot(x.x-y.x,x.y-y.y) > x.radius+y.radius,"button hit areas do not overlap");
                check(Math.hypot(x.x-l.confirm.x,x.y-l.confirm.y) > x.radius+l.confirm.radius,"menu Confirm does not overlap other controls");
            }
            l.mode(true,false);
            l.down(1,l.stick.x,l.stick.y); l.move(1,l.stick.x+l.stick.radius,l.stick.y-l.stick.radius);
            check(l.stickX > 0 && l.stickY > 0 && Math.hypot(l.stickX,l.stickY) <= 101,"diagonal steering keeps a circular range");
        }
        for (TouchLayout unusable : new TouchLayout[] {
                new TouchLayout(40, 20, 1, 25, 15, 25, 15),
                new TouchLayout(40, 20, Float.NaN, 0, 0, 0, 0),
                new TouchLayout(0, 20, 1, 0, 0, 0, 0)}) {
            unusable.mode(true, false);
            check(unusable.scale == 0 && !unusable.down(1, unusable.stick.x, unusable.stick.y)
                      && !unusable.down(2, unusable.confirm.x, unusable.confirm.y)
                      && unusable.held == 0 && unusable.stickX == 0 && unusable.stickY == 0,
                  "temporary zero-area or invalid layouts expose no touch controls");
        }
        // The player's own places: parts of the usable screen, kept inside it, and nothing else read as one.
        l=new TouchLayout(1920,1080,3,40,0,0,24);
        String places=l.placesWith(null,"Drift",500,300);
        TouchLayout own=new TouchLayout(1920,1080,3,40,0,0,24,1,places);
        TouchLayout.Button drift=button(own,0x20);
        check(Math.abs(drift.x-500) < 1 && Math.abs(drift.y-300) < 1 && drift.radius == button(l,0x20).radius, "a control stays where it was put");
        check(button(own,0x400).x == button(l,0x400).x && own.stick.x == l.stick.x, "the others stay where they were");
        for (float[] corner : new float[][] {{1919,0},{1919,150},{1500,30},{1700,120}}) for (String name : new String[] {"Drift","Steer","B"}) {
            own=new TouchLayout(1920,1080,3,40,0,0,24,1,l.placesWith(null,name,corner[0],corner[1]));
            TouchLayout.Button x=name.equals("Steer") ? own.stick : button(own,name.equals("B") ? 0x200 : 0x20);
            check((x.x+x.radius <= 1920-108*3+.1f || x.y-x.radius >= 56*3-.1f) && x.x-x.radius >= 40 && x.x+x.radius <= 1920.1f
                      && x.y-x.radius >= 0 && x.y+x.radius <= 1056, "a control put on the Settings button lands beside or under it: " + name);
        }
        places=own.placesWith(null,"Drift",500,300);
        places=own.placesWith(places,"Steer",-500,99999);
        own=new TouchLayout(1920,1080,3,40,0,0,24,1,places);
        check(Math.abs(own.stick.x-own.stick.radius-40) < .1f && Math.abs(own.stick.y+own.stick.radius-1056) < .1f, "off the screen: at its edge");
        places=own.placesWith(places,"Drift",900,500);
        check(places.indexOf("Drift=") == places.lastIndexOf("Drift=") && places.contains("Steer="), "one place for each control");
        TouchLayout other=new TouchLayout(1280,720,2,0,0,0,0,1,places);
        for (TouchLayout.Button x : other.buttons)
            check(x.x-x.radius >= 0 && x.x+x.radius <= 1280 && x.y-x.radius >= 0 && x.y+x.radius <= 720, "another screen has them inside too");
        for (String bad : new String[] {"", ";;", "Drift", "Drift=", "Drift=a,b;", "Drift=2,0;", "Drift=NaN,0;", "Drift=.5", "=,", ",="}) {
            TouchLayout.Button x=button(new TouchLayout(1920,1080,3,40,0,0,24,1,bad),0x20);
            check(x.x == button(l,0x20).x && x.y == button(l,0x20).y, "a place that doesn't read is the usual one: " + bad);
        }
        check(l.at(l.stick.x,l.stick.y) == l.stick && l.at(l.confirm.x,l.confirm.y) == l.confirm && l.at(b.x,b.y).code == 0x200 && l.at(700,300) == null,
            "the control under a finger");
        l.mode(true,false);
        for (int finger=0; finger<40; ++finger) l.down(finger,item.x,item.y);
        for (int finger=0; finger<40; ++finger) l.up(finger);
        check(!l.holding() && l.held == 0, "more fingers than there are hands for");
        // Half a screen and windows upright: every control a thumb wide (48 dp), apart, inside and clear of Settings.
        for (int[] window : new int[][] {{400,360},{360,800},{340,340},{420,700},{380,336},{500,420}}) for (float density : new float[] {1.5f,2,3.5f}) {
            l=new TouchLayout(window[0]*density,window[1]*density,density,0,0,0,0,1);
            l.mode(true,false);
            java.util.List<TouchLayout.Button> narrow=new java.util.ArrayList<>(java.util.Arrays.asList(l.buttons));
            narrow.add(l.stick);
            narrow.add(l.confirm);
            for (TouchLayout.Button spot : narrow) {
                check(spot.radius*2 >= 47.4f*density,"a thumb wide in a narrow window: " + spot.label);
                check(spot.x-spot.radius >= 0 && spot.x+spot.radius <= window[0]*density && spot.y-spot.radius >= 0 && spot.y+spot.radius <= window[1]*density,"inside a narrow window: " + spot.label);
                check(spot.x+spot.radius < (window[0]-108)*density || spot.y-spot.radius > 56*density,"clear of Settings in a narrow window: " + spot.label);
                for (TouchLayout.Button near : narrow) if (spot != near)
                    check(Math.hypot(spot.x-near.x,spot.y-near.y) > spot.radius+near.radius,"apart in a narrow window: " + spot.label + " " + near.label);
            }
        }
        check(new TouchLayout(800,720,2,0,0,0,0,.6f).stick.radius < new TouchLayout(800,720,2,0,0,0,0,1).stick.radius,"the player's size counts in a narrow window too");
        System.out.println("Touch layout: " + checks + " checks passed");
    }
}
