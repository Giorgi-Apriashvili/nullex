#include "core/config.hpp"

#include <algorithm>

namespace nullex::core {

std::string sasl_to_string(SaslMechanism m) {
    switch (m) {
    case SaslMechanism::plain: return "plain";
    case SaslMechanism::external: return "external";
    default: return "none";
    }
}

SaslMechanism sasl_from_string(std::string_view s) {
    if (iequals_ascii(s, "plain")) return SaslMechanism::plain;
    if (iequals_ascii(s, "external")) return SaslMechanism::external;
    return SaslMechanism::none;
}

std::vector<NetworkConfig> Config::built_in_presets() {
    std::vector<NetworkConfig> list;

    NetworkConfig libera;
    libera.id = "libera";
    libera.name = "Libera.Chat";
    libera.host = "irc.libera.chat";
    libera.port = 6697;
    libera.tls = true;
    libera.auto_join = {"#libera"};
    list.push_back(std::move(libera));

    NetworkConfig oftc;
    oftc.id = "oftc";
    oftc.name = "OFTC";
    oftc.host = "irc.oftc.net";
    oftc.port = 6697;
    oftc.tls = true;
    oftc.auto_join = {"#oftc"};
    list.push_back(std::move(oftc));

    NetworkConfig rizon;
    rizon.id = "rizon";
    rizon.name = "Rizon";
    rizon.host = "irc.rizon.net";
    rizon.port = 6697;
    rizon.tls = true;
    list.push_back(std::move(rizon));

    NetworkConfig efnet;
    efnet.id = "efnet";
    efnet.name = "EFNet";
    efnet.host = "irc.efnet.org";
    efnet.port = 6697;
    efnet.tls = true;
    list.push_back(std::move(efnet));

    return list;
}

Config Config::defaults() {
    Config cfg;
    cfg.networks.push_back(built_in_presets().front());
    return cfg;
}

std::filesystem::path Config::default_path() { return app_data_dir() / L"config.json"; }

namespace {

json::Value strings_to_json(const std::vector<std::string>& items) {
    json::Value arr = json::Value::array();
    for (const auto& s : items) arr.push(json::Value::string(s));
    return arr;
}

std::vector<std::string> strings_from_json(const json::Value* v) {
    std::vector<std::string> out;
    if (!v || v->kind != json::Value::Kind::array_v) return out;
    for (const auto& item : v->array_val) {
        if (item.kind == json::Value::Kind::string_v && !item.string_val.empty()) {
            out.push_back(item.string_val);
        }
    }
    return out;
}

json::Value network_to_json(const NetworkConfig& n) {
    return json::Value::object()
        .set("id", json::Value::string(n.id))
        .set("name", json::Value::string(n.name))
        .set("host", json::Value::string(n.host))
        .set("port", json::Value::integer(n.port))
        .set("tls", json::Value::boolean(n.tls))
        .set("tlsVerify", json::Value::boolean(n.tls_verify))
        .set("tlsPinSha256", json::Value::string(n.tls_pin_sha256))
        .set("clientCertThumbprint", json::Value::string(n.client_cert_thumbprint))
        .set("nick", json::Value::string(n.nick))
        .set("altNick", json::Value::string(n.alt_nick))
        .set("username", json::Value::string(n.username))
        .set("realname", json::Value::string(n.realname))
        .set("sasl", json::Value::string(sasl_to_string(n.sasl)))
        .set("saslUsername", json::Value::string(n.sasl_username))
        .set("autoConnect", json::Value::boolean(n.auto_connect))
        .set("autoReconnect", json::Value::boolean(n.auto_reconnect))
        .set("autoJoin", strings_to_json(n.auto_join))
        .set("perform", strings_to_json(n.perform))
        .set("quitMessage", json::Value::string(n.quit_message));
}

NetworkConfig network_from_json(const json::Value& v) {
    NetworkConfig n;
    if (auto s = v.string_of("id")) n.id = *s;
    if (auto s = v.string_of("name")) n.name = *s;
    if (auto s = v.string_of("host")) n.host = *s;
    if (auto p = v.int_of("port"); p && *p >= 1 && *p <= 65535) {
        n.port = static_cast<std::uint16_t>(*p);
    }
    if (auto b = v.bool_of("tls")) n.tls = *b;
    if (auto b = v.bool_of("tlsVerify")) n.tls_verify = *b;
    if (auto s = v.string_of("tlsPinSha256")) n.tls_pin_sha256 = *s;
    if (auto s = v.string_of("clientCertThumbprint")) n.client_cert_thumbprint = *s;
    if (auto s = v.string_of("nick"); s && !s->empty()) n.nick = *s;
    if (auto s = v.string_of("altNick")) n.alt_nick = *s;
    if (auto s = v.string_of("username"); s && !s->empty()) n.username = *s;
    if (auto s = v.string_of("realname"); s && !s->empty()) n.realname = *s;
    if (auto s = v.string_of("sasl")) n.sasl = sasl_from_string(*s);
    if (auto s = v.string_of("saslUsername")) n.sasl_username = *s;
    if (auto b = v.bool_of("autoConnect")) n.auto_connect = *b;
    if (auto b = v.bool_of("autoReconnect")) n.auto_reconnect = *b;
    n.auto_join = strings_from_json(v.find("autoJoin"));
    n.perform = strings_from_json(v.find("perform"));
    if (auto s = v.string_of("quitMessage")) n.quit_message = *s;
    if (n.id.empty()) n.id = to_lower_ascii(n.name.empty() ? n.host : n.name);
    if (n.name.empty()) n.name = n.host;
    return n;
}

} // namespace

json::Value Config::to_json() const {
    json::Value nets = json::Value::array();
    for (const auto& n : networks) nets.push(network_to_json(n));

    json::Value ui_obj = json::Value::object()
                             .set("compactMode", json::Value::boolean(ui.compact_mode))
                             .set("showTimestamps", json::Value::boolean(ui.show_timestamps))
                             .set("timestampSeconds", json::Value::boolean(ui.timestamp_seconds))
                             .set("showJoinPart", json::Value::boolean(ui.show_join_part))
                             .set("showMembersPanel", json::Value::boolean(ui.show_members_panel))
                             .set("minimizeToTray", json::Value::boolean(ui.minimize_to_tray))
                             .set("notifyMentions", json::Value::boolean(ui.notify_mentions))
                             .set("notifyDm", json::Value::boolean(ui.notify_dm))
                             .set("loggingEnabled", json::Value::boolean(ui.logging_enabled))
                             .set("backlogPreloadLines", json::Value::integer(ui.backlog_preload_lines))
                             .set("logDirectory", json::Value::string(ui.log_directory))
                             .set("autoCheckUpdates", json::Value::boolean(ui.auto_check_updates))
                             .set("fontFamily", json::Value::string(ui.font_family))
                             .set("monoUi", json::Value::boolean(ui.mono_ui))
                             .set("theme", json::Value::string(ui.theme))
                             .set("messageLayout", json::Value::string(ui.message_layout))
                             .set("fallbackEncoding", json::Value::string(ui.fallback_encoding))
                             .set("fontSize", json::Value::integer(ui.font_size))
                             .set("sidebarWidth", json::Value::integer(ui.sidebar_width))
                             .set("membersWidth", json::Value::integer(ui.members_width))
                             .set("windowX", json::Value::integer(ui.window_x))
                             .set("windowY", json::Value::integer(ui.window_y))
                             .set("windowW", json::Value::integer(ui.window_w))
                             .set("windowH", json::Value::integer(ui.window_h))
                             .set("windowMaximized", json::Value::boolean(ui.window_maximized))
                             .set("highlightWords", strings_to_json(ui.highlight_words))
                             .set("ignoredNicks", strings_to_json(ui.ignored_nicks));

    return json::Value::object()
        .set("schemaVersion", json::Value::integer(1))
        .set("networks", std::move(nets))
        .set("ui", std::move(ui_obj));
}

Result<Config> Config::from_json(const json::Value& v) {
    if (v.kind != json::Value::Kind::object_v) return fail("config root is not a JSON object");
    Config cfg;
    if (const auto* nets = v.find("networks"); nets && nets->kind == json::Value::Kind::array_v) {
        for (const auto& item : nets->array_val) {
            if (item.kind == json::Value::Kind::object_v) {
                auto net = network_from_json(item);
                if (!net.host.empty()) cfg.networks.push_back(std::move(net));
            }
        }
    }
    if (const auto* u = v.find("ui"); u && u->kind == json::Value::Kind::object_v) {
        if (auto b = u->bool_of("compactMode")) cfg.ui.compact_mode = *b;
        if (auto b = u->bool_of("showTimestamps")) cfg.ui.show_timestamps = *b;
        if (auto b = u->bool_of("timestampSeconds")) cfg.ui.timestamp_seconds = *b;
        if (auto b = u->bool_of("showJoinPart")) cfg.ui.show_join_part = *b;
        if (auto b = u->bool_of("showMembersPanel")) cfg.ui.show_members_panel = *b;
        if (auto b = u->bool_of("minimizeToTray")) cfg.ui.minimize_to_tray = *b;
        if (auto b = u->bool_of("notifyMentions")) cfg.ui.notify_mentions = *b;
        if (auto b = u->bool_of("notifyDm")) cfg.ui.notify_dm = *b;
        if (auto b = u->bool_of("loggingEnabled")) cfg.ui.logging_enabled = *b;
        if (auto n = u->int_of("backlogPreloadLines")) {
            const int val = static_cast<int>(*n);
            cfg.ui.backlog_preload_lines = val < 0 ? -1 : std::clamp<int>(val, 0, 100'000);
        }
        if (auto s = u->string_of("logDirectory")) {
            cfg.ui.log_directory = std::string(trim(*s));
        }
        if (auto b = u->bool_of("autoCheckUpdates")) cfg.ui.auto_check_updates = *b;
        if (auto s = u->string_of("fontFamily"); s && !s->empty()) cfg.ui.font_family = *s;
        if (auto b = u->bool_of("monoUi")) cfg.ui.mono_ui = *b;
        if (auto s = u->string_of("theme"); s && !s->empty()) cfg.ui.theme = *s;
        if (auto s = u->string_of("messageLayout"); s && (*s == "columns" || *s == "cozy")) {
            cfg.ui.message_layout = *s;
        }
        if (auto s = u->string_of("fallbackEncoding"); s && !s->empty()) {
            cfg.ui.fallback_encoding = *s;
        }
        if (auto n = u->int_of("fontSize")) cfg.ui.font_size = std::clamp<int>(static_cast<int>(*n), 10, 22);
        if (auto n = u->int_of("sidebarWidth")) {
            cfg.ui.sidebar_width = std::clamp<int>(static_cast<int>(*n), 180, 420);
        }
        if (auto n = u->int_of("membersWidth")) {
            cfg.ui.members_width = std::clamp<int>(static_cast<int>(*n), 160, 360);
        }
        if (auto n = u->int_of("windowX")) cfg.ui.window_x = static_cast<int>(*n);
        if (auto n = u->int_of("windowY")) cfg.ui.window_y = static_cast<int>(*n);
        if (auto n = u->int_of("windowW")) {
            cfg.ui.window_w = std::clamp<int>(static_cast<int>(*n), 760, 7680);
        }
        if (auto n = u->int_of("windowH")) {
            cfg.ui.window_h = std::clamp<int>(static_cast<int>(*n), 520, 4320);
        }
        if (auto b = u->bool_of("windowMaximized")) cfg.ui.window_maximized = *b;
        cfg.ui.highlight_words = strings_from_json(u->find("highlightWords"));
        cfg.ui.ignored_nicks = strings_from_json(u->find("ignoredNicks"));
    }
    return cfg;
}

Result<Config> Config::load(const std::filesystem::path& path) {
    const auto p = path.empty() ? default_path() : path;
    std::error_code ec;
    if (!std::filesystem::exists(p, ec)) return defaults();
    auto raw = read_file(p);
    if (!raw) return std::unexpected(raw.error());
    auto doc = json::parse(*raw);
    if (!doc) return std::unexpected(doc.error());
    return from_json(*doc);
}

Result<> Config::save(const std::filesystem::path& path) const {
    const auto p = path.empty() ? default_path() : path;
    return write_file_atomic(p, json::stringify(to_json(), true) + "\n");
}

NetworkConfig* Config::find_network(std::string_view id) {
    for (auto& n : networks) {
        if (n.id == id) return &n;
    }
    return nullptr;
}

const NetworkConfig* Config::find_network(std::string_view id) const {
    for (const auto& n : networks) {
        if (n.id == id) return &n;
    }
    return nullptr;
}

} // namespace nullex::core
