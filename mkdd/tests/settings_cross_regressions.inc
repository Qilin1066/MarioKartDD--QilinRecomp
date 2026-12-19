// Public settings entry points must reject embedded string terminators.
void test_cross_game_settings() {
    mkdd::Settings settings;
    std::string error;
    for (bool quoted : {false, true}) {
        std::string text = "[display]\ngpu = ";
        if (quoted) text += '"';
        text += "adapter"; text += char(0); text += "suffix";
        if (quoted) text += '"';
        text += '\n';
        if (mkdd::parse_settings(text, settings, error)) { ++g_failures; std::fprintf(stderr, "accepted NUL in GPU setting\n"); }
    }
    settings.scale = 0;
#if defined(QILIN_ANDROID)
    constexpr unsigned expected_scale = 1;
#else
    constexpr unsigned expected_scale = 8;
#endif
    if (mkdd::render_scale(settings, std::numeric_limits<int>::max()) != expected_scale) {
        ++g_failures;
        std::fprintf(stderr, "unexpected automatic render scale at maximum height\n");
    }
}
