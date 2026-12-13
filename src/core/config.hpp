#pragma once

#include "core/json.hpp"
#include "core/util.hpp"

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace nullex::core {

enum class SaslMechanism { none, plain, external };

struct NetworkConfig {
    std::string id;
    std::string name;
    std::string host;
    std::uint16_t port = 6697;
    bool tls = true;
    bool tls_verify = true;
    std::string tls_pin_sha256;
    std::string client_cert_thumbprint;

    std::string nick = "nullex_user";
    std::string alt_nick = "nullex_user_";
    std::string username = "nullex";
    std::string realname = "Nullex IRC";

    SaslMechanism sasl = SaslMechanism::none;
    std::string sasl_username;

    bool auto_connect = false;
    bool auto_reconnect = true;
    std::vector<std::string> auto_join;
    std::vector<std::string> perform;
    std::string quit_message = "Nullex — zero noise, pure relay";
};

struct UiConfig {
    bool compact_mode = false;
    bool show_timestamps = true;
    bool timestamp_seconds = false;
    bool show_join_part = true;
    bool show_members_panel = true;
    bool minimize_to_tray = true;
    bool notify_mentions = true;
    bool notify_dm = true;
    bool logging_enabled = true;
    int backlog_preload_lines = 100; // 0 = off, -1 = all, >0 = count
    std::string log_directory;       // empty = default %APPDATA%\Nullex\logs
    bool auto_check_updates = true;
    std::string font_family = "Geist Mono";
    bool mono_ui = false;
    std::string theme = "carbon";
    std::string message_layout = "columns";
    std::string fallback_encoding = "windows-1252";
    int font_size = 13;
    int sidebar_width = 248;
    int members_width = 224;
    int window_x = -1;
    int window_y = -1;
    int window_w = 1320;
    int window_h = 840;
    bool window_maximized = false;
    std::vector<std::string> highlight_words;
    std::vector<std::string> ignored_nicks;
};

struct Config {
    std::vector<NetworkConfig> networks;
    UiConfig ui;

    [[nodiscard]] static Config defaults();
    [[nodiscard]] static std::vector<NetworkConfig> built_in_presets();
    [[nodiscard]] static std::filesystem::path default_path();

    [[nodiscard]] json::Value to_json() const;
    [[nodiscard]] static Result<Config> from_json(const json::Value& v);

    [[nodiscard]] static Result<Config> load(const std::filesystem::path& path = {});
    [[nodiscard]] Result<> save(const std::filesystem::path& path = {}) const;

    [[nodiscard]] NetworkConfig* find_network(std::string_view id);
    [[nodiscard]] const NetworkConfig* find_network(std::string_view id) const;
};

[[nodiscard]] std::string sasl_to_string(SaslMechanism m);
[[nodiscard]] SaslMechanism sasl_from_string(std::string_view s);

} // namespace nullex::core
