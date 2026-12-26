package io.github.qilin1066.mkdd;

import android.content.Context;
import java.io.BufferedReader;
import java.io.IOException;
import java.io.InputStream;
import java.io.InputStreamReader;
import java.io.Reader;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.List;
import java.util.Map;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

/** What Say's table has no line for: the rarer messages, in German, French, Spanish and Italian, from res/raw/phrases.txt (the
    same in every game's app) and phrases_game.txt, a phrase a line: English, German, French, Spanish, Italian, with tabs
    between them, {0} for a part that changes. */
final class Phrases {
    private static final List<String> LANGUAGES = List.of("en", "de", "fr", "es", "it");
    private static Phrases phrases_now;
    private final String language;
    private final Map<String, String> phrases = new HashMap<>();
    private static final class Shape {
        final Pattern pattern;
        final String text;
        final int fixed;
        Shape(Pattern pattern, String text, int fixed) { this.pattern = pattern; this.text = text; this.fixed = fixed; }
    }
    private final List<Shape> shapes = new ArrayList<>();

    /** Say asks here from now on. */
    static void open(Context context) {
        Context app = context.getApplicationContext();
        Say.more = (english, language) -> english.isEmpty() || LANGUAGES.indexOf(language) < 1 ? english : in(app, language).translate(english);
    }
    // A text is looked for whole, else line by line, else by sentences. What has no phrase stays English.
    private static synchronized Phrases in(Context context, String language) {
        if (phrases_now == null || !phrases_now.language.equals(language)) {
            Phrases made = new Phrases(language);
            for (int file : new int[] { R.raw.phrases, R.raw.phrases_game }) {
                try (InputStream in = context.getResources().openRawResource(file)) {
                    made.read(new InputStreamReader(in, StandardCharsets.UTF_8));
                } catch (IOException e) {
                    android.util.Log.w("QilinLauncher", "The phrases can't be read", e);
                }
            }
            phrases_now = made;
        }
        return phrases_now;
    }

    Phrases(String language) { this.language = language; }
    void read(Reader from) throws IOException {
        int column = LANGUAGES.indexOf(language);
        BufferedReader lines = new BufferedReader(from);
        for (String line; (line = lines.readLine()) != null;) {
            String[] row = line.split("\t", -1);
            if (line.startsWith("#") || row.length != LANGUAGES.size()) continue;
            if (!row[0].contains("{0}")) { phrases.put(row[0], row[column]); continue; }
            StringBuilder pattern = new StringBuilder();
            int end = 0;
            for (Matcher part = PART.matcher(row[0]); part.find(); end = part.end())
                pattern.append(Pattern.quote(row[0].substring(end, part.start()))).append("(.+?)");
            shapes.add(new Shape(Pattern.compile(pattern.append(Pattern.quote(row[0].substring(end))).toString(), Pattern.DOTALL), row[column], PART.matcher(row[0]).replaceAll("").length()));
        }
        shapes.sort((a, b) -> b.fixed - a.fixed);  // the one that says most first
    }
    private static final Pattern PART = Pattern.compile("\\{\\d\\}"), SENTENCE = Pattern.compile("(?<=[.!?]) (?=[\\p{Lu}])");

    String translate(String text) {
        String whole = whole(text);
        if (whole != null) return whole;
        for (Pattern between : new Pattern[] { NEW_LINE, SENTENCE }) {
            String[] parts = between.split(text, -1);
            if (parts.length < 2) continue;
            for (int i = 0; i < parts.length; ++i) parts[i] = translate(parts[i]);
            return String.join(between == NEW_LINE ? "\n" : " ", parts);
        }
        return text;
    }
    private static final Pattern NEW_LINE = Pattern.compile("\n");
    // Whether a changing part took in the end of a sentence: the text is more than this phrase.
    private static boolean spans(Matcher m) {
        for (int i = 1; i <= m.groupCount(); ++i) if (SENTENCE.matcher(m.group(i)).find()) return true;
        return false;
    }
    private String whole(String text) {
        String phrase = phrases.get(text);
        if (phrase != null) return phrase;
        for (Shape shape : shapes) {
            Matcher m = shape.pattern.matcher(text);
            if (!m.matches() || spans(m)) continue;
            StringBuilder made = new StringBuilder();
            int end = 0;
            for (Matcher part = PART.matcher(shape.text); part.find(); end = part.end()) {
                String value = m.group(part.group().charAt(1) - '0' + 1), known = phrases.get(value);
                made.append(shape.text, end, part.start()).append(known != null ? known : value);
            }
            return made.append(shape.text.substring(end)).toString();
        }
        return null;
    }
}
