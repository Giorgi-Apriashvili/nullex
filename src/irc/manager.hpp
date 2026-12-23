#pragma once

#include "core/config.hpp"
#include "core/json.hpp"
#include "core/ring_buffer.hpp"
#include "core/secrets.hpp"
#include "core/thread_pool.hpp"
#include "irc/log_store.hpp"
#include "irc/session.hpp"
#include "net/iocp_transport.hpp"

#include <condition_variable>
#include <filesystem>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace nullex::irc {

struct ManagerOptions {
    std::filesystem::path config_path;
    std::filesystem::path secrets_path;
    std::filesystem::path logs_dir;
    std::size_t worker_threads = 0;
    std::size_t io_threads = 0;
};

// Top-level parallel IRC engine orchestrating N concurrent sessions, IOCP transport,
// async log persistence/search, DPAPI credential storage, and batched UI event streaming.
class IrcManager {
public:
    using WakeUiFn = std::function<void()>;
    using NotifyFn = std::function<void(NotificationEvent)>;

    explicit IrcManager(ManagerOptions options = {});
    ~IrcManager();

    IrcManager(const IrcManager&) = delete;
    IrcManager& operator=(const IrcManager&) = delete;

    void set_callbacks(WakeUiFn wake_ui, NotifyFn on_notify);

    [[nodiscard]] core::Result<> start();
    void stop();

    void connect_network(std::string_view net_id);
    void disconnect_network(std::string_view net_id);
    [[nodiscard]] core::Result<> upsert_network(core::NetworkConfig net,
                                                std::optional<std::string> sasl_password,
                                                std::optional<std::string> server_password);
    [[nodiscard]] core::Result<> remove_network(std::string_view net_id);

    void send_input(std::string_view net_id, std::string_view target, std::string_view text);
    void mark_read(std::string_view net_id, std::string_view target);
    void open_query(std::string_view net_id, std::string_view nick);
    void close_buffer(std::string_view net_id, std::string_view target);
    void clear_buffer(std::string_view net_id, std::string_view target);

    [[nodiscard]] core::Result<> update_ui_config(core::UiConfig ui);
    [[nodiscard]] core::Config config_copy() const;
    [[nodiscard]] bool has_secret(std::string_view key) const;

    [[nodiscard]] core::json::Value full_state_json() const;
    [[nodiscard]] core::json::Value buffer_messages_json(std::string_view net_id,
                                                         std::string_view target) const;
    [[nodiscard]] core::json::Value buffer_members_json(std::string_view net_id,
                                                        std::string_view target) const;

    [[nodiscard]] std::vector<ChatEntry> search_logs_sync(SearchQuery query) const;
    [[nodiscard]] std::future<std::vector<ChatEntry>> search_logs(SearchQuery query) const;
    [[nodiscard]] std::future<std::vector<ChatEntry>> load_recent_logs(std::string net_id,
                                                                       std::string target,
                                                                       std::size_t limit = 120) const;
    void preload_buffer_history(std::string net_id, std::string target, std::size_t limit = 100,
                                bool notify_toast = false);
    void load_buffer_history(std::string net_id, std::string target, bool load_all,
                             bool notify_toast = true, std::size_t page_size = 300);
    void jump_to_message(std::string net_id, std::string target, std::int64_t ts_ms);

    [[nodiscard]] std::filesystem::path active_logs_dir() const { return logs_.root_dir(); }

    [[nodiscard]] std::vector<core::json::Value> drain_ui_events(std::size_t max_items = 256);

    // Opens an irc:// or ircs:// URI (from Windows shell protocol activation).
    void open_irc_uri(std::string_view uri);

    [[nodiscard]] core::ThreadPool& thread_pool() { return pool_; }
    [[nodiscard]] LogStore& log_store() { return logs_; }

private:
    std::shared_ptr<IrcSession> find_session(std::string_view net_id) const;
    std::shared_ptr<IrcSession> make_session(const core::NetworkConfig& cfg);
    std::filesystem::path resolve_logs_dir_locked() const;
    void refresh_all_history_meta();
    void push_ui_event(core::json::Value ev);
    void watchdog_loop(std::stop_token st);

    ManagerOptions options_;
    mutable core::ThreadPool pool_;
    net::IocpTransport transport_;
    LogStore logs_;
    core::SecretStore secrets_;

    mutable std::mutex mutex_;
    core::Config config_;
    std::vector<std::string> network_order_;
    std::map<std::string, std::shared_ptr<IrcSession>, std::less<>> sessions_;

    std::mutex cb_mutex_;
    WakeUiFn wake_ui_;
    NotifyFn on_notify_;

    core::MpscBatchQueue<core::json::Value> ui_queue_;

    std::mutex watchdog_mu_;
    std::condition_variable_any watchdog_cv_;
    std::jthread watchdog_;
    bool started_ = false;
};

} // namespace nullex::irc
