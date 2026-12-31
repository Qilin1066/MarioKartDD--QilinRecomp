package io.github.qilin1066.mkdd;

// What the game asks of the phone it runs on, decided without Android (PhoneRulesTest).
final class PhoneRules {
    private PhoneRules() {}
    // The bits of GameActivity.nativeWaitUiState (mkdd/src/android_touch.cpp, ui_state).
    static final int MENU = 1, DRIVING = 2, BETWEEN = 4, QUICK = 8, HOT = 16, LAN = 32, FIFTY = 64;
    // The player's own number of pictures a second (frame_rate = a number), 0: none. Ten bits.
    static int number(int state) { return state >> 8 & 0x3FF; }
    // GameManager's (android.app.GameManager.GAME_MODE_*).
    static final int MODE_PERFORMANCE = 2, MODE_BATTERY = 3;

    // The refresh rate to ask the display for, of those it has. Pictures between the game's frames
    // are drawn at the display's rate: the highest (Android keeps some phones' games at 60
    // otherwise), or, at the player's own `number` a second, that or the next one it fits in, if there is one.
    // The game's own 60 a second (50 of a European disc's: `fifty`): a rate they fit in evenly. On a
    // 90 Hz screen every other frame would stay twice as long, so 60; where the screen has 120, that one
    // shows a frame sooner and is taken unless the phone is hot or saving its battery. 0: no wish.
    static float refresh(float[] rates, boolean between, int number, boolean fifty, boolean quick, boolean sparing) {
        boolean pictures = between && !sparing;
        if (pictures && number <= 0) return highest(rates);
        // (59.94 is as good as 60; a number typed is meant: 61 isn't 60.)
        float even = pictures ? even(rates, number, .6f, false) : even(rates, fifty ? 50 : 60, 1.5f, quick && !sparing);
        return pictures && even == 0 ? highest(rates) : even;
    }
    // Whether the game has been told that it is in front. Another window can keep Android's focus while the player
    // plays (a handheld's floating panel, a chat bubble, the other half of a split screen): the game was then paused,
    // or took no control, for as long. What a player does reaches a window only when it is meant for it, so a touch
    // or a press that arrives puts the game in front again.
    static final class Focus {
        private boolean told = true;
        void system(boolean has) { told = has; }
        // A touch or a press came: true if the game must be told that it is in front.
        boolean input() {
            if (told) return false;
            return told = true;
        }
    }
    private static boolean known(float rate) { return rate > 0 && rate <= 1000; }
    private static float highest(float[] rates) {
        float highest = 0;
        for (float rate : rates) if (known(rate)) highest = Math.max(highest, rate);
        return highest;
    }
    // The lowest (`most`: the highest) of the rates that is a whole multiple of `of`, give or take `off` each time.
    private static float even(float[] rates, int of, float off, boolean most) {
        float even = 0;
        for (float rate : rates) {
            if (!known(rate)) continue;
            int times = Math.round(rate / of);
            if (times < 1 || Math.abs(rate - of*times) > off*times) continue;
            if (even == 0 || (most ? rate > even : rate < even)) even = rate;
        }
        return even;
    }
}
