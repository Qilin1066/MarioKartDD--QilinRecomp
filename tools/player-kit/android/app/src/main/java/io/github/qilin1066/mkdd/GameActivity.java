package io.github.qilin1066.mkdd;

import org.libsdl.app.SDLActivity;

public final class GameActivity extends SDLActivity {
    @Override protected String[] getLibraries() { return new String[] { "main" }; }
    @Override protected String[] getArguments() {
        return new String[] { LauncherActivity.discFile(this).getAbsolutePath() };
    }
}
