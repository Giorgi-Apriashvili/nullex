#pragma once

#include "core/json.hpp"
#include "core/ring_buffer.hpp"
#include "core/thread_pool.hpp"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <future>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace nullex::irc {

enum class EntryKind {
    message,
    action,
    notice,
    system,
    join,
    part,
    quit,
    kick,
    nick,
    topic,
    mode,
    error,
};

[[nodiscard]] std::string_view entry_kind_name(EntryKind k);
[[nodiscard]] EntryKind entry_kind_from_name(std::string_view name);

struct ChatEntry {
    std::uint64_t id = 0;
    std::int64_t timestamp_ms = 0;
    std::string network_id;
    std::string target; // "*status", "#channel", or nick
    EntryKind kind = EntryKind::message;
    std::string sender;
    std::string sender_prefix; // e.g. "@"
    std::string text;          // raw text (may contain mIRC codes)
    std::string msgid;         // IRCv3 msgid if present
    bool highlight = false;
    bool self = false;
    bool backlog = false;

    [[nodiscard]] core::json::Value to_json() const;
    [[nodiscard]] static std::optional<ChatEntry> from_json(const core::json::Value& v);
};

struct SearchQuery {
    std::string text;
    std::string network_id; // optional filter
    std::string target;     // optional filter
    std::size_t max_results = 200;
};

struct ArchiveInfo {
    bool has_logs = false;
    std::string oldest_date; // "YYYY-MM-DD" or "YYYY-MM"
    std::size_t file_count = 0;
};

struct HistoryPage {
    std::vector<ChatEntry> entries;
    bool has_more = false;
    std::string oldest_date;
    bool truncated = false;
};

// Async batched plain-text IRC log writer (.log, with ZNC daily YYYY-MM-DD.log and
// legacy .jsonl read support) and parallel multi-threaded log searcher.
class LogStore {
public:
    static constexpr std::size_t default_full_history_cap = 50'000;

    LogStore(core::ThreadPool& pool, std::filesystem::path root_dir = {});
    ~LogStore();

    LogStore(const LogStore&) = delete;
    LogStore& operator=(const LogStore&) = delete;

    void set_enabled(bool enabled) { enabled_.store(enabled, std::memory_order_relaxed); }
    [[nodiscard]] bool enabled() const { return enabled_.load(std::memory_order_relaxed); }

    void set_root_dir(std::filesystem::path root_dir);
    [[nodiscard]] std::filesystem::path root_dir() const;

    // Lock-free-friendly async append; returns immediately without blocking I/O threads.
    void append(ChatEntry entry);

    // Blocks until all queued log entries have been flushed to disk.
    void flush();

    // Fast metadata inspection (filenames only) to detect whether archived logs exist.
    [[nodiscard]] ArchiveInfo archive_info_sync(std::string_view network_id,
                                                std::string_view target,
                                                std::string_view alt_network = {}) const;

    // Cursor-based history loader. limit == 0 loads the entire archive up to max_full_entries.
    [[nodiscard]] HistoryPage load_history_sync(
        std::string_view network_id, std::string_view target, std::size_t limit = 150,
        std::optional<std::int64_t> before_ts = std::nullopt,
        std::size_t max_full_entries = default_full_history_cap,
        std::string_view alt_network = {}) const;

    // Loads archive entries backwards until `until_ts_ms` plus `context_before` older entries.
    [[nodiscard]] HistoryPage load_history_until_sync(
        std::string_view network_id, std::string_view target, std::int64_t until_ts_ms,
        std::size_t context_before = 50,
        std::optional<std::int64_t> before_ts = std::nullopt,
        std::size_t max_full_entries = default_full_history_cap,
        std::string_view alt_network = {}) const;

    // Loads up to `limit` most recent messages for a buffer (synchronous helper or async future).
    [[nodiscard]] std::vector<ChatEntry> load_recent_sync(std::string_view network_id,
                                                          std::string_view target,
                                                          std::size_t limit = 150) const;
    [[nodiscard]] std::future<std::vector<ChatEntry>> load_recent(std::string network_id,
                                                                  std::string target,
                                                                  std::size_t limit = 150) const;

    // Parallel full-text search across log files fanned out over ThreadPool workers.
    [[nodiscard]] std::vector<ChatEntry> search_sync(const SearchQuery& query) const;
    [[nodiscard]] std::future<std::vector<ChatEntry>> search(SearchQuery query) const;

    [[nodiscard]] static std::string safe_filename(std::string_view raw);
    [[nodiscard]] static std::string format_text_line(const ChatEntry& entry);
    [[nodiscard]] static std::optional<ChatEntry> parse_text_line(
        std::string_view line, std::string_view network_id = {}, std::string_view target = {},
        std::string_view fallback_date = {});

private:
    void writer_loop(std::stop_token st);
    void write_batch(const std::vector<ChatEntry>& batch);

    core::ThreadPool& pool_;
    mutable std::mutex root_mu_;
    std::filesystem::path root_;
    std::atomic<bool> enabled_{true};

    core::MpscBatchQueue<ChatEntry> queue_;
    std::mutex wake_mu_;
    std::condition_variable_any wake_cv_;
    std::condition_variable flush_cv_;
    std::atomic<std::uint64_t> enqueued_{0};
    std::atomic<std::uint64_t> written_{0};
    std::jthread writer_thread_;
};

} // namespace nullex::irc
