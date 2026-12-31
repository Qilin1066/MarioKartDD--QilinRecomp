package io.github.qilin1066.mkdd;

// The display's rate asked for (PhoneRules), and the app's texts in each language (Say).
public final class PhoneRulesTest {
    static int checks;
    static void check(boolean value, String message) {
        ++checks;
        if (!value) throw new AssertionError(message);
    }
    static void rate(float expected, float[] rates, boolean between, boolean quick, boolean sparing, String message) {
        float got = PhoneRules.refresh(rates, between, 0, false, quick, sparing);
        check(Math.abs(got - expected) < .01f, message + ": " + got);
    }
    static void wish(float expected, float[] rates, boolean between, int number, boolean fifty, boolean quick, boolean sparing, String message) {
        float got = PhoneRules.refresh(rates, between, number, fifty, quick, sparing);
        check(Math.abs(got - expected) < .01f, message + ": " + got);
    }
    public static void main(String[] args) {
        float[] pixel = {60, 120}, ninety = {60, 90}, many = {60.000004f, 90, 120.00001f, 144}, fixed = {59.94f}, odd = {90, 144};
        rate(120, pixel, true, false, false, "pictures between frames: the display's highest");
        rate(120, pixel, false, true, false, "the game's own rate, low delay: 120, which 60 fits in");
        rate(60, pixel, false, false, false, "the game's own rate without low delay: 60");
        rate(60, pixel, false, true, true, "saving battery or hot: 60");
        rate(60, pixel, true, true, true, "saving battery or hot, whatever is asked for: 60");
        rate(60, ninety, false, true, false, "never 90 for 60 frames a second");
        rate(90, ninety, true, true, false, "90 with pictures between");
        rate(120, many, false, true, false, "120, not 144");
        rate(144, many, true, true, false, "144 with pictures between");
        rate(59.94f, fixed, false, true, false, "a display's only rate");
        rate(0, odd, false, true, false, "no rate the game's frames fit in: no wish");
        rate(0, new float[0], true, true, false, "nothing known: no wish");
        rate(60, new float[] {Float.NaN, -1, 60, 1e9f}, true, true, false, "nonsense left out");
        // A European game's 50 frames a second, and the player's own number of pictures.
        float[] tv = {50, 60, 100, 120}, hundred = {60, 100};
        wish(50, tv, false, 0, true, false, false, "the game's own rate: its field rate, 50");
        wish(100, tv, false, 0, true, true, false, "50 frames, low delay: 100, which 50 fits in");
        wish(50, tv, false, 0, true, true, true, "50 frames, hot or saving: 50");
        wish(100, hundred, false, 0, true, false, false, "the multiple of 50 the screen has");
        wish(0, pixel, false, 0, true, true, false, "none that 50 fits in: no wish");
        wish(60, tv, false, 0, false, false, false, "60 frames: not 50");
        wish(90, many, true, 90, false, true, false, "between frames: the rate chosen");
        wish(90, new float[] {60, 90, 180}, true, 90, false, true, false, "that rate, not twice it");
        wish(120, many, true, 40, false, false, false, "a multiple of the rate chosen");
        wish(144, many, true, 75, false, false, false, "a number no rate fits: the highest");
        wish(59.94f, new float[] {59.94f, 119.88f}, true, 60, false, false, false, "a television's 59.94 for 60");
        wish(120, pixel, true, 61, false, false, false, "61 isn't 60");
        wish(60, many, true, 90, false, true, true, "hot or saving: the game's own rate, whatever number");
        wish(120, tv, true, 0, true, false, false, "between frames without a number: the highest");
        check(PhoneRules.number(PhoneRules.BETWEEN | PhoneRules.FIFTY | 144 << 8) == 144 && PhoneRules.number(127) == 0
              && PhoneRules.number(1000 << 8 | 63) == 1000, "the number among the state's bits");

        // Another window keeps the focus and the game is played all the same: told once that it is in front.
        PhoneRules.Focus focus = new PhoneRules.Focus();
        check(!focus.input(), "in front from the start: nothing to tell");
        focus.system(false);
        check(focus.input() && !focus.input(), "a touch while a panel has the focus: told, once");
        focus.system(false);
        check(focus.input(), "the focus lost again: told again");
        focus.system(false); focus.system(true);
        check(!focus.input(), "Android gave the focus back itself");

        for (String[] row : Say.TEXTS) {
            check(row.length == Say.LANGUAGES.length, "a text in every language: " + row[0]);
            for (String text : row) {
                check(!text.trim().isEmpty(), "no empty text: " + row[0]);
                for (int i = 0; i < 4; ++i)
                    check(row[0].contains("{" + i + "}") == text.contains("{" + i + "}"), "the same places in: " + text);
            }
        }
        check(Say.in("Play", "de").equals("Spielen") && Say.in("Play", "en").equals("Play") && Say.in("Play", "ja").equals("Play"), "a whole text");
        check(Say.in("Compiling the game: 50 of 96 files (40 kept from last time), 4 at a time…", "fr")
            .equals("Compilation du jeu : 50 fichiers sur 96 (40 gardés de la dernière fois), 4 à la fois…"), "a text with counts");
        check(Say.in("Compiling the game: 96 of 96 files…", "de").equals("Spiel wird übersetzt: 96 von 96 Dateien …"), "its shorter form");
        check(Say.in(Troubleshooting.copyProgress(700L << 20, 1400L << 20), "es").equals("Copiando la imagen del juego… 700 de 1400 MB (50 %)"), "the copy's progress");
        check(!Say.in(Troubleshooting.spaceShortfall(1400L << 20, 0), "it").startsWith("Copying"), "the room needed");
        check(!Say.in(Troubleshooting.buildSpaceShortfall(false, 0, 0), "nl").startsWith("Building"), "the room for the build");
        check(!Say.in(Troubleshooting.vulkanMissing(0x00401000), "pt").startsWith("This"), "the driver's version");
        check(Say.in("an error nobody wrote a line for", "de").equals("an error nobody wrote a line for") && Say.in(null, "de") == null, "the rest as it is");
        System.out.println("Phone rules and texts: " + checks + " checks passed");
    }
}
