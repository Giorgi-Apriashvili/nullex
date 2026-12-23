#include "irc/manager.hpp"

#include "core/util.hpp"
#include "irc/format.hpp"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstdlib>

namespace nullex::irc {

IrcManager::IrcManager(ManagerOptions options)
    : options_(std::move(options)),
      pool_(options_.worker_threads),
      transport_(pool_, options_.io_threads),
      logs_(pool_, options_.logs_dir),
      secrets_(options_.secrets_path) {}

IrcManager::~IrcManager() { stop(); }

void IrcManager::set_callbacks(WakeUiFn wake_ui, NotifyFn on_notify) {
    std::scoped_lock lock(cb_mutex_);
    wake_ui_ = std::move(wake_ui);
    on_notify_ = std::move(on_notify);
}

void IrcManager::push_ui_event(core::json::Value ev) {
    ui_queue_.push(std::move(ev));
    WakeUiFn wake;
    {
        std::scoped_lock lock(cb_mutex_);
        wake = wake_ui_;
    }
    if (wake) wake();
}

std::shared_ptr<IrcSession> IrcManager::make_session(const core::NetworkConfig& cfg) {
    SessionCallbacks cbs;
    cbs.emit_ui = [this](core::json::Value ev) { push_ui_event(std::move(ev)); };
    cbs.on_notify = [this](NotificationEvent n) {
        NotifyFn fn;
        {
            std::scoped_lock lock(cb_mutex_);
            fn = on_notify_;
        }
        if (fn) fn(std::move(n));
    };
    cbs.get_highlights = [this]() {
        std::scoped_lock lock(mutex_);
        return config_.ui.highlight_words;
    };
    cbs.get_ignores = [this]() {
        std::scoped_lock lock(mutex_);
        return config_.ui.ignored_nicks;
    };
    cbs.update_ignore = [this](std::string nick, bool add) {
        {
            std::scoped_lock lock(mutex_);
            auto& list = config_.ui.ignored_nicks;
            std::erase_if(list, [&](const std::string& s) { return core::iequals_ascii(s, nick); });
            if (add) list.push_back(std::move(nick));
            (void)config_.save(options_.config_path);
        }
        push_ui_event(core::json::Value::object()
                          .set("type", core::json::Value::string("configUpdated"))
                          .set("config", config_copy().to_json()));
    };
    cbs.get_fallback_codepage = [this]() {
        std::scoped_lock lock(mutex_);
        return core::codepage_from_name(config_.ui.fallback_encoding);
    };
    cbs.request_preload = [this](std::string net_id, std::string target) {
        int preload_lines = 100;
        {
            std::scoped_lock lock(mutex_);
            preload_lines = config_.ui.backlog_preload_lines;
        }
        if (preload_lines == 0) {
            pool_.post(
                [this, net = std::move(net_id), tgt = std::move(target)]() {
                    if (auto s = find_session(net)) {
                        const auto info = logs_.archive_info_sync(net, tgt, s->network_name());
                        s->set_history_meta(tgt, info.has_logs, info.oldest_date);
                    }
                },
                core::TaskPriority::low);
        } else if (preload_lines < 0) {
            load_buffer_history(std::move(net_id), std::move(target), true, false);
        } else {
            preload_buffer_history(std::move(net_id), std::move(target),
                                   static_cast<std::size_t>(preload_lines), false);
        }
    };
    return std::make_shared<IrcSession>(cfg, transport_, logs_, secrets_, std::move(cbs));
}

std::filesystem::path IrcManager::resolve_logs_dir_locked() const {
    if (!config_.ui.log_directory.empty()) {
        return std::filesystem::path(core::to_wide(config_.ui.log_directory));
    }
    if (!options_.logs_dir.empty()) return options_.logs_dir;
    return core::app_data_dir() / L"logs";
}

void IrcManager::refresh_all_history_meta() {
    std::vector<std::shared_ptr<IrcSession>> snapshot;
    {
        std::scoped_lock lock(mutex_);
        snapshot.reserve(sessions_.size());
        for (const auto& [_, s] : sessions_) snapshot.push_back(s);
    }
    pool_.post(
        [this, snapshot = std::move(snapshot)]() {
            for (const auto& s : snapshot) {
                const std::string net = s->id();
                const std::string alt = s->network_name();
                for (const auto& tgt : s->open_non_status_buffers()) {
                    const auto info = logs_.archive_info_sync(net, tgt, alt);
                    s->set_history_meta(tgt, info.has_logs, info.oldest_date);
                }
            }
        },
        core::TaskPriority::low);
}

core::Result<> IrcManager::start() {
    std::vector<std::shared_ptr<IrcSession>> to_connect;
    std::filesystem::path eff_logs_dir;
    {
        std::scoped_lock lock(mutex_);
        if (started_) return {};

        (void)secrets_.load();
        auto loaded = core::Config::load(options_.config_path);
        if (loaded) {
            config_ = std::move(*loaded);
        } else {
            config_ = core::Config::defaults();
        }
        logs_.set_enabled(config_.ui.logging_enabled);
        eff_logs_dir = resolve_logs_dir_locked();

        sessions_.clear();
        network_order_.clear();
        for (const auto& net : config_.networks) {
            auto s = make_session(net);
            if (net.auto_connect) to_connect.push_back(s);
            network_order_.push_back(net.id);
            sessions_.emplace(net.id, std::move(s));
        }
        started_ = true;
    }

    if (eff_logs_dir != logs_.root_dir()) logs_.set_root_dir(std::move(eff_logs_dir));

    watchdog_ = std::jthread([this](std::stop_token st) { watchdog_loop(st); });

    // Launch all auto-connect networks in parallel!
    for (auto& s : to_connect) s->connect();
    return {};
}

void IrcManager::stop() {
    watchdog_.request_stop();
    watchdog_cv_.notify_all();
    watchdog_ = std::jthread{};

    std::vector<std::shared_ptr<IrcSession>> all;
    {
        std::scoped_lock lock(mutex_);
        if (!started_) return;
        started_ = false;
        for (const auto& [_, s] : sessions_) all.push_back(s);
        sessions_.clear();
        network_order_.clear();
    }
    for (auto& s : all) s->disconnect();
    transport_.stop();
    logs_.flush();
    pool_.stop();
}

void IrcManager::watchdog_loop(std::stop_token st) {
    while (!st.stop_requested()) {
        {
            std::unique_lock lock(watchdog_mu_);
            watchdog_cv_.wait_for(lock, st, std::chrono::seconds(1), [] { return false; });
        }
        if (st.stop_requested()) return;
        std::vector<std::shared_ptr<IrcSession>> snapshot;
        {
            std::scoped_lock lock(mutex_);
            snapshot.reserve(sessions_.size());
            for (const auto& [_, s] : sessions_) snapshot.push_back(s);
        }
        for (auto& s : snapshot) s->tick_1s();
    }
}

std::shared_ptr<IrcSession> IrcManager::find_session(std::string_view net_id) const {
    std::scoped_lock lock(mutex_);
    const auto it = sessions_.find(net_id);
    return it == sessions_.end() ? nullptr : it->second;
}

void IrcManager::connect_network(std::string_view net_id) {
    if (auto s = find_session(net_id)) s->connect();
}

void IrcManager::disconnect_network(std::string_view net_id) {
    if (auto s = find_session(net_id)) s->disconnect();
}

core::Result<> IrcManager::upsert_network(core::NetworkConfig net,
                                          std::optional<std::string> sasl_password,
                                          std::optional<std::string> server_password) {
    if (net.host.empty()) return core::fail("Server host is required");
    if (net.name.empty()) net.name = net.host;
    if (net.id.empty()) {
        std::string base = core::to_lower_ascii(net.name);
        std::string slug;
        for (char c : base) {
            if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) slug.push_back(c);
            else if (!slug.empty() && slug.back() != '-') slug.push_back('-');
        }
        if (slug.empty()) slug = "net";
        net.id = std::move(slug);
    }

    if (sasl_password.has_value()) {
        secrets_.set(net.id + ":sasl", *sasl_password);
        if (auto r = secrets_.save(); !r) return r;
    }
    if (server_password.has_value()) {
        secrets_.set(net.id + ":server", *server_password);
        if (auto r = secrets_.save(); !r) return r;
    }

    std::shared_ptr<IrcSession> existing;
    core::Result<> saved;
    {
        std::scoped_lock lock(mutex_);
        if (auto* cfg_net = config_.find_network(net.id)) {
            *cfg_net = net;
            if (auto it = sessions_.find(net.id); it != sessions_.end()) existing = it->second;
        } else {
            config_.networks.push_back(net);
            auto s = make_session(net);
            network_order_.push_back(net.id);
            sessions_.emplace(net.id, std::move(s));
        }
        saved = config_.save(options_.config_path);
    }
    if (!saved) return saved;
    if (existing) existing->update_config(net);

    push_ui_event(full_state_json());
    return {};
}

core::Result<> IrcManager::remove_network(std::string_view net_id) {
    std::shared_ptr<IrcSession> removed;
    core::Result<> saved;
    {
        std::scoped_lock lock(mutex_);
        if (auto it = sessions_.find(net_id); it != sessions_.end()) {
            removed = std::move(it->second);
            sessions_.erase(it);
        }
        std::erase(network_order_, net_id);
        std::erase_if(config_.networks, [&](const auto& n) { return n.id == net_id; });
        saved = config_.save(options_.config_path);
    }
    if (removed) removed->disconnect();
    secrets_.remove(std::string(net_id) + ":sasl");
    secrets_.remove(std::string(net_id) + ":server");
    (void)secrets_.save();
    if (!saved) return saved;
    push_ui_event(full_state_json());
    return {};
}

void IrcManager::send_input(std::string_view net_id, std::string_view target,
                            std::string_view text) {
    if (auto s = find_session(net_id)) s->send_input(target, text);
}

void IrcManager::mark_read(std::string_view net_id, std::string_view target) {
    if (auto s = find_session(net_id)) s->mark_read(target);
}

void IrcManager::open_query(std::string_view net_id, std::string_view nick) {
    if (auto s = find_session(net_id)) s->open_query(nick);
}

void IrcManager::close_buffer(std::string_view net_id, std::string_view target) {
    if (auto s = find_session(net_id)) s->close_buffer(target);
}

void IrcManager::clear_buffer(std::string_view net_id, std::string_view target) {
    if (auto s = find_session(net_id)) {
        s->clear_buffer(target);
        if (target != "*status") {
            pool_.post(
                [this, s, net = std::string(net_id), tgt = std::string(target)]() {
                    const auto info = logs_.archive_info_sync(net, tgt, s->network_name());
                    s->set_history_meta(tgt, info.has_logs, info.oldest_date);
                },
                core::TaskPriority::low);
        }
    }
}

core::Result<> IrcManager::update_ui_config(core::UiConfig ui) {
    core::Result<> saved;
    std::filesystem::path new_logs_dir;
    {
        std::scoped_lock lock(mutex_);
        config_.ui = std::move(ui);
        logs_.set_enabled(config_.ui.logging_enabled);
        new_logs_dir = resolve_logs_dir_locked();
        saved = config_.save(options_.config_path);
    }
    if (!saved) return saved;
    if (new_logs_dir != logs_.root_dir()) {
        logs_.set_root_dir(std::move(new_logs_dir));
        refresh_all_history_meta();
    }
    push_ui_event(core::json::Value::object()
                      .set("type", core::json::Value::string("configUpdated"))
                      .set("config", config_copy().to_json())
                      .set("activeLogsDir",
                           core::json::Value::string(core::to_utf8(logs_.root_dir().wstring()))));
    return {};
}

core::Config IrcManager::config_copy() const {
    std::scoped_lock lock(mutex_);
    return config_;
}

bool IrcManager::has_secret(std::string_view key) const { return secrets_.has(key); }

core::json::Value IrcManager::full_state_json() const {
    using core::json::Value;
    std::vector<std::shared_ptr<IrcSession>> ordered;
    core::Config cfg;
    {
        std::scoped_lock lock(mutex_);
        cfg = config_;
        ordered.reserve(network_order_.size());
        for (const auto& id : network_order_) {
            if (auto it = sessions_.find(id); it != sessions_.end()) ordered.push_back(it->second);
        }
    }

    Value nets = Value::array();
    for (const auto& s : ordered) nets.push(s->snapshot_json());

    Value presets = Value::array();
    for (const auto& p : core::Config::built_in_presets()) {
        presets.push(Value::object()
                         .set("id", Value::string(p.id))
                         .set("name", Value::string(p.name))
                         .set("host", Value::string(p.host))
                         .set("port", Value::integer(p.port))
                         .set("tls", Value::boolean(p.tls)));
    }

    Value secret_flags = Value::object();
    for (const auto& n : cfg.networks) {
        secret_flags.set(n.id + ":sasl", Value::boolean(secrets_.has(n.id + ":sasl")));
        secret_flags.set(n.id + ":server", Value::boolean(secrets_.has(n.id + ":server")));
    }

    return Value::object()
        .set("type", Value::string("state"))
        .set("version", Value::string(NULLEX_VERSION))
        .set("networks", std::move(nets))
        .set("config", cfg.to_json())
        .set("presets", std::move(presets))
        .set("hasSecrets", std::move(secret_flags));
}

core::json::Value IrcManager::buffer_messages_json(std::string_view net_id,
                                                   std::string_view target) const {
    if (auto s = find_session(net_id)) return s->buffer_messages_json(target);
    return core::json::Value::object()
        .set("type", core::json::Value::string("messages"))
        .set("net", core::json::Value::string(std::string(net_id)))
        .set("target", core::json::Value::string(std::string(target)))
        .set("entries", core::json::Value::array());
}

core::json::Value IrcManager::buffer_members_json(std::string_view net_id,
                                                  std::string_view target) const {
    if (auto s = find_session(net_id)) return s->buffer_members_json(target);
    return core::json::Value::object()
        .set("type", core::json::Value::string("members"))
        .set("net", core::json::Value::string(std::string(net_id)))
        .set("target", core::json::Value::string(std::string(target)))
        .set("members", core::json::Value::array());
}

namespace {

std::string normalize_search_plain(std::string_view raw) {
    std::string plain = strip_formatting(raw);
    for (char& c : plain) {
        if (c == '\r' || c == '\n' || c == '\0') c = ' ';
    }
    return plain;
}

} // namespace

std::vector<ChatEntry> IrcManager::search_logs_sync(SearchQuery query) const {
    const std::string needle = core::to_lower_ascii(core::trim(query.text));
    if (needle.empty() || query.max_results == 0) return {};

    std::vector<core::NetworkConfig> nets_snap;
    std::map<std::string, std::shared_ptr<IrcSession>, std::less<>> sess_snap;
    bool include_join_part = true;
    {
        std::scoped_lock lock(mutex_);
        nets_snap = config_.networks;
        sess_snap = sessions_;
        include_join_part = config_.ui.show_join_part;
    }

    auto resolve_net_id = [&](std::string_view raw) -> std::string {
        if (raw.empty()) return {};
        if (sess_snap.contains(raw)) return std::string(raw);
        const std::string safe_raw = LogStore::safe_filename(raw);
        for (const auto& n : nets_snap) {
            if (core::iequals_ascii(n.id, raw) || LogStore::safe_filename(n.id) == safe_raw ||
                LogStore::safe_filename(n.name) == safe_raw) {
                return n.id;
            }
        }
        return std::string(raw);
    };

    // 1. Collect live in-memory hits (preserving exact entry.id and millisecond timestamps).
    std::vector<ChatEntry> mem_hits;
    if (!query.network_id.empty()) {
        const std::string resolved = resolve_net_id(query.network_id);
        if (const auto it = sess_snap.find(resolved); it != sess_snap.end()) {
            mem_hits = it->second->search_entries(needle, query.target, query.max_results,
                                                  include_join_part);
        }
    } else {
        for (const auto& [_, s] : sess_snap) {
            auto part = s->search_entries(needle, query.target, query.max_results, include_join_part);
            for (auto& e : part) mem_hits.push_back(std::move(e));
        }
    }

    // 2. Collect disk hits in parallel via LogStore::search_sync (deadlock-free).
    auto disk_hits = logs_.search_sync(query);

    std::vector<ChatEntry> merged;
    merged.reserve(mem_hits.size() + disk_hits.size());
    std::vector<std::string> mem_plains;
    mem_plains.reserve(mem_hits.size());
    for (auto& e : mem_hits) {
        mem_plains.push_back(normalize_search_plain(e.text));
        merged.push_back(std::move(e));
    }

    for (auto& d : disk_hits) {
        d.network_id = resolve_net_id(d.network_id);
        if (const auto it = sess_snap.find(d.network_id); it != sess_snap.end()) {
            d.target = it->second->canonical_buffer_name(d.target);
        }
        const std::string d_plain = normalize_search_plain(d.text);
        bool dup = false;
        for (std::size_t i = 0; i < mem_plains.size(); ++i) {
            const auto& m = merged[i];
            if (std::abs(m.timestamp_ms - d.timestamp_ms) <= 2'000 &&
                core::iequals_ascii(m.network_id, d.network_id) &&
                core::iequals_ascii(m.target, d.target) &&
                core::iequals_ascii(m.sender, d.sender) && mem_plains[i] == d_plain) {
                dup = true;
                break;
            }
        }
        if (!dup) merged.push_back(std::move(d));
    }

    std::ranges::stable_sort(merged, [](const ChatEntry& a, const ChatEntry& b) {
        return a.timestamp_ms > b.timestamp_ms;
    });
    if (merged.size() > query.max_results) merged.resize(query.max_results);
    return merged;
}

std::future<std::vector<ChatEntry>> IrcManager::search_logs(SearchQuery query) const {
    return pool_.submit(core::TaskPriority::low,
                        [this, q = std::move(query)]() mutable { return search_logs_sync(std::move(q)); });
}

std::future<std::vector<ChatEntry>> IrcManager::load_recent_logs(std::string net_id,
                                                                 std::string target,
                                                                 std::size_t limit) const {
    return logs_.load_recent(std::move(net_id), std::move(target), limit);
}

void IrcManager::preload_buffer_history(std::string net_id, std::string target, std::size_t limit,
                                        bool notify_toast) {
    if (net_id.empty() || target.empty() || limit == 0) return;
    pool_.post(
        [this, net = std::move(net_id), tgt = std::move(target), limit, notify_toast]() {
            auto s = find_session(net);
            const std::string alt = s ? s->network_name() : std::string{};
            auto page = logs_.load_history_sync(net, tgt, limit, std::nullopt,
                                                IrcSession::max_full_backlog_entries, alt);
            std::size_t added = 0;
            if (s) {
                added = s->merge_history(tgt, std::move(page.entries), page.has_more,
                                         page.oldest_date,
                                         limit > IrcSession::max_entries_per_buffer);
            }
            if (notify_toast) {
                const std::string text = added > 0
                                             ? std::format("Loaded {} archived messages", added)
                                             : "No older archived logs found for this buffer";
                push_ui_event(core::json::Value::object()
                                  .set("type", core::json::Value::string("toast"))
                                  .set("text", core::json::Value::string(text)));
            }
        },
        core::TaskPriority::normal);
}

void IrcManager::load_buffer_history(std::string net_id, std::string target, bool load_all,
                                     bool notify_toast, std::size_t page_size) {
    if (net_id.empty() || target.empty()) return;
    pool_.post(
        [this, net = std::move(net_id), tgt = std::move(target), load_all, notify_toast,
         page_size]() {
            auto s = find_session(net);
            if (!s) return;
            const std::string alt = s->network_name();
            const auto oldest_ts = load_all ? std::nullopt : s->oldest_entry_timestamp(tgt);
            const std::size_t req_limit = load_all ? 0 : std::max<std::size_t>(1, page_size);
            auto page = logs_.load_history_sync(net, tgt, req_limit, oldest_ts,
                                                IrcSession::max_full_backlog_entries, alt);
            const std::size_t added = s->merge_history(tgt, std::move(page.entries), page.has_more,
                                                       page.oldest_date, true);

            bool asked_server = false;
            if (notify_toast && (!load_all || added == 0)) {
                asked_server = s->request_chathistory_before(tgt, 100);
            }

            if (notify_toast) {
                std::string text;
                if (added > 0) {
                    if (load_all && page.truncated) {
                        text = std::format("Loaded {} archived messages ({} cap reached)", added,
                                           IrcSession::max_full_backlog_entries);
                    } else if (load_all && !page.oldest_date.empty()) {
                        text = std::format("Loaded {} archived messages (since {})", added,
                                           page.oldest_date);
                    } else {
                        text = std::format("Loaded {} older messages", added);
                    }
                } else if (asked_server) {
                    text = "Requested older history from server...";
                } else if (load_all && !page.oldest_date.empty()) {
                    text = std::format("Entire archive already loaded (since {})", page.oldest_date);
                } else {
                    text = "No older archived logs found for this buffer";
                }
                push_ui_event(core::json::Value::object()
                                  .set("type", core::json::Value::string("toast"))
                                  .set("text", core::json::Value::string(text)));
            }
        },
        core::TaskPriority::normal);
}

void IrcManager::jump_to_message(std::string net_id, std::string target, std::int64_t ts_ms) {
    if (net_id.empty() || target.empty()) return;
    pool_.post(
        [this, net = std::move(net_id), tgt = std::move(target), ts_ms]() {
            std::shared_ptr<IrcSession> s = find_session(net);
            if (!s) {
                std::scoped_lock lock(mutex_);
                const std::string safe_net = LogStore::safe_filename(net);
                for (const auto& n : config_.networks) {
                    if (core::iequals_ascii(n.id, net) || LogStore::safe_filename(n.id) == safe_net ||
                        LogStore::safe_filename(n.name) == safe_net) {
                        if (auto it = sessions_.find(n.id); it != sessions_.end()) s = it->second;
                        break;
                    }
                }
            }
            if (!s) return;

            const std::string canon = s->prepare_jump_buffer(tgt);
            if (s->has_entry_near(canon, ts_ms)) {
                push_ui_event(s->buffer_messages_json(canon));
            } else {
                const auto oldest_ts = s->oldest_entry_timestamp(canon);
                const std::optional<std::int64_t> before_arg =
                    (oldest_ts && *oldest_ts > ts_ms + 2'000) ? oldest_ts : std::nullopt;
                auto page = logs_.load_history_until_sync(
                    s->id(), canon, ts_ms, 50, before_arg, IrcSession::max_full_backlog_entries,
                    s->network_name());
                const std::size_t added = s->merge_history(
                    canon, std::move(page.entries), page.has_more, page.oldest_date, true);
                if (added == 0) {
                    push_ui_event(s->buffer_messages_json(canon));
                }
            }

            push_ui_event(core::json::Value::object()
                              .set("type", core::json::Value::string("jumpResult"))
                              .set("net", core::json::Value::string(s->id()))
                              .set("target", core::json::Value::string(canon))
                              .set("ts", core::json::Value::integer(ts_ms)));
        },
        core::TaskPriority::normal);
}

std::vector<core::json::Value> IrcManager::drain_ui_events(std::size_t max_items) {
    return ui_queue_.drain(max_items);
}

void IrcManager::open_irc_uri(std::string_view uri) {
    // Supports irc://host[:port]/[#]channel and ircs://host[:port]/[#]channel
    bool tls = false;
    if (uri.starts_with("ircs://")) {
        tls = true;
        uri.remove_prefix(7);
    } else if (uri.starts_with("irc://")) {
        uri.remove_prefix(6);
    } else {
        return;
    }

    const std::size_t slash = uri.find('/');
    const std::string_view authority = slash == std::string_view::npos ? uri : uri.substr(0, slash);
    std::string_view path = slash == std::string_view::npos ? std::string_view{} : uri.substr(slash + 1);
    if (const std::size_t q = path.find('?'); q != std::string_view::npos) path = path.substr(0, q);
    if (authority.empty()) return;

    std::string host(authority);
    std::uint16_t port = tls ? 6697 : 6667;
    if (const std::size_t colon = authority.rfind(':'); colon != std::string_view::npos) {
        int p = 0;
        const auto pstr = authority.substr(colon + 1);
        if (std::from_chars(pstr.data(), pstr.data() + pstr.size(), p).ec == std::errc{} &&
            p >= 1 && p <= 65535) {
            host = std::string(authority.substr(0, colon));
            port = static_cast<std::uint16_t>(p);
        }
    }

    std::string chan(path);
    if (!chan.empty() && chan.front() != '#' && chan.front() != '&') chan.insert(chan.begin(), '#');

    // Reuse an existing network with the same host if configured.
    std::string matched_id;
    {
        std::scoped_lock lock(mutex_);
        for (const auto& n : config_.networks) {
            if (core::iequals_ascii(n.host, host)) {
                matched_id = n.id;
                break;
            }
        }
    }
    if (!matched_id.empty()) {
        if (auto s = find_session(matched_id)) {
            if (s->state() == ConnState::disconnected) s->connect();
            if (!chan.empty()) s->send_input("*status", "/join " + chan);
        }
        return;
    }

    core::NetworkConfig net;
    net.name = host;
    net.host = host;
    net.port = port;
    net.tls = tls;
    if (!chan.empty()) net.auto_join.push_back(chan);
    if (upsert_network(net, std::nullopt, std::nullopt)) {
        const auto cfg = config_copy();
        for (const auto& n : cfg.networks) {
            if (core::iequals_ascii(n.host, host)) {
                connect_network(n.id);
                break;
            }
        }
    }
}

} // namespace nullex::irc
