#include "irc/session.hpp"

#include "core/util.hpp"
#include "irc/format.hpp"

#include <algorithm>
#include <charconv>
#include <format>

namespace nullex::irc {

namespace {

constexpr std::string_view wanted_caps[] = {
    "server-time",      "znc.in/server-time-iso", "znc.in/self-message", "message-tags",
    "echo-message",     "multi-prefix",           "away-notify",         "account-notify",
    "extended-join",    "chghost",                "setname",             "batch",
    "draft/chathistory", "msgid",                 "userhost-in-names",   "cap-notify",
    "invite-notify",    "standard-replies",       "utf8only",
};

std::int64_t message_timestamp(const Message& msg) {
    if (auto t = msg.tag("time")) {
        if (auto parsed = core::parse_iso8601_utc(*t)) return *parsed;
    }
    return core::now_epoch_ms();
}

} // namespace

std::string_view conn_state_name(ConnState s) {
    switch (s) {
    case ConnState::disconnected: return "disconnected";
    case ConnState::connecting: return "connecting";
    case ConnState::registering: return "registering";
    case ConnState::connected: return "connected";
    case ConnState::reconnecting: return "reconnecting";
    }
    return "disconnected";
}

IrcSession::IrcSession(core::NetworkConfig config, net::IocpTransport& transport, LogStore& logs,
                       const core::SecretStore& secrets, SessionCallbacks callbacks)
    : transport_(transport),
      logs_(logs),
      secrets_(secrets),
      callbacks_(std::move(callbacks)),
      config_(std::move(config)),
      active_nick_(config_.nick) {
    ensure_buffer_locked("*status", false);
}

IrcSession::~IrcSession() { disconnect(); }

std::string IrcSession::id() const {
    std::scoped_lock lock(mutex_);
    return config_.id;
}

std::string IrcSession::network_name() const {
    std::scoped_lock lock(mutex_);
    return config_.name;
}

ConnState IrcSession::state() const {
    std::scoped_lock lock(mutex_);
    return state_;
}

std::string IrcSession::current_nick() const {
    std::scoped_lock lock(mutex_);
    return active_nick_;
}

int IrcSession::latency_ms() const {
    std::scoped_lock lock(mutex_);
    return latency_ms_;
}

std::string IrcSession::buffer_key_locked(std::string_view name) const {
    if (name == "*status") return "*status";
    return isupport_.casefold(name);
}

BufferState& IrcSession::ensure_buffer_locked(std::string_view name, bool is_channel) {
    const std::string key = buffer_key_locked(name);
    auto it = buffers_.find(key);
    if (it != buffers_.end()) {
        if (is_channel) it->second.is_channel = true;
        return it->second;
    }
    BufferState b;
    b.name = std::string(name);
    b.is_channel = is_channel;
    if (name != "*status") {
        b.history_preloaded = true;
        pending_preloads_.push_back(b.name);
    }
    auto [inserted, _] = buffers_.emplace(key, std::move(b));
    buffer_order_.push_back(key);
    return inserted->second;
}

BufferState* IrcSession::find_buffer_locked(std::string_view name) {
    const auto it = buffers_.find(buffer_key_locked(name));
    return it == buffers_.end() ? nullptr : &it->second;
}

void IrcSession::sort_member_prefixes_locked(MemberInfo& m) const {
    std::ranges::sort(m.prefixes, [this](char a, char b) {
        return isupport_.prefix_rank(a) < isupport_.prefix_rank(b);
    });
    m.prefixes.erase(std::unique(m.prefixes.begin(), m.prefixes.end()), m.prefixes.end());
}

void IrcSession::send_raw_locked(std::string_view wire_line) {
    if (conn_ && conn_->is_open()) {
        conn_->send(wire_line);
    } else if (!conn_ && (state_ == ConnState::connecting || state_ == ConnState::registering)) {
        pre_conn_wire_.emplace_back(wire_line);
    }
}

bool IrcSession::is_backlog_message_locked(const Message& msg, std::string_view buf_key,
                                           std::int64_t ts_ms) const {
    if (auto b = msg.tag("batch")) {
        if (const auto it = active_batches_.find(std::string(*b));
            it != active_batches_.end() && it->second.is_backlog) {
            return true;
        }
    }
    if (!buf_key.empty() && znc_playback_buffers_.contains(std::string(buf_key))) {
        return true;
    }
    if (msg.tag("time").has_value() && connected_at_ms_ > 0 &&
        (core::now_epoch_ms() - connected_at_ms_) < 15'000 &&
        ts_ms < connected_at_ms_ - 60'000) {
        return true;
    }
    return false;
}

bool IrcSession::is_duplicate_entry_locked(const BufferState& buf, EntryKind kind,
                                           std::string_view sender, std::string_view text,
                                           std::int64_t ts_ms, std::string_view msgid) const {
    if (buf.entries.empty()) return false;
    const std::string plain = strip_formatting(text);

    // Binary search by timestamp window [ts_ms - 2000, ts_ms + 2000] for O(log N) dedupe
    // anywhere in large backlogs (front, middle, or tail).
    auto it = std::lower_bound(
        buf.entries.begin(), buf.entries.end(), ts_ms - 2'000,
        [](const ChatEntry& cur, std::int64_t target) { return cur.timestamp_ms < target; });
    for (; it != buf.entries.end() && it->timestamp_ms <= ts_ms + 2'000; ++it) {
        if (!msgid.empty() && !it->msgid.empty() && it->msgid == msgid) return true;
        if (it->kind == kind && isupport_.equals_ci(it->sender, sender) &&
            strip_formatting(it->text) == plain) {
            return true;
        }
    }

    if (!msgid.empty()) {
        const std::size_t scan = std::min<std::size_t>(buf.entries.size(), 128);
        for (std::size_t i = 0; i < scan; ++i) {
            const auto& ex = buf.entries[buf.entries.size() - 1 - i];
            if (!ex.msgid.empty() && ex.msgid == msgid) return true;
        }
    }
    return false;
}

void IrcSession::append_entry_locked(BufferState& buf, EntryKind kind, std::string sender,
                                     std::string text, std::int64_t ts_ms, bool highlight,
                                     bool self, std::string msgid,
                                     std::vector<core::json::Value>& ui_events, bool backlog,
                                     std::string_view batch_ref) {
    const std::int64_t eff_ts = ts_ms > 0 ? ts_ms : core::now_epoch_ms();
    if (backlog && is_duplicate_entry_locked(buf, kind, sender, text, eff_ts, msgid)) {
        return;
    }

    ChatEntry e;
    e.id = next_entry_id_++;
    e.timestamp_ms = eff_ts;
    e.network_id = config_.id;
    e.target = buf.name;
    e.kind = kind;
    e.sender = std::move(sender);
    e.text = std::move(text);
    e.msgid = std::move(msgid);
    e.highlight = highlight;
    e.self = self;
    e.backlog = backlog;

    if (buf.is_channel && !e.sender.empty()) {
        if (const auto mit = buf.members.find(isupport_.casefold(e.sender));
            mit != buf.members.end() && !mit->second.prefixes.empty()) {
            e.sender_prefix.assign(1, mit->second.prefixes.front());
        }
    }

    if (!self && !backlog &&
        (kind == EntryKind::message || kind == EntryKind::action || kind == EntryKind::notice)) {
        buf.unread++;
        if (highlight) buf.mentions++;
    }

    const bool out_of_order =
        backlog && !buf.entries.empty() && e.timestamp_ms < buf.entries.back().timestamp_ms;
    if (out_of_order) {
        if (buf.entries.size() >= buf.entry_limit && buf.entry_limit < max_full_backlog_entries) {
            buf.entry_limit = std::min(max_full_backlog_entries, buf.entries.size() + 256);
        }
        auto pos = std::upper_bound(
            buf.entries.begin(), buf.entries.end(), e.timestamp_ms,
            [](std::int64_t t, const ChatEntry& cur) { return t < cur.timestamp_ms; });
        buf.entries.insert(pos, e);
        if (buf.entries.size() > buf.entry_limit) buf.entries.pop_front();
    } else {
        if (buf.entries.size() >= buf.entry_limit) buf.entries.pop_front();
        buf.entries.push_back(e);
    }

    if (kind == EntryKind::message || kind == EntryKind::action || kind == EntryKind::notice ||
        kind == EntryKind::topic) {
        logs_.append(e);
    }

    if (out_of_order) {
        if (!batch_ref.empty()) {
            if (auto bit = active_batches_.find(std::string(batch_ref));
                bit != active_batches_.end()) {
                bit->second.dirty = true;
                bit->second.dirty_target = buf.name;
                return;
            }
        }
        ui_events.push_back(buffer_messages_event_locked(buf));
    } else {
        ui_events.push_back(core::json::Value::object()
                                .set("type", core::json::Value::string("entry"))
                                .set("entry", e.to_json())
                                .set("unread", core::json::Value::integer(buf.unread))
                                .set("mentions", core::json::Value::integer(buf.mentions)));
    }
}

void IrcSession::connect() {
    std::vector<core::json::Value> events;
    net::ConnectOptions opts;
    std::shared_ptr<net::IocpConnection> old_conn;
    std::uint64_t gen = 0;
    {
        std::scoped_lock lock(mutex_);
        // Advance generation first so any synchronous/async callbacks from the
        // superseded connection are ignored and never clobber the new attempt.
        gen = ++conn_gen_;
        if (conn_ && conn_->is_open() && state_ == ConnState::connected) {
            conn_->send(format_wire_line("QUIT", {config_.quit_message}, true));
        }
        old_conn = std::move(conn_);
        pre_conn_wire_.clear();
        framer_.clear();
        avail_caps_.clear();
        enabled_caps_.clear();
        names_in_progress_.clear();
        active_batches_.clear();
        znc_playback_buffers_.clear();
        connected_at_ms_ = 0;
        tls_info_.reset();
        cap_negotiating_ = false;
        sasl_in_progress_ = false;
        sasl_pending_b64_.clear();
        sasl_offset_ = 0;
        manual_disconnect_ = false;
        nick_alt_tried_ = false;
        next_reconnect_ms_ = 0;
        latency_ms_ = -1;
        last_error_.clear();
        for (auto& [key, buf] : buffers_) {
            if (buf.is_channel) buf.joined = false;
            if (key != "*status" && !buf.entries.empty()) {
                bool changed = false;
                for (auto& e : buf.entries) {
                    if (!e.backlog) {
                        e.backlog = true;
                        changed = true;
                    }
                }
                if (changed) events.push_back(buffer_messages_event_locked(buf));
            }
        }
        active_nick_ = config_.nick.empty() ? "nullex_user" : config_.nick;
        state_ = ConnState::connecting;

        opts.host = config_.host;
        opts.port = config_.port;
        opts.use_tls = config_.tls;
        opts.tls.server_name = config_.host;
        opts.tls.verify_peer = config_.tls_verify;
        opts.tls.pin_sha256 = config_.tls_pin_sha256;
        opts.tls.client_cert_thumbprint = config_.client_cert_thumbprint;

        auto& status = ensure_buffer_locked("*status", false);
        append_entry_locked(status, EntryKind::system, {},
                            std::format("Connecting to {}:{} ({})...", config_.host, config_.port,
                                        config_.tls ? "TLS" : "plaintext"),
                            core::now_epoch_ms(), false, false, {}, events);
        events.push_back(status_event_locked());
        events.push_back(buffers_event_locked());
    }
    // Close the superseded connection strictly outside mutex_ to avoid re-entrant locking.
    if (old_conn) old_conn->close();
    flush_events(std::move(events), std::nullopt);

    std::weak_ptr<IrcSession> weak = shared_from_this();
    net::ConnectionCallbacks cbs;
    cbs.on_connected = [weak, gen](std::optional<net::TlsInfo> tls) {
        if (auto s = weak.lock()) s->on_transport_connected(gen, std::move(tls));
    };
    cbs.on_data = [weak, gen](std::span<const std::uint8_t> data) {
        if (auto s = weak.lock()) s->on_transport_data(gen, data);
    };
    cbs.on_closed = [weak, gen](std::string reason) {
        if (auto s = weak.lock()) s->on_transport_closed(gen, std::move(reason));
    };

    auto c = transport_.connect(std::move(opts), std::move(cbs));
    std::shared_ptr<net::IocpConnection> discard;
    {
        std::scoped_lock lock(mutex_);
        if (manual_disconnect_ || conn_gen_ != gen) {
            discard = std::move(c);
        } else {
            conn_ = std::move(c);
            for (const auto& line : pre_conn_wire_) {
                if (conn_->is_open()) conn_->send(line);
            }
            pre_conn_wire_.clear();
        }
    }
    if (discard) discard->close();
}

void IrcSession::disconnect(std::string_view reason) {
    std::vector<core::json::Value> events;
    std::shared_ptr<net::IocpConnection> to_close;
    {
        std::scoped_lock lock(mutex_);
        ++conn_gen_;
        manual_disconnect_ = true;
        next_reconnect_ms_ = 0;
        pre_conn_wire_.clear();
        active_batches_.clear();
        znc_playback_buffers_.clear();
        connected_at_ms_ = 0;
        if (conn_ && conn_->is_open()) {
            const std::string_view msg = reason.empty() ? std::string_view(config_.quit_message) : reason;
            send_raw_locked(format_wire_line("QUIT", {msg}, true));
        }
        to_close = std::move(conn_);
        state_ = ConnState::disconnected;
        tls_info_.reset();
        latency_ms_ = -1;
        for (auto& [_, buf] : buffers_) {
            if (buf.is_channel) buf.joined = false;
        }
        events.push_back(status_event_locked());
        events.push_back(buffers_event_locked());
    }
    if (to_close) to_close->close();
    flush_events(std::move(events), std::nullopt);
}

void IrcSession::update_config(core::NetworkConfig config) {
    std::vector<core::json::Value> events;
    {
        std::scoped_lock lock(mutex_);
        config_ = std::move(config);
        events.push_back(status_event_locked());
    }
    flush_events(std::move(events), std::nullopt);
}

void IrcSession::begin_registration_locked() {
    cap_negotiating_ = true;
    send_raw_locked("CAP LS 302\r\n");

    if (auto server_pass = secrets_.get(config_.id + ":server"); server_pass && !server_pass->empty()) {
        send_raw_locked(format_wire_line("PASS", {*server_pass}, true));
    }
    send_raw_locked(format_wire_line("NICK", {active_nick_}));
    const std::string_view user = config_.username.empty() ? std::string_view("nullex") : config_.username;
    const std::string_view real = config_.realname.empty() ? std::string_view("Nullex IRC") : config_.realname;
    send_raw_locked(format_wire_line("USER", {user, "0", "*", real}, true));
}

void IrcSession::on_transport_connected(std::uint64_t gen, std::optional<net::TlsInfo> tls) {
    std::vector<core::json::Value> events;
    {
        std::scoped_lock lock(mutex_);
        if (manual_disconnect_ || gen != conn_gen_) return;
        tls_info_ = std::move(tls);
        state_ = ConnState::registering;
        last_rx_ms_ = core::now_epoch_ms();
        last_ping_sent_ms_ = 0;

        auto& status = ensure_buffer_locked("*status", false);
        if (tls_info_) {
            append_entry_locked(status, EntryKind::system, {},
                                std::format("Encrypted via {} ({}) — negotiating IRCv3...",
                                            tls_info_->protocol, tls_info_->cipher_info),
                                core::now_epoch_ms(), false, false, {}, events);
        } else {
            append_entry_locked(status, EntryKind::system, {},
                                "Connected (plaintext) — negotiating IRCv3...", core::now_epoch_ms(),
                                false, false, {}, events);
        }
        begin_registration_locked();
        events.push_back(status_event_locked());
    }
    flush_events(std::move(events), std::nullopt);
}

void IrcSession::on_transport_data(std::uint64_t gen, std::span<const std::uint8_t> data) {
    std::vector<core::json::Value> events;
    std::vector<NotificationEvent> notifs;
    std::vector<std::string> preloads;
    const std::uint32_t fallback_cp =
        callbacks_.get_fallback_codepage ? callbacks_.get_fallback_codepage() : 1252u;
    {
        std::scoped_lock lock(mutex_);
        if (gen != conn_gen_) return;
        last_rx_ms_ = core::now_epoch_ms();
        const auto lines = framer_.feed(data);
        for (const auto& raw_line : lines) {
            const std::string line = core::decode_irc_encoding(raw_line, fallback_cp);
            if (auto msg = parse_line(line)) {
                std::optional<NotificationEvent> n;
                handle_message_locked(*msg, events, n);
                if (n) notifs.push_back(std::move(*n));
            }
        }
        preloads = std::move(pending_preloads_);
        pending_preloads_.clear();
    }
    for (auto& ev : events) {
        if (callbacks_.emit_ui) callbacks_.emit_ui(std::move(ev));
    }
    for (auto& n : notifs) {
        if (callbacks_.on_notify) callbacks_.on_notify(std::move(n));
    }
    if (callbacks_.request_preload) {
        for (auto& tgt : preloads) callbacks_.request_preload(config_.id, std::move(tgt));
    }
}

void IrcSession::on_transport_closed(std::uint64_t gen, std::string reason) {
    std::vector<core::json::Value> events;
    {
        std::scoped_lock lock(mutex_);
        if (gen != conn_gen_) return;
        conn_.reset();
        pre_conn_wire_.clear();
        active_batches_.clear();
        znc_playback_buffers_.clear();
        connected_at_ms_ = 0;
        tls_info_.reset();
        latency_ms_ = -1;
        for (auto& [_, buf] : buffers_) {
            if (buf.is_channel) buf.joined = false;
        }
        if (manual_disconnect_) {
            state_ = ConnState::disconnected;
        } else {
            last_error_ = reason;
            auto& status = ensure_buffer_locked("*status", false);
            const std::string detail = reason.empty() ? "Connection closed by server" : reason;
            if (config_.auto_reconnect) {
                state_ = ConnState::reconnecting;
                next_reconnect_ms_ = core::now_epoch_ms() + reconnect_backoff_s_ * 1000LL;
                append_entry_locked(status, EntryKind::error, {},
                                    std::format("{} — reconnecting in {}s...", detail,
                                                reconnect_backoff_s_),
                                    core::now_epoch_ms(), false, false, {}, events);
                reconnect_backoff_s_ = std::min(reconnect_backoff_s_ * 2, 60);
            } else {
                state_ = ConnState::disconnected;
                append_entry_locked(status, EntryKind::error, {}, detail, core::now_epoch_ms(),
                                    false, false, {}, events);
            }
        }
        events.push_back(status_event_locked());
        events.push_back(buffers_event_locked());
    }
    flush_events(std::move(events), std::nullopt);
}

void IrcSession::start_sasl_locked() {
    if (config_.sasl == core::SaslMechanism::external) {
        sasl_in_progress_ = true;
        send_raw_locked("AUTHENTICATE EXTERNAL\r\n");
        return;
    }
    if (config_.sasl == core::SaslMechanism::plain) {
        const auto pass = secrets_.get(config_.id + ":sasl");
        if (!pass || pass->empty()) {
            finish_cap_locked();
            return;
        }
        const std::string user = config_.sasl_username.empty() ? active_nick_ : config_.sasl_username;
        std::string payload;
        payload.reserve(user.size() * 2 + pass->size() + 2);
        payload += user;
        payload.push_back('\0');
        payload += user;
        payload.push_back('\0');
        payload += *pass;
        sasl_pending_b64_ = core::base64_encode(payload);
        sasl_offset_ = 0;
        sasl_in_progress_ = true;
        send_raw_locked("AUTHENTICATE PLAIN\r\n");
        return;
    }
    finish_cap_locked();
}

void IrcSession::finish_cap_locked() {
    if (!cap_negotiating_) return;
    cap_negotiating_ = false;
    sasl_in_progress_ = false;
    sasl_pending_b64_.clear();
    send_raw_locked("CAP END\r\n");
}

void IrcSession::handle_cap_locked(const Message& msg, std::vector<core::json::Value>& ui_events) {
    if (msg.params.size() < 2) return;
    const std::string_view sub = msg.param(1);

    if (sub == "LS") {
        const bool more = (msg.params.size() >= 4 && msg.param(2) == "*");
        const std::string_view list = msg.trailing();
        for (auto tok : core::split(list, ' ')) {
            tok = core::trim(tok);
            if (tok.empty()) continue;
            const std::size_t eq = tok.find('=');
            const std::string_view name = eq == std::string_view::npos ? tok : tok.substr(0, eq);
            avail_caps_.emplace(name);
        }
        if (more) return;

        std::string req;
        auto want = [&](std::string_view cap) {
            if (!avail_caps_.contains(std::string(cap))) return;
            if (!req.empty()) req.push_back(' ');
            req += cap;
        };
        if (config_.sasl != core::SaslMechanism::none) want("sasl");
        for (std::string_view cap : wanted_caps) want(cap);

        if (!req.empty()) {
            send_raw_locked(format_wire_line("CAP", {"REQ", req}, true));
        } else {
            finish_cap_locked();
        }
        return;
    }

    if (sub == "ACK") {
        for (auto tok : core::split(msg.trailing(), ' ')) {
            tok = core::trim(tok);
            if (tok.empty()) continue;
            if (tok.front() == '-') enabled_caps_.erase(std::string(tok.substr(1)));
            else enabled_caps_.emplace(tok);
        }
        if (cap_negotiating_) {
            if (enabled_caps_.contains("sasl") && config_.sasl != core::SaslMechanism::none) {
                start_sasl_locked();
            } else {
                finish_cap_locked();
            }
        }
        ui_events.push_back(status_event_locked());
        return;
    }

    if (sub == "NAK") {
        if (cap_negotiating_) finish_cap_locked();
        return;
    }

    if (sub == "DEL") {
        for (auto tok : core::split(msg.trailing(), ' ')) {
            tok = core::trim(tok);
            if (!tok.empty()) enabled_caps_.erase(std::string(tok));
        }
        ui_events.push_back(status_event_locked());
    }
}

void IrcSession::handle_authenticate_locked(const Message& msg,
                                            std::vector<core::json::Value>&) {
    if (!sasl_in_progress_ || msg.param(0) != "+") return;
    if (config_.sasl == core::SaslMechanism::external) {
        send_raw_locked("AUTHENTICATE +\r\n");
        return;
    }
    if (sasl_offset_ >= sasl_pending_b64_.size()) {
        send_raw_locked("AUTHENTICATE +\r\n");
        return;
    }
    constexpr std::size_t chunk_len = 400;
    const std::size_t rem = sasl_pending_b64_.size() - sasl_offset_;
    const std::size_t n = std::min(chunk_len, rem);
    const std::string_view slice(sasl_pending_b64_.data() + sasl_offset_, n);
    sasl_offset_ += n;
    send_raw_locked(format_wire_line("AUTHENTICATE", {slice}));
    if (n == chunk_len && sasl_offset_ == sasl_pending_b64_.size()) {
        send_raw_locked("AUTHENTICATE +\r\n");
    }
}

void IrcSession::handle_privmsg_notice_locked(const Message& msg, bool is_notice,
                                              std::vector<core::json::Value>& ui_events,
                                              std::optional<NotificationEvent>& notify) {
    if (msg.params.size() < 2) return;
    const std::string_view raw_target = msg.param(0);
    const std::string_view body = msg.trailing();
    const std::string sender = msg.prefix.nick.empty() ? msg.prefix.raw : msg.prefix.nick;

    // Ignore check.
    if (callbacks_.get_ignores && !sender.empty()) {
        for (const auto& ign : callbacks_.get_ignores()) {
            if (isupport_.equals_ci(ign, sender)) return;
        }
    }

    const bool self = isupport_.equals_ci(sender, active_nick_);
    const bool to_chan = isupport_.is_channel(raw_target);
    const std::string buf_name =
        to_chan ? std::string(raw_target)
                : (self ? std::string(raw_target) : (sender.empty() ? "*status" : sender));
    const std::string bkey = buffer_key_locked(buf_name);

    // Classic ZNC playback framing without IRCv3 BATCH (*** Buffer Playback... / Playback Complete.).
    if (!is_notice && sender == "***" && to_chan) {
        if (body.starts_with("Buffer Playback")) {
            ensure_buffer_locked(buf_name, true);
            znc_playback_buffers_.insert(bkey);
            return;
        }
        if (body.starts_with("Playback Complete")) {
            znc_playback_buffers_.erase(bkey);
            return;
        }
    }

    const std::int64_t ts = message_timestamp(msg);
    const bool backlog = is_backlog_message_locked(msg, bkey, ts);
    const std::string_view batch_ref = msg.tag("batch").value_or("");

    // Handle CTCP requests inside PRIVMSG.
    if (!is_notice) {
        if (const auto ctcp = parse_ctcp(body)) {
            if (ctcp->command == "ACTION") {
                auto& buf = ensure_buffer_locked(buf_name, to_chan);
                const std::string plain = strip_formatting(ctcp->params);
                const auto extra = callbacks_.get_highlights ? callbacks_.get_highlights()
                                                             : std::vector<std::string>{};
                const bool hl = !self && (!to_chan || matches_highlight(plain, active_nick_, extra));
                append_entry_locked(buf, EntryKind::action, sender, ctcp->params, ts, hl, self,
                                    std::string(msg.tag("msgid").value_or("")), ui_events, backlog,
                                    batch_ref);
                if (hl && !backlog) {
                    notify = NotificationEvent{config_.id, config_.name, buf.name, sender,
                                               "* " + sender + " " + plain, !to_chan};
                }
                return;
            }
            if (backlog) return;
            // Automated CTCP replies with flood guard.
            const std::int64_t now = core::now_epoch_ms();
            if (!self && !sender.empty() && now - last_ctcp_reply_ms_ >= 2000) {
                last_ctcp_reply_ms_ = now;
                if (ctcp->command == "VERSION") {
                    send_raw_locked(format_wire_line(
                        "NOTICE",
                        {sender, format_ctcp("VERSION", std::format("Nullex {} (Windows 11 x64)",
                                                                    NULLEX_VERSION))},
                        true));
                } else if (ctcp->command == "PING") {
                    send_raw_locked(
                        format_wire_line("NOTICE", {sender, format_ctcp("PING", ctcp->params)}, true));
                } else if (ctcp->command == "TIME") {
                    send_raw_locked(format_wire_line(
                        "NOTICE",
                        {sender, format_ctcp("TIME", core::format_iso8601_utc(now))}, true));
                } else if (ctcp->command == "CLIENTINFO") {
                    send_raw_locked(format_wire_line(
                        "NOTICE", {sender, format_ctcp("CLIENTINFO", "ACTION CLIENTINFO PING TIME VERSION")},
                        true));
                }
            }
            return;
        }
    }

    auto& buf = ensure_buffer_locked(buf_name, to_chan);
    const std::string plain = strip_formatting(body);
    const auto extra =
        callbacks_.get_highlights ? callbacks_.get_highlights() : std::vector<std::string>{};
    const bool hl = !self && !is_notice && (!to_chan || matches_highlight(plain, active_nick_, extra));

    append_entry_locked(buf, is_notice ? EntryKind::notice : EntryKind::message, sender,
                        std::string(body), ts, hl, self,
                        std::string(msg.tag("msgid").value_or("")), ui_events, backlog, batch_ref);

    if (hl && !backlog) {
        notify = NotificationEvent{config_.id, config_.name, buf.name, sender, plain, !to_chan};
    }
    ui_events.push_back(buffers_event_locked());
}

void IrcSession::handle_mode_locked(const Message& msg, std::vector<core::json::Value>& ui_events) {
    if (msg.params.size() < 2) return;
    const std::string_view target = msg.param(0);
    if (!isupport_.is_channel(target)) {
        auto& st = ensure_buffer_locked("*status", false);
        append_entry_locked(st, EntryKind::mode, msg.prefix.nick,
                            std::format("User mode {} {}", target, msg.param(1)),
                            message_timestamp(msg), false, false, {}, ui_events);
        return;
    }

    auto& buf = ensure_buffer_locked(target, true);
    const std::string_view modestring = msg.param(1);
    std::size_t arg_idx = 2;
    bool adding = true;
    bool members_touched = false;

    for (char c : modestring) {
        if (c == '+') {
            adding = true;
            continue;
        }
        if (c == '-') {
            adding = false;
            continue;
        }
        const char sym = isupport_.mode_to_symbol(c);
        if (sym != '\0') {
            if (arg_idx < msg.params.size()) {
                const std::string key = isupport_.casefold(msg.params[arg_idx++]);
                if (auto it = buf.members.find(key); it != buf.members.end()) {
                    if (adding) {
                        if (it->second.prefixes.find(sym) == std::string::npos) {
                            it->second.prefixes.push_back(sym);
                            sort_member_prefixes_locked(it->second);
                        }
                    } else {
                        std::erase(it->second.prefixes, sym);
                    }
                    members_touched = true;
                }
            }
        } else if (isupport_.mode_takes_param(c, adding)) {
            if (arg_idx < msg.params.size()) ++arg_idx;
        } else {
            if (adding && buf.modes.find(c) == std::string::npos) buf.modes.push_back(c);
            else if (!adding) std::erase(buf.modes, c);
        }
    }

    std::string summary = std::format("{} sets mode {}", msg.prefix.nick.empty() ? msg.prefix.raw : msg.prefix.nick,
                                      modestring);
    for (std::size_t i = 2; i < msg.params.size(); ++i) {
        summary.push_back(' ');
        summary += msg.params[i];
    }
    append_entry_locked(buf, EntryKind::mode, msg.prefix.nick, std::move(summary),
                        message_timestamp(msg), false, false, {}, ui_events);
    if (members_touched) ui_events.push_back(members_event_locked(buf));
    ui_events.push_back(buffers_event_locked());
}

void IrcSession::handle_numeric_locked(int num, const Message& msg,
                                       std::vector<core::json::Value>& ui_events) {
    const std::int64_t ts = message_timestamp(msg);
    auto& status = ensure_buffer_locked("*status", false);

    switch (num) {
    case 1: { // RPL_WELCOME
        if (!msg.params.empty()) active_nick_ = msg.params[0];
        state_ = ConnState::connected;
        connected_at_ms_ = core::now_epoch_ms();
        reconnect_backoff_s_ = 2;
        append_entry_locked(status, EntryKind::system, {}, std::string(msg.trailing()), ts, false,
                            false, {}, ui_events);
        for (const auto& cmd : config_.perform) {
            if (!cmd.empty()) {
                const auto res = translate_input(cmd, "*status", config_.quit_message);
                for (const auto& line : res.wire_lines) send_raw_locked(line);
            }
        }
        for (const auto& ch : config_.auto_join) {
            if (!ch.empty()) send_raw_locked(format_wire_line("JOIN", {ch}));
        }
        ui_events.push_back(status_event_locked());
        break;
    }
    case 5: // RPL_ISUPPORT
        isupport_.apply_numeric_005(msg);
        ui_events.push_back(status_event_locked());
        break;
    case 324: { // RPL_CHANNELMODEIS
        if (msg.params.size() >= 3) {
            auto& buf = ensure_buffer_locked(msg.param(1), true);
            std::string_view m = msg.param(2);
            if (!m.empty() && m.front() == '+') m.remove_prefix(1);
            buf.modes = std::string(m);
            ui_events.push_back(buffers_event_locked());
        }
        break;
    }
    case 332: { // RPL_TOPIC
        if (msg.params.size() >= 3) {
            auto& buf = ensure_buffer_locked(msg.param(1), true);
            buf.topic = std::string(msg.trailing());
            append_entry_locked(buf, EntryKind::topic, {}, std::format("Topic: {}", buf.topic), ts,
                                false, false, {}, ui_events);
            ui_events.push_back(buffers_event_locked());
        }
        break;
    }
    case 333: { // RPL_TOPICWHOTIME
        if (msg.params.size() >= 3) {
            auto& buf = ensure_buffer_locked(msg.param(1), true);
            buf.topic_by = std::string(msg.param(2));
            ui_events.push_back(buffers_event_locked());
        }
        break;
    }
    case 353: { // RPL_NAMREPLY
        if (msg.params.size() >= 4) {
            const std::string_view chan = msg.param(2);
            auto& buf = ensure_buffer_locked(chan, true);
            const std::string key = buffer_key_locked(chan);
            if (!names_in_progress_.contains(key)) {
                buf.members.clear();
                names_in_progress_.insert(key);
            }
            for (auto tok : core::split(msg.trailing(), ' ')) {
                tok = core::trim(tok);
                if (tok.empty()) continue;
                MemberInfo m;
                while (!tok.empty() && isupport_.is_prefix_symbol(tok.front())) {
                    m.prefixes.push_back(tok.front());
                    tok.remove_prefix(1);
                }
                const std::size_t bang = tok.find('!');
                m.nick = std::string(bang == std::string_view::npos ? tok : tok.substr(0, bang));
                if (m.nick.empty()) continue;
                sort_member_prefixes_locked(m);
                buf.members.insert_or_assign(isupport_.casefold(m.nick), std::move(m));
            }
        }
        break;
    }
    case 366: { // RPL_ENDOFNAMES
        if (msg.params.size() >= 2) {
            const std::string_view chan = msg.param(1);
            names_in_progress_.erase(buffer_key_locked(chan));
            if (auto* buf = find_buffer_locked(chan)) {
                ui_events.push_back(members_event_locked(*buf));
                ui_events.push_back(buffers_event_locked());
            }
        }
        break;
    }
    case 433: { // ERR_NICKNAMEINUSE
        if (state_ != ConnState::connected) {
            if (!nick_alt_tried_ && !config_.alt_nick.empty() && config_.alt_nick != active_nick_) {
                nick_alt_tried_ = true;
                active_nick_ = config_.alt_nick;
            } else {
                active_nick_.push_back('_');
            }
            send_raw_locked(format_wire_line("NICK", {active_nick_}));
            append_entry_locked(status, EntryKind::system, {},
                                std::format("Nickname in use, trying '{}'", active_nick_), ts,
                                false, false, {}, ui_events);
            ui_events.push_back(status_event_locked());
        } else {
            append_entry_locked(status, EntryKind::error, {},
                                std::format("Nickname '{}' is already in use", msg.param(1)), ts,
                                false, false, {}, ui_events);
        }
        break;
    }
    case 900: // RPL_LOGGEDIN
    case 903: // RPL_SASLSUCCESS
        append_entry_locked(status, EntryKind::system, {}, std::string(msg.trailing()), ts, false,
                            false, {}, ui_events);
        if (num == 903) finish_cap_locked();
        break;
    case 904: // ERR_SASLFAIL
    case 905: // ERR_SASLTOOLONG
    case 906: // ERR_SASLABORTED
    case 907: // ERR_SASLALREADY
        append_entry_locked(status, EntryKind::error, {},
                            std::format("SASL: {}", msg.trailing()), ts, false, false, {},
                            ui_events);
        finish_cap_locked();
        break;
    default: {
        // Surface MOTD, WHOIS, server info, and error numerics cleanly in *status.
        if (num == 375 || num == 376 || num == 315 || num == 318 || num == 323) break;
        std::string line;
        for (std::size_t i = 1; i < msg.params.size(); ++i) {
            if (!line.empty()) line.push_back(' ');
            line += msg.params[i];
        }
        if (!line.empty()) {
            const bool is_err = (num >= 400 && num < 600);
            append_entry_locked(status, is_err ? EntryKind::error : EntryKind::system, {},
                                std::move(line), ts, false, false, {}, ui_events);
        }
        break;
    }
    }
}

void IrcSession::handle_message_locked(const Message& msg,
                                       std::vector<core::json::Value>& ui_events,
                                       std::optional<NotificationEvent>& notify) {
    const std::int64_t ts = message_timestamp(msg);

    if (const int num = msg.numeric(); num > 0) {
        handle_numeric_locked(num, msg, ui_events);
        return;
    }

    if (msg.command == "PING") {
        send_raw_locked(format_wire_line("PONG", {msg.trailing()}, true));
        return;
    }

    if (msg.command == "PONG") {
        const std::string_view tok = msg.trailing();
        if (tok.starts_with("nullex-")) {
            std::int64_t sent = 0;
            const auto sv = tok.substr(7);
            if (std::from_chars(sv.data(), sv.data() + sv.size(), sent).ec == std::errc{}) {
                latency_ms_ = static_cast<int>(std::max<std::int64_t>(0, core::now_epoch_ms() - sent));
                ui_events.push_back(status_event_locked());
            }
        }
        return;
    }

    if (msg.command == "CAP") {
        handle_cap_locked(msg, ui_events);
        return;
    }

    if (msg.command == "AUTHENTICATE") {
        handle_authenticate_locked(msg, ui_events);
        return;
    }

    if (msg.command == "BATCH") {
        const std::string_view ref_arg = msg.param(0);
        if (ref_arg.size() >= 2 && ref_arg[0] == '+') {
            const std::string ref(ref_arg.substr(1));
            const std::string type = core::to_lower_ascii(msg.param(1));
            ActiveBatch ab;
            ab.type = type;
            ab.target = std::string(msg.param(2));
            ab.is_backlog = (type == "znc.in/playback" || type == "chathistory" ||
                             type == "draft/chathistory" ||
                             type.find("playback") != std::string::npos);
            active_batches_.insert_or_assign(ref, std::move(ab));
        } else if (ref_arg.size() >= 2 && ref_arg[0] == '-') {
            const auto it = active_batches_.find(std::string(ref_arg.substr(1)));
            if (it != active_batches_.end()) {
                if (it->second.dirty && !it->second.dirty_target.empty()) {
                    if (auto* buf = find_buffer_locked(it->second.dirty_target)) {
                        ui_events.push_back(buffer_messages_event_locked(*buf));
                    }
                }
                active_batches_.erase(it);
            }
        }
        return;
    }

    if (msg.command == "PRIVMSG") {
        handle_privmsg_notice_locked(msg, false, ui_events, notify);
        return;
    }

    if (msg.command == "NOTICE") {
        handle_privmsg_notice_locked(msg, true, ui_events, notify);
        return;
    }

    if (msg.command == "JOIN") {
        const std::string_view chan = msg.param(0);
        if (chan.empty()) return;
        auto& buf = ensure_buffer_locked(chan, true);
        const std::string nick = msg.prefix.nick;
        if (isupport_.equals_ci(nick, active_nick_)) {
            buf.joined = true;
            send_raw_locked(format_wire_line("MODE", {chan}));
            if (enabled_caps_.contains("draft/chathistory")) {
                send_raw_locked(format_wire_line("CHATHISTORY", {"LATEST", chan, "*", "50"}));
            }
        }
        MemberInfo m;
        m.nick = nick;
        if (msg.params.size() >= 2 && msg.param(1) != "*") m.account = std::string(msg.param(1));
        buf.members.insert_or_assign(isupport_.casefold(nick), std::move(m));
        append_entry_locked(buf, EntryKind::join, nick,
                            std::format("{} joined {}", nick, chan), ts, false,
                            isupport_.equals_ci(nick, active_nick_), {}, ui_events);
        ui_events.push_back(members_event_locked(buf));
        ui_events.push_back(buffers_event_locked());
        return;
    }

    if (msg.command == "PART") {
        const std::string_view chan = msg.param(0);
        if (auto* buf = find_buffer_locked(chan)) {
            const std::string nick = msg.prefix.nick;
            buf->members.erase(isupport_.casefold(nick));
            const bool self = isupport_.equals_ci(nick, active_nick_);
            if (self) buf->joined = false;
            const std::string_view reason = msg.params.size() >= 2 ? msg.trailing() : std::string_view{};
            append_entry_locked(*buf, EntryKind::part, nick,
                                reason.empty() ? std::format("{} left {}", nick, chan)
                                               : std::format("{} left {} ({})", nick, chan, reason),
                                ts, false, self, {}, ui_events);
            ui_events.push_back(members_event_locked(*buf));
            ui_events.push_back(buffers_event_locked());
        }
        return;
    }

    if (msg.command == "QUIT") {
        const std::string nick = msg.prefix.nick;
        const std::string key = isupport_.casefold(nick);
        const std::string_view reason = msg.trailing();
        for (auto& [_, buf] : buffers_) {
            if (!buf.is_channel) continue;
            if (buf.members.erase(key) > 0) {
                append_entry_locked(buf, EntryKind::quit, nick,
                                    reason.empty() ? std::format("{} quit", nick)
                                                   : std::format("{} quit ({})", nick, reason),
                                    ts, false, false, {}, ui_events);
                ui_events.push_back(members_event_locked(buf));
            }
        }
        ui_events.push_back(buffers_event_locked());
        return;
    }

    if (msg.command == "KICK") {
        if (msg.params.size() < 2) return;
        const std::string_view chan = msg.param(0);
        const std::string_view kicked = msg.param(1);
        const std::string_view reason = msg.params.size() >= 3 ? msg.trailing() : std::string_view{};
        if (auto* buf = find_buffer_locked(chan)) {
            buf->members.erase(isupport_.casefold(kicked));
            const bool self = isupport_.equals_ci(kicked, active_nick_);
            if (self) buf->joined = false;
            append_entry_locked(*buf, EntryKind::kick, msg.prefix.nick,
                                reason.empty()
                                    ? std::format("{} kicked {}", msg.prefix.nick, kicked)
                                    : std::format("{} kicked {} ({})", msg.prefix.nick, kicked, reason),
                                ts, self, false, {}, ui_events);
            ui_events.push_back(members_event_locked(*buf));
            ui_events.push_back(buffers_event_locked());
        }
        return;
    }

    if (msg.command == "NICK") {
        const std::string old_nick = msg.prefix.nick;
        const std::string new_nick = std::string(msg.trailing());
        if (new_nick.empty()) return;
        const bool self = isupport_.equals_ci(old_nick, active_nick_);
        if (self) {
            active_nick_ = new_nick;
            ui_events.push_back(status_event_locked());
        }
        const std::string old_key = isupport_.casefold(old_nick);
        const std::string new_key = isupport_.casefold(new_nick);
        for (auto& [_, buf] : buffers_) {
            if (!buf.is_channel) continue;
            if (auto it = buf.members.find(old_key); it != buf.members.end()) {
                MemberInfo m = std::move(it->second);
                buf.members.erase(it);
                m.nick = new_nick;
                buf.members.insert_or_assign(new_key, std::move(m));
                append_entry_locked(buf, EntryKind::nick, old_nick,
                                    std::format("{} is now known as {}", old_nick, new_nick), ts,
                                    false, self, {}, ui_events);
                ui_events.push_back(members_event_locked(buf));
            }
        }
        return;
    }

    if (msg.command == "TOPIC") {
        if (msg.params.size() >= 2) {
            auto& buf = ensure_buffer_locked(msg.param(0), true);
            buf.topic = std::string(msg.trailing());
            buf.topic_by = msg.prefix.nick;
            append_entry_locked(buf, EntryKind::topic, msg.prefix.nick,
                                std::format("{} changed topic to: {}", msg.prefix.nick, buf.topic),
                                ts, false, false, {}, ui_events);
            ui_events.push_back(buffers_event_locked());
        }
        return;
    }

    if (msg.command == "MODE") {
        handle_mode_locked(msg, ui_events);
        return;
    }

    if (msg.command == "AWAY") {
        const std::string key = isupport_.casefold(msg.prefix.nick);
        const bool away = !msg.params.empty() && !msg.trailing().empty();
        for (auto& [_, buf] : buffers_) {
            if (auto it = buf.members.find(key); it != buf.members.end()) {
                it->second.away = away;
                it->second.away_reason = away ? std::string(msg.trailing()) : std::string{};
                ui_events.push_back(members_event_locked(buf));
            }
        }
        return;
    }

    if (msg.command == "ACCOUNT") {
        const std::string key = isupport_.casefold(msg.prefix.nick);
        const std::string acct = msg.param(0) == "*" ? std::string{} : std::string(msg.param(0));
        for (auto& [_, buf] : buffers_) {
            if (auto it = buf.members.find(key); it != buf.members.end()) {
                it->second.account = acct;
            }
        }
        return;
    }

    if (msg.command == "ERROR") {
        auto& st = ensure_buffer_locked("*status", false);
        append_entry_locked(st, EntryKind::error, {}, std::string(msg.trailing()), ts, false,
                            false, {}, ui_events);
    }
}

void IrcSession::send_input(std::string_view target, std::string_view raw_input) {
    CommandResult res;
    std::vector<core::json::Value> events;
    bool trigger_reconnect = false;
    bool trigger_disconnect = false;
    std::string quit_line;

    {
        std::scoped_lock lock(mutex_);
        res = translate_input(raw_input, target, config_.quit_message);

        auto& active_buf =
            ensure_buffer_locked(target.empty() ? "*status" : target, isupport_.is_channel(target));

        switch (res.kind) {
        case CommandActionKind::error:
            append_entry_locked(active_buf, EntryKind::error, {}, res.local_text,
                                core::now_epoch_ms(), false, true, {}, events);
            break;
        case CommandActionKind::help:
            append_entry_locked(active_buf, EntryKind::system, {}, res.local_text,
                                core::now_epoch_ms(), false, true, {}, events);
            break;
        case CommandActionKind::clear_buffer:
            active_buf.entries.clear();
            active_buf.entry_limit = max_entries_per_buffer;
            events.push_back(core::json::Value::object()
                                 .set("type", core::json::Value::string("bufferCleared"))
                                 .set("net", core::json::Value::string(config_.id))
                                 .set("target", core::json::Value::string(active_buf.name)));
            break;
        case CommandActionKind::close_buffer:
            if (active_buf.name != "*status") {
                if (active_buf.is_channel && active_buf.joined) {
                    send_raw_locked(format_wire_line("PART", {active_buf.name}));
                }
                const std::string key = buffer_key_locked(active_buf.name);
                buffers_.erase(key);
                std::erase(buffer_order_, key);
                events.push_back(buffers_event_locked());
            }
            break;
        case CommandActionKind::open_query: {
            auto& qb = ensure_buffer_locked(res.target, false);
            for (const auto& line : res.wire_lines) send_raw_locked(line);
            if (res.echo_privmsg && !enabled_caps_.contains("echo-message")) {
                append_entry_locked(qb, EntryKind::message, active_nick_, res.echo_body,
                                    core::now_epoch_ms(), false, true, {}, events);
            }
            events.push_back(buffers_event_locked());
            events.push_back(core::json::Value::object()
                                 .set("type", core::json::Value::string("selectBuffer"))
                                 .set("net", core::json::Value::string(config_.id))
                                 .set("target", core::json::Value::string(qb.name)));
            break;
        }
        case CommandActionKind::disconnect:
            trigger_disconnect = true;
            if (!res.wire_lines.empty()) quit_line = res.wire_lines[0];
            break;
        case CommandActionKind::reconnect:
            trigger_reconnect = true;
            break;
        case CommandActionKind::ignore_nick:
        case CommandActionKind::unignore_nick:
            if (callbacks_.update_ignore) {
                callbacks_.update_ignore(res.target, res.kind == CommandActionKind::ignore_nick);
            }
            append_entry_locked(
                active_buf, EntryKind::system, {},
                std::format("{} '{}'",
                            res.kind == CommandActionKind::ignore_nick ? "Ignored" : "Unignored",
                            res.target),
                core::now_epoch_ms(), false, true, {}, events);
            break;
        case CommandActionKind::send_wire:
            for (const auto& line : res.wire_lines) send_raw_locked(line);
            if (res.echo_privmsg && !enabled_caps_.contains("echo-message")) {
                auto& dst = ensure_buffer_locked(res.echo_target, isupport_.is_channel(res.echo_target));
                append_entry_locked(dst, res.is_action ? EntryKind::action : EntryKind::message,
                                    active_nick_, res.echo_body, core::now_epoch_ms(), false, true,
                                    {}, events);
            }
            break;
        }
    }

    flush_events(std::move(events), std::nullopt);
    if (trigger_disconnect) disconnect();
    else if (trigger_reconnect) connect();
}

void IrcSession::mark_read(std::string_view target) {
    std::vector<core::json::Value> events;
    {
        std::scoped_lock lock(mutex_);
        if (auto* buf = find_buffer_locked(target)) {
            if (buf->unread != 0 || buf->mentions != 0) {
                buf->unread = 0;
                buf->mentions = 0;
                events.push_back(buffers_event_locked());
            }
        }
    }
    flush_events(std::move(events), std::nullopt);
}

void IrcSession::open_query(std::string_view nick) {
    std::vector<core::json::Value> events;
    std::vector<std::string> preloads;
    {
        std::scoped_lock lock(mutex_);
        auto& b = ensure_buffer_locked(nick, false);
        events.push_back(buffers_event_locked());
        events.push_back(core::json::Value::object()
                             .set("type", core::json::Value::string("selectBuffer"))
                             .set("net", core::json::Value::string(config_.id))
                             .set("target", core::json::Value::string(b.name)));
        preloads = std::move(pending_preloads_);
        pending_preloads_.clear();
    }
    flush_events(std::move(events), std::nullopt, std::move(preloads));
}

std::size_t IrcSession::merge_history(std::string_view target, std::vector<ChatEntry> entries,
                                      bool has_more, std::string oldest_date, bool allow_expand) {
    std::vector<core::json::Value> events;
    std::size_t added_count = 0;
    {
        std::scoped_lock lock(mutex_);
        auto* buf = find_buffer_locked(target);
        if (!buf) return 0;
        buf->history_preloaded = true;

        const bool meta_changed =
            buf->has_more_history != has_more ||
            (!oldest_date.empty() && buf->oldest_archive_date != oldest_date);
        buf->has_more_history = has_more;
        if (!oldest_date.empty()) buf->oldest_archive_date = std::move(oldest_date);

        std::vector<ChatEntry> fresh;
        fresh.reserve(entries.size());
        for (auto& e : entries) {
            e.backlog = true;
            e.network_id = config_.id;
            e.target = buf->name;
            if (is_duplicate_entry_locked(*buf, e.kind, e.sender, e.text, e.timestamp_ms, e.msgid)) {
                continue;
            }
            e.id = next_entry_id_++;
            fresh.push_back(std::move(e));
        }
        added_count = fresh.size();
        if (added_count == 0) {
            if (meta_changed) events.push_back(history_meta_event_locked(*buf));
        } else {
            std::vector<ChatEntry> merged;
            merged.reserve(fresh.size() + buf->entries.size());
            for (auto& e : fresh) merged.push_back(std::move(e));
            for (auto& e : buf->entries) merged.push_back(std::move(e));
            std::ranges::stable_sort(merged, [](const ChatEntry& a, const ChatEntry& b) {
                return a.timestamp_ms < b.timestamp_ms;
            });

            std::size_t cap = buf->entry_limit;
            if (allow_expand) {
                cap = std::min(max_full_backlog_entries, std::max(buf->entry_limit, merged.size()));
                buf->entry_limit = std::min(max_full_backlog_entries, std::max(buf->entry_limit, cap + 1000));
            }
            const std::size_t start = merged.size() > cap ? merged.size() - cap : 0;
            buf->entries.clear();
            for (std::size_t i = start; i < merged.size(); ++i) {
                buf->entries.push_back(std::move(merged[i]));
            }
            events.push_back(buffer_messages_event_locked(*buf));
        }
    }
    flush_events(std::move(events), std::nullopt);
    return added_count;
}

void IrcSession::set_history_meta(std::string_view target, bool has_more, std::string oldest_date) {
    std::vector<core::json::Value> events;
    {
        std::scoped_lock lock(mutex_);
        auto* buf = find_buffer_locked(target);
        if (!buf) return;
        const bool changed =
            buf->has_more_history != has_more || buf->oldest_archive_date != oldest_date;
        buf->has_more_history = has_more;
        buf->oldest_archive_date = std::move(oldest_date);
        if (changed) events.push_back(history_meta_event_locked(*buf));
    }
    flush_events(std::move(events), std::nullopt);
}

bool IrcSession::request_chathistory_before(std::string_view target, std::size_t count) {
    if (target.empty() || target == "*status") return false;
    std::scoped_lock lock(mutex_);
    if (state_ != ConnState::connected || !enabled_caps_.contains("draft/chathistory")) {
        return false;
    }
    const std::string cnt = std::to_string(std::clamp<std::size_t>(count, 1, 500));
    if (const auto* buf = find_buffer_locked(target); buf && !buf->entries.empty()) {
        const std::string ts_arg = "timestamp=" + core::format_iso8601_utc(buf->entries.front().timestamp_ms);
        send_raw_locked(format_wire_line("CHATHISTORY", {"BEFORE", buf->name, ts_arg, cnt}));
    } else {
        send_raw_locked(format_wire_line("CHATHISTORY", {"LATEST", target, "*", cnt}));
    }
    return true;
}

std::optional<std::int64_t> IrcSession::oldest_entry_timestamp(std::string_view target) const {
    std::scoped_lock lock(mutex_);
    const auto it = buffers_.find(buffer_key_locked(target));
    if (it == buffers_.end() || it->second.entries.empty()) return std::nullopt;
    return it->second.entries.front().timestamp_ms;
}

bool IrcSession::has_entry_near(std::string_view target, std::int64_t ts_ms,
                                std::int64_t tolerance_ms) const {
    std::scoped_lock lock(mutex_);
    const auto it = buffers_.find(buffer_key_locked(target));
    if (it == buffers_.end() || it->second.entries.empty()) return false;
    const auto& entries = it->second.entries;
    const auto pos = std::lower_bound(
        entries.begin(), entries.end(), ts_ms - tolerance_ms,
        [](const ChatEntry& cur, std::int64_t bound) { return cur.timestamp_ms < bound; });
    return pos != entries.end() && pos->timestamp_ms <= ts_ms + tolerance_ms;
}

std::string IrcSession::canonical_buffer_name(std::string_view target) const {
    std::scoped_lock lock(mutex_);
    const auto it = buffers_.find(buffer_key_locked(target));
    return it == buffers_.end() ? std::string(target) : it->second.name;
}

std::vector<ChatEntry> IrcSession::search_entries(std::string_view needle_lower,
                                                  std::string_view target_filter,
                                                  std::size_t max_results,
                                                  bool include_join_part) const {
    std::vector<ChatEntry> out;
    if (needle_lower.empty() || max_results == 0) return out;

    std::scoped_lock lock(mutex_);
    auto scan_buf = [&](const BufferState& buf) {
        for (auto it = buf.entries.rbegin(); it != buf.entries.rend(); ++it) {
            if (!include_join_part &&
                (it->kind == EntryKind::join || it->kind == EntryKind::part ||
                 it->kind == EntryKind::quit)) {
                continue;
            }
            const std::string plain = core::to_lower_ascii(strip_formatting(it->text));
            const std::string sender = core::to_lower_ascii(it->sender);
            if (plain.find(needle_lower) != std::string::npos ||
                sender.find(needle_lower) != std::string::npos) {
                out.push_back(*it);
                if (out.size() >= max_results) return;
            }
        }
    };

    if (!target_filter.empty()) {
        if (const auto it = buffers_.find(buffer_key_locked(target_filter)); it != buffers_.end()) {
            scan_buf(it->second);
        }
    } else {
        for (const auto& [_, buf] : buffers_) {
            scan_buf(buf);
            if (out.size() >= max_results) break;
        }
    }
    return out;
}

std::string IrcSession::prepare_jump_buffer(std::string_view target) {
    std::vector<core::json::Value> events;
    std::string canon;
    {
        std::scoped_lock lock(mutex_);
        const std::string key = buffer_key_locked(target);
        const bool existed = buffers_.contains(key);
        auto& buf = ensure_buffer_locked(target, isupport_.is_channel(target));
        canon = buf.name;
        if (!existed) {
            // Suppress default 100-line preload so jump_to_message owns the targeted load.
            std::erase_if(pending_preloads_,
                          [&](const std::string& p) { return isupport_.equals_ci(p, canon); });
        }
        const bool had_unread = buf.unread != 0 || buf.mentions != 0;
        buf.unread = 0;
        buf.mentions = 0;
        if (!existed || had_unread) events.push_back(buffers_event_locked());
        events.push_back(members_event_locked(buf));
    }
    flush_events(std::move(events), std::nullopt);
    return canon;
}

std::vector<std::string> IrcSession::open_non_status_buffers() const {
    std::scoped_lock lock(mutex_);
    std::vector<std::string> out;
    for (const auto& key : buffer_order_) {
        if (key == "*status") continue;
        if (const auto it = buffers_.find(key); it != buffers_.end()) {
            out.push_back(it->second.name);
        }
    }
    return out;
}

void IrcSession::close_buffer(std::string_view target) {
    if (target == "*status") return;
    std::vector<core::json::Value> events;
    {
        std::scoped_lock lock(mutex_);
        if (auto* b = find_buffer_locked(target)) {
            if (b->is_channel && b->joined) send_raw_locked(format_wire_line("PART", {b->name}));
            const std::string key = buffer_key_locked(target);
            buffers_.erase(key);
            std::erase(buffer_order_, key);
            events.push_back(buffers_event_locked());
        }
    }
    flush_events(std::move(events), std::nullopt);
}

void IrcSession::clear_buffer(std::string_view target) {
    std::vector<core::json::Value> events;
    {
        std::scoped_lock lock(mutex_);
        if (auto* b = find_buffer_locked(target)) {
            b->entries.clear();
            b->entry_limit = max_entries_per_buffer;
            events.push_back(core::json::Value::object()
                                 .set("type", core::json::Value::string("bufferCleared"))
                                 .set("net", core::json::Value::string(config_.id))
                                 .set("target", core::json::Value::string(b->name)));
        }
    }
    flush_events(std::move(events), std::nullopt);
}

void IrcSession::tick_1s() {
    bool should_reconnect = false;
    bool ping_timeout = false;
    {
        std::scoped_lock lock(mutex_);
        const std::int64_t now = core::now_epoch_ms();
        if (state_ == ConnState::reconnecting && !manual_disconnect_ && next_reconnect_ms_ > 0 &&
            now >= next_reconnect_ms_) {
            next_reconnect_ms_ = 0;
            should_reconnect = true;
        } else if (state_ == ConnState::connected) {
            if (last_rx_ms_ > 0 && now - last_rx_ms_ > 120'000) {
                ping_timeout = true;
            } else if (now - last_ping_sent_ms_ >= 30'000) {
                last_ping_sent_ms_ = now;
                send_raw_locked(format_wire_line("PING", {std::format("nullex-{}", now)}, true));
            }
        }
    }
    if (ping_timeout) {
        std::shared_ptr<net::IocpConnection> c;
        {
            std::scoped_lock lock(mutex_);
            c = conn_;
        }
        if (c) c->close();
    } else if (should_reconnect) {
        connect();
    }
}

core::json::Value IrcSession::status_event_locked() const {
    using core::json::Value;
    Value caps = Value::array();
    for (const auto& c : enabled_caps_) caps.push(Value::string(c));

    Value obj = Value::object()
                    .set("type", Value::string("networkStatus"))
                    .set("net", Value::string(config_.id))
                    .set("name", Value::string(config_.name))
                    .set("host", Value::string(config_.host))
                    .set("port", Value::integer(config_.port))
                    .set("state", Value::string(std::string(conn_state_name(state_))))
                    .set("nick", Value::string(active_nick_))
                    .set("latencyMs", Value::integer(latency_ms_))
                    .set("tls", Value::boolean(config_.tls))
                    .set("caps", std::move(caps));
    if (tls_info_) {
        obj.set("tlsProtocol", Value::string(tls_info_->protocol))
            .set("tlsCipher", Value::string(tls_info_->cipher_info))
            .set("tlsVerified", Value::boolean(tls_info_->verified))
            .set("tlsFingerprint", Value::string(tls_info_->peer_sha256));
    }
    if (!last_error_.empty()) obj.set("error", Value::string(last_error_));
    return obj;
}

core::json::Value IrcSession::buffers_event_locked() const {
    using core::json::Value;
    Value list = Value::array();
    for (const auto& key : buffer_order_) {
        const auto it = buffers_.find(key);
        if (it == buffers_.end()) continue;
        const auto& b = it->second;
        list.push(Value::object()
                      .set("name", Value::string(b.name))
                      .set("isChannel", Value::boolean(b.is_channel))
                      .set("joined", Value::boolean(b.joined))
                      .set("topic", Value::string(b.topic))
                      .set("modes", Value::string(b.modes))
                      .set("unread", Value::integer(b.unread))
                      .set("mentions", Value::integer(b.mentions))
                      .set("memberCount", Value::integer(static_cast<std::int64_t>(b.members.size()))));
    }
    return Value::object()
        .set("type", Value::string("buffers"))
        .set("net", Value::string(config_.id))
        .set("buffers", std::move(list));
}

core::json::Value IrcSession::members_event_locked(const BufferState& buf) const {
    using core::json::Value;
    std::vector<const MemberInfo*> sorted;
    sorted.reserve(buf.members.size());
    for (const auto& [_, m] : buf.members) sorted.push_back(&m);

    std::ranges::sort(sorted, [this](const MemberInfo* a, const MemberInfo* b) {
        const int ra = a->prefixes.empty() ? 999 : isupport_.prefix_rank(a->prefixes.front());
        const int rb = b->prefixes.empty() ? 999 : isupport_.prefix_rank(b->prefixes.front());
        if (ra != rb) return ra < rb;
        return core::to_lower_ascii(a->nick) < core::to_lower_ascii(b->nick);
    });

    Value arr = Value::array();
    for (const auto* m : sorted) {
        arr.push(Value::object()
                     .set("nick", Value::string(m->nick))
                     .set("prefix", Value::string(m->prefixes.empty() ? "" : m->prefixes.substr(0, 1)))
                     .set("prefixes", Value::string(m->prefixes))
                     .set("away", Value::boolean(m->away))
                     .set("account", Value::string(m->account))
                     .set("color", Value::integer(nick_color_index(m->nick))));
    }
    return Value::object()
        .set("type", Value::string("members"))
        .set("net", Value::string(config_.id))
        .set("target", Value::string(buf.name))
        .set("members", std::move(arr));
}

core::json::Value IrcSession::snapshot_json() const {
    std::scoped_lock lock(mutex_);
    auto st = status_event_locked();
    auto bufs = buffers_event_locked();
    st.set("buffers", bufs.object_val["buffers"]);
    return st;
}

core::json::Value IrcSession::buffer_messages_event_locked(const BufferState& buf) const {
    using core::json::Value;
    Value arr = Value::array();
    for (const auto& e : buf.entries) arr.push(e.to_json());
    return Value::object()
        .set("type", Value::string("messages"))
        .set("net", Value::string(config_.id))
        .set("target", Value::string(buf.name))
        .set("hasMoreHistory", Value::boolean(buf.has_more_history))
        .set("oldestArchiveDate", Value::string(buf.oldest_archive_date))
        .set("chathistorySupported", Value::boolean(enabled_caps_.contains("draft/chathistory")))
        .set("entries", std::move(arr));
}

core::json::Value IrcSession::history_meta_event_locked(const BufferState& buf) const {
    using core::json::Value;
    return Value::object()
        .set("type", Value::string("historyMeta"))
        .set("net", Value::string(config_.id))
        .set("target", Value::string(buf.name))
        .set("hasMoreHistory", Value::boolean(buf.has_more_history))
        .set("oldestArchiveDate", Value::string(buf.oldest_archive_date))
        .set("chathistorySupported", Value::boolean(enabled_caps_.contains("draft/chathistory")));
}

core::json::Value IrcSession::buffer_messages_json(std::string_view target) const {
    std::scoped_lock lock(mutex_);
    if (const auto it = buffers_.find(buffer_key_locked(target)); it != buffers_.end()) {
        return buffer_messages_event_locked(it->second);
    }
    using core::json::Value;
    return Value::object()
        .set("type", Value::string("messages"))
        .set("net", Value::string(config_.id))
        .set("target", Value::string(std::string(target)))
        .set("entries", Value::array());
}

core::json::Value IrcSession::buffer_members_json(std::string_view target) const {
    std::scoped_lock lock(mutex_);
    if (const auto it = buffers_.find(buffer_key_locked(target)); it != buffers_.end()) {
        return members_event_locked(it->second);
    }
    return core::json::Value::object()
        .set("type", core::json::Value::string("members"))
        .set("net", core::json::Value::string(config_.id))
        .set("target", core::json::Value::string(std::string(target)))
        .set("members", core::json::Value::array());
}

void IrcSession::flush_events(std::vector<core::json::Value> ui_events,
                              std::optional<NotificationEvent> notify,
                              std::vector<std::string> preload_targets) {
    if (callbacks_.emit_ui) {
        for (auto& ev : ui_events) callbacks_.emit_ui(std::move(ev));
    }
    if (notify && callbacks_.on_notify) callbacks_.on_notify(std::move(*notify));
    if (callbacks_.request_preload) {
        for (auto& tgt : preload_targets) callbacks_.request_preload(config_.id, std::move(tgt));
    }
}

} // namespace nullex::irc
