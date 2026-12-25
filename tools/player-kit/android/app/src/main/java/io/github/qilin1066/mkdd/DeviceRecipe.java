package io.github.qilin1066.mkdd;

import android.content.Context;
import java.io.File;
import java.io.IOException;
import java.nio.file.Path;
import java.util.List;

final class DeviceRecipe {
    private DeviceRecipe() {}

    static File input(Context context) { return LauncherActivity.discFile(context); }
    static File identityFile(Context context) { return input(context); }
    static List<String> compilerFlags() { return List.of(); }

    static void checkDisc(Context context, Path work, File disc) throws IOException, InterruptedException {
        DeviceBuild.run(context, work, "Disc check", List.of(DeviceBuild.tool(context, "qilin_lift").getPath(),
            "identify", disc.getPath(), "--json", "--build", "Mario Kart: Double Dash!! (USA)"));
    }

    static void generate(Context context, File disc, Path kit, Path stage, Path output)
            throws IOException, InterruptedException {
        Path dol = stage.resolve("main.dol");
        DeviceBuild.runAgain(context, stage, "Disc extraction", List.of(DeviceBuild.tool(context, "qilin_disc").getPath(),
            "dol", disc.getPath(), dol.toString()), output);
        DeviceBuild.runAgain(context, stage, "Game recompiler", List.of(DeviceBuild.tool(context, "qilin_lift").getPath(),
            "lift", dol.toString(), "-o", output.toString(), "--plans", kit.resolve("plans").toString(),
            "--files", "96"), output);
        DeviceBuild.runAgain(context, stage, "Audio recompiler", List.of(DeviceBuild.tool(context, "qilin_dsp").getPath(),
            "lift", dol.toString(), "-o", output.resolve("dsp_ucode.cpp").toString()), output);
    }
}
