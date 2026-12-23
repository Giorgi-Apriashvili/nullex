#pragma once

#include "core/config.hpp"
#include "core/json.hpp"
#include "core/secrets.hpp"
#include "irc/commands.hpp"
#include "irc/isupport.hpp"
#include "irc/log_store.hpp"
#include "irc/message.hpp"
#include "net/iocp_transport.hpp"

#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace nullex::irc {

enum class ConnState { disconnected, connecting, registering, connected, reconnecting };

[[nodiscard]] std::string_view conn_state_name(ConnState s);

struct MemberInfo {
    std::string nick;
    std::string prefixes; // sorted highest-rank first, e.g. "@+"
    std::string account;
    bool away = false;
    std::string away_reason;
};

struct BufferState {
    std::string name; // "*status", "#channel", or nick
    bool is_channel = false;
    bool joined = false;
    bool history_preloaded = false;
    bool has_more_history = false;
    std::string oldest_archive_date;
    std::size_t entry_limit = 4000;
    std::string topic;
    std::string topic_by;
    std::string modes;
    int unread = 0;
    int mentions = 0;
    std::map<std::string, MemberInfo, std::less<>> members; // key: casefolded nick
    std::deque<ChatEntry> entries;
};

struct NotificationEvent {
    std::string network_id;
    std::string network_name;
    std::string target;
    std::string sender;
    std::string text;
    bool is_dm = false;
};

struct SessionCallbacks {
    std::function<void(core::json::Value)> emit_ui;
    std::function<void(NotificationEvent)> on_notify;
    std::function<std::vector<std::string>()> get_highlights;
    std::function<std::vector<std::string>()> get_ignores;
    std::function<void(std::string nick, bool add)> update_ignore;
    std::function<std::uint32_t()> get_fallback_codepage;
    std::function<void(std::string net_id, std::string target)> request_preload;
};

// Single IRC network session with full IRCv3 cap negotiation, SASL, state tracking, and reconnect.
class IrcSession : public std::enable_shared_from_this<IrcSession> {
public:
    static constexpr std::size_t max_entries_per_buffer = 4000;
    static constexpr std::size_t max_full_backlog_entries = 50'000;

    IrcSession(core::NetworkConfig config, net::IocpTransport& transport, LogStore& logs,
               const core::SecretStore& secrets, SessionCallbacks callbacks);
    ~IrcSession();

    IrcSession(const IrcSession&) = delete;
    IrcSession& operator=(const IrcSession&) = delete;

    void connect();
    void disconnect(std::string_view reason = {});
    void update_config(core::NetworkConfig config);
    void send_input(std::string_view target, std::string_view raw_input);
    void mark_read(std::string_view target);
    void open_query(std::string_view nick);
    void close_buffer(std::string_view target);
    void clear_buffer(std::string_view target);
    std::size_t merge_history(std::string_view target, std::vector<ChatEntry> entries,
                              bool has_more = false, std::string oldest_date = {},
                              bool allow_expand = false);
    void set_history_meta(std::string_view target, bool has_more, std::string oldest_date);
    bool request_chathistory_before(std::string_view target, std::size_t count = 100);
    [[nodiscard]] std::optional<std::int64_t> oldest_entry_timestamp(std::string_view target) const;
    [[nodiscard]] bool has_entry_near(std::string_view target, std::int64_t ts_ms,
                                      std::int64_t tolerance_ms = 2'000) const;
    [[nodiscard]] std::string canonical_buffer_name(std::string_view target) const;
    [[nodiscard]] std::vector<ChatEntry> search_entries(std::string_view needle_lower,
                                                        std::string_view target_filter,
                                                        std::size_t max_results,
                                                        bool include_join_part = true) const;
    std::string prepare_jump_buffer(std::string_view target);
    [[nodiscard]] std::vector<std::string> open_non_status_buffers() const;
    void tick_1s();

    [[nodiscard]] std::string id() const;
    [[nodiscard]] std::string network_name() const;
    [[nodiscard]] ConnState state() const;
    [[nodiscard]] std::string current_nick() const;
    [[nodiscard]] int latency_ms() const;

    [[nodiscard]] core::json::Value snapshot_json() const;
    [[nodiscard]] core::json::Value buffer_messages_json(std::string_view target) const;
    [[nodiscard]] core::json::Value buffer_members_json(std::string_view target) const;

private:
    void on_transport_connected(std::uint64_t gen, std::optional<net::TlsInfo> tls);
    void on_transport_data(std::uint64_t gen, std::span<const std::uint8_t> data);
    void on_transport_closed(std::uint64_t gen, std::string reason);

    void handle_message_locked(const Message& msg, std::vector<core::json::Value>& ui_events,
                               std::optional<NotificationEvent>& notify);
    void handle_cap_locked(const Message& msg, std::vector<core::json::Value>& ui_events);
    void handle_authenticate_locked(const Message& msg, std::vector<core::json::Value>& ui_events);
    void handle_numeric_locked(int num, const Message& msg, std::vector<core::json::Value>& ui_events);
    void handle_privmsg_notice_locked(const Message& msg, bool is_notice,
                                      std::vector<core::json::Value>& ui_events,
                                      std::optional<NotificationEvent>& notify);
    void handle_mode_locked(const Message& msg, std::vector<core::json::Value>& ui_events);

    void send_raw_locked(std::string_view wire_line);
    void begin_registration_locked();
    void finish_cap_locked();
    void start_sasl_locked();

    BufferState& ensure_buffer_locked(std::string_view name, bool is_channel);
    BufferState* find_buffer_locked(std::string_view name);
    std::string buffer_key_locked(std::string_view name) const;
    void append_entry_locked(BufferState& buf, EntryKind kind, std::string sender,
                             std::string text, std::int64_t ts_ms, bool highlight, bool self,
                             std::string msgid, std::vector<core::json::Value>& ui_events,
                             bool backlog = false, std::string_view batch_ref = {});
    [[nodiscard]] bool is_backlog_message_locked(const Message& msg, std::string_view buf_key,
                                                 std::int64_t ts_ms) const;
    [[nodiscard]] bool is_duplicate_entry_locked(const BufferState& buf, EntryKind kind,
                                                 std::string_view sender, std::string_view text,
                                                 std::int64_t ts_ms, std::string_view msgid) const;
    void sort_member_prefixes_locked(MemberInfo& m) const;
    core::json::Value status_event_locked() const;
    core::json::Value buffers_event_locked() const;
    core::json::Value buffer_messages_event_locked(const BufferState& buf) const;
    core::json::Value history_meta_event_locked(const BufferState& buf) const;
    core::json::Value members_event_locked(const BufferState& buf) const;
    void flush_events(std::vector<core::json::Value> ui_events,
                      std::optional<NotificationEvent> notify,
                      std::vector<std::string> preload_targets = {});

    net::IocpTransport& transport_;
    LogStore& logs_;
    const core::SecretStore& secrets_;
    SessionCallbacks callbacks_;

    mutable std::mutex mutex_;
    core::NetworkConfig config_;
    std::uint64_t conn_gen_ = 0;
    std::shared_ptr<net::IocpConnection> conn_;
    std::vector<std::string> pre_conn_wire_;
    LineFramer framer_;
    ISupport isupport_;

    ConnState state_ = ConnState::disconnected;
    std::string active_nick_;
    std::optional<net::TlsInfo> tls_info_;
    std::set<std::string> avail_caps_;
    std::set<std::string> enabled_caps_;
    bool cap_negotiating_ = false;
    bool sasl_in_progress_ = false;
    std::string sasl_pending_b64_;
    std::size_t sasl_offset_ = 0;
    bool manual_disconnect_ = false;
    bool nick_alt_tried_ = false;

    int reconnect_backoff_s_ = 2;
    std::int64_t next_reconnect_ms_ = 0;
    std::int64_t last_rx_ms_ = 0;
    std::int64_t last_ping_sent_ms_ = 0;
    std::int64_t last_ctcp_reply_ms_ = 0;
    int latency_ms_ = -1;

    struct ActiveBatch {
        std::string type;
        std::string target;
        bool is_backlog = false;
        bool dirty = false;
        std::string dirty_target;
    };

    std::uint64_t next_entry_id_ = 1;
    std::int64_t connected_at_ms_ = 0;
    std::vector<std::string> buffer_order_;
    std::map<std::string, BufferState, std::less<>> buffers_;
    std::set<std::string> names_in_progress_;
    std::map<std::string, ActiveBatch> active_batches_;
    std::set<std::string> znc_playback_buffers_;
    std::vector<std::string> pending_preloads_;
    std::string last_error_;
};

} // namespace nullex::irc
