#include <doctest/doctest.h>

#include "core/config.hpp"
#include "core/fonts.hpp"

#include <algorithm>
#include <filesystem>

using namespace nullex::core;

TEST_CASE("Config defaults, presets, and atomic save/load round-trip") {
    const auto dir = std::filesystem::temp_directory_path() / L"nullex_test_config";
    const auto file = dir / L"config.json";
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);

    // Loading a missing file returns starter defaults.
    auto cfg = Config::load(file);
    REQUIRE(cfg.has_value());
    REQUIRE(!cfg->networks.empty());
    CHECK(cfg->networks[0].host == "irc.libera.chat");
    CHECK(cfg->networks[0].port == 6697);
    CHECK(cfg->networks[0].tls == true);
    CHECK(cfg->ui.font_family == "Geist Mono");
    CHECK(cfg->ui.mono_ui == false);
    CHECK(cfg->ui.theme == "carbon");
    CHECK(cfg->ui.message_layout == "columns");
    CHECK(cfg->ui.backlog_preload_lines == 100);
    CHECK(cfg->ui.log_directory.empty());

    // Modify and persist.
    cfg->networks[0].nick = "giorgi";
    cfg->networks[0].sasl = SaslMechanism::plain;
    cfg->networks[0].sasl_username = "giorgi";
    cfg->networks[0].auto_join = {"#cpp", "#nullex"};
    cfg->ui.compact_mode = true;
    cfg->ui.font_family = "Cascadia Mono";
    cfg->ui.mono_ui = true;
    cfg->ui.theme = "mist";
    cfg->ui.message_layout = "cozy";
    cfg->ui.font_size = 14;
    cfg->ui.backlog_preload_lines = -1;
    cfg->ui.log_directory = R"(D:\IRC\ZNCLogs)";
    cfg->ui.highlight_words = {"nullex", "release"};
    REQUIRE(cfg->save(file).has_value());

    const auto loaded = Config::load(file);
    REQUIRE(loaded.has_value());
    const auto* net = loaded->find_network("libera");
    REQUIRE(net != nullptr);
    CHECK(net->nick == "giorgi");
    CHECK(net->sasl == SaslMechanism::plain);
    CHECK(net->sasl_username == "giorgi");
    REQUIRE(net->auto_join.size() == 2);
    CHECK(net->auto_join[1] == "#nullex");
    CHECK(loaded->ui.compact_mode == true);
    CHECK(loaded->ui.font_family == "Cascadia Mono");
    CHECK(loaded->ui.mono_ui == true);
    CHECK(loaded->ui.theme == "mist");
    CHECK(loaded->ui.message_layout == "cozy");
    CHECK(loaded->ui.font_size == 14);
    CHECK(loaded->ui.backlog_preload_lines == -1);
    CHECK(loaded->ui.log_directory == R"(D:\IRC\ZNCLogs)");
    REQUIRE(loaded->ui.highlight_words.size() == 2);

    std::filesystem::remove_all(dir, ec);
}

TEST_CASE("DirectWrite enumerates bundled Geist Mono and installed monospace fonts") {
    const auto fonts = enumerate_system_fonts();
    REQUIRE(!fonts.empty());
    CHECK(fonts.front().name == "Geist Mono");
    CHECK(fonts.front().bundled);
    CHECK(fonts.front().monospace);
    const bool has_consolas = std::ranges::any_of(
        fonts, [](const FontEntry& f) { return iequals_ascii(f.name, "Consolas") && f.monospace; });
    CHECK(has_consolas);
}
