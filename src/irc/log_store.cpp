#include "irc/log_store.hpp"

#include "core/util.hpp"
#include "irc/format.hpp"

#include <algorithm>
#include <ctime>
#include <format>
#include <fstream>
#include <map>

namespace nullex::irc {

std::string_view entry_kind_name(EntryKind k) {
    switch (k) {
    case EntryKind::message: return "message";
    case EntryKind::action: return "action";
    case EntryKind::notice: return "notice";
    case EntryKind::system: return "system";
    case EntryKind::join: return "join";
    case EntryKind::part: return "part";
    case EntryKind::quit: return "quit";
    case EntryKind::kick: return "kick";
    case EntryKind::nick: return "nick";
    case EntryKind::topic: return "topic";
    case EntryKind::mode: return "mode";
    case EntryKind::error: return "error";
    }
    return "message";
}

EntryKind entry_kind_from_name(std::string_view name) {
    if (name == "action") return EntryKind::action;
    if (name == "notice") return EntryKind::notice;
    if (name == "system") return EntryKind::system;
    if (name == "join") return EntryKind::join;
    if (name == "part") return EntryKind::part;
    if (name == "quit") return EntryKind::quit;
    if (name == "kick") return EntryKind::kick;
    if (name == "nick") return EntryKind::nick;
    if (name == "topic") return EntryKind::topic;
    if (name == "mode") return EntryKind::mode;
    if (name == "error") return EntryKind::error;
    return EntryKind::message;
}

core::json::Value ChatEntry::to_json() const {
    using core::json::Value;
    Value spans = Value::array();
    for (const auto& s : parse_formatting(text)) {
        Value sp = Value::object().set("t", Value::string(s.text));
        if (s.bold) sp.set("b", Value::boolean(true));
        if (s.italic) sp.set("i", Value::boolean(true));
        if (s.underline) sp.set("u", Value::boolean(true));
        if (s.strikethrough) sp.set("s", Value::boolean(true));
        if (s.monospace) sp.set("m", Value::boolean(true));
        if (s.reverse) sp.set("r", Value::boolean(true));
        if (s.fg >= 0) sp.set("fg", Value::integer(s.fg));
        if (s.bg >= 0) sp.set("bg", Value::integer(s.bg));
        if (!s.fg_hex.empty()) sp.set("fgh", Value::string(s.fg_hex));
        if (!s.bg_hex.empty()) sp.set("bgh", Value::string(s.bg_hex));
        spans.push(std::move(sp));
    }

    Value obj = Value::object()
                    .set("id", Value::integer(static_cast<std::int64_t>(id)))
                    .set("ts", Value::integer(timestamp_ms))
                    .set("net", Value::string(network_id))
                    .set("target", Value::string(target))
                    .set("kind", Value::string(std::string(entry_kind_name(kind))))
                    .set("sender", Value::string(sender))
                    .set("prefix", Value::string(sender_prefix))
                    .set("text", Value::string(text))
                    .set("spans", std::move(spans))
                    .set("color", Value::integer(nick_color_index(sender)))
                    .set("highlight", Value::boolean(highlight))
                    .set("self", Value::boolean(self));
    if (!msgid.empty()) obj.set("msgid", Value::string(msgid));
    return obj;
}

std::optional<ChatEntry> ChatEntry::from_json(const core::json::Value& v) {
    if (v.kind != core::json::Value::Kind::object_v) return std::nullopt;
    ChatEntry e;
    if (auto id = v.int_of("id")) e.id = static_cast<std::uint64_t>(*id);
    if (auto ts = v.int_of("ts")) e.timestamp_ms = *ts;
    if (auto s = v.string_of("net")) e.network_id = *s;
    if (auto s = v.string_of("target")) e.target = *s;
    if (auto s = v.string_of("kind")) e.kind = entry_kind_from_name(*s);
    if (auto s = v.string_of("sender")) e.sender = *s;
    if (auto s = v.string_of("prefix")) e.sender_prefix = *s;
    if (auto s = v.string_of("text")) e.text = *s;
    if (auto s = v.string_of("msgid")) e.msgid = *s;
    if (auto b = v.bool_of("highlight")) e.highlight = *b;
    if (auto b = v.bool_of("self")) e.self = *b;
    return e;
}

namespace {

std::string year_month_utc(std::int64_t epoch_ms) {
    const std::time_t secs = static_cast<std::time_t>(epoch_ms / 1000);
    std::tm utc{};
    gmtime_s(&utc, &secs);
    return std::format("{:04d}-{:02d}", utc.tm_year + 1900, utc.tm_mon + 1);
}

core::json::Value to_disk_json(const ChatEntry& e) {
    using core::json::Value;
    Value obj = Value::object()
                    .set("ts", Value::integer(e.timestamp_ms))
                    .set("net", Value::string(e.network_id))
                    .set("target", Value::string(e.target))
                    .set("kind", Value::string(std::string(entry_kind_name(e.kind))))
                    .set("sender", Value::string(e.sender))
                    .set("prefix", Value::string(e.sender_prefix))
                    .set("text", Value::string(e.text));
    if (!e.msgid.empty()) obj.set("msgid", Value::string(e.msgid));
    if (e.highlight) obj.set("highlight", Value::boolean(true));
    if (e.self) obj.set("self", Value::boolean(true));
    return obj;
}

std::vector<std::filesystem::path> sorted_log_files(const std::filesystem::path& dir) {
    std::vector<std::filesystem::path> files;
    std::error_code ec;
    if (!std::filesystem::exists(dir, ec)) return files;
    for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
        if (entry.is_regular_file() && entry.path().extension() == L".jsonl") {
            files.push_back(entry.path());
        }
    }
    std::ranges::sort(files);
    return files;
}

} // namespace

std::string LogStore::safe_filename(std::string_view raw) {
    std::string out;
    out.reserve(raw.size());
    for (unsigned char c : raw) {
        if (c == '<' || c == '>' || c == ':' || c == '"' || c == '/' || c == '\\' || c == '|' ||
            c == '?' || c == '*' || c < 0x20) {
            out.push_back('_');
        } else {
            out.push_back(static_cast<char>(c));
        }
    }
    while (!out.empty() && (out.back() == '.' || out.back() == ' ')) out.pop_back();
    if (out.empty() || out == "." || out == "..") return "_unnamed";
    return core::to_lower_ascii(out);
}

LogStore::LogStore(core::ThreadPool& pool, std::filesystem::path root_dir)
    : pool_(pool),
      root_(root_dir.empty() ? core::app_data_dir() / L"logs" : std::move(root_dir)),
      writer_thread_([this](std::stop_token st) { writer_loop(st); }) {}

LogStore::~LogStore() {
    writer_thread_.request_stop();
    wake_cv_.notify_all();
    writer_thread_ = std::jthread{};
}

void LogStore::append(ChatEntry entry) {
    if (!enabled_.load(std::memory_order_relaxed)) return;
    if (entry.network_id.empty() || entry.target.empty()) return;
    queue_.push(std::move(entry));
    enqueued_.fetch_add(1, std::memory_order_release);
    wake_cv_.notify_one();
}

void LogStore::flush() {
    const std::uint64_t target = enqueued_.load(std::memory_order_acquire);
    wake_cv_.notify_one();
    std::unique_lock lock(wake_mu_);
    flush_cv_.wait(lock, [this, target] {
        return written_.load(std::memory_order_acquire) >= target;
    });
}

void LogStore::writer_loop(std::stop_token st) {
    for (;;) {
        auto batch = queue_.drain(512);
        if (!batch.empty()) {
            write_batch(batch);
            written_.fetch_add(batch.size(), std::memory_order_release);
            flush_cv_.notify_all();
            continue;
        }
        if (st.stop_requested()) return;

        std::unique_lock lock(wake_mu_);
        wake_cv_.wait(lock, st, [this] { return !queue_.empty(); });
    }
}

void LogStore::write_batch(const std::vector<ChatEntry>& batch) {
    std::map<std::filesystem::path, std::string> grouped;
    for (const auto& e : batch) {
        const auto file = root_ / core::to_wide(safe_filename(e.network_id)) /
                          core::to_wide(safe_filename(e.target)) /
                          core::to_wide(year_month_utc(e.timestamp_ms) + ".jsonl");
        grouped[file] += core::json::stringify(to_disk_json(e));
        grouped[file].push_back('\n');
    }

    std::error_code ec;
    for (const auto& [path, payload] : grouped) {
        std::filesystem::create_directories(path.parent_path(), ec);
        std::ofstream out(path, std::ios::binary | std::ios::app);
        if (out) out.write(payload.data(), static_cast<std::streamsize>(payload.size()));
    }
}

std::future<std::vector<ChatEntry>> LogStore::load_recent(std::string network_id,
                                                          std::string target,
                                                          std::size_t limit) const {
    return pool_.submit(
        core::TaskPriority::normal,
        [root = root_, net = std::move(network_id), tgt = std::move(target), limit]() {
            std::vector<ChatEntry> out;
            if (limit == 0) return out;
            const auto dir = root / core::to_wide(safe_filename(net)) /
                             core::to_wide(safe_filename(tgt));
            auto files = sorted_log_files(dir);
            for (auto it = files.rbegin(); it != files.rend() && out.size() < limit; ++it) {
                std::ifstream in(*it, std::ios::binary);
                if (!in) continue;
                std::vector<ChatEntry> file_entries;
                std::string line;
                while (std::getline(in, line)) {
                    if (line.empty()) continue;
                    auto doc = core::json::parse(line);
                    if (!doc) continue;
                    if (auto e = ChatEntry::from_json(*doc)) file_entries.push_back(std::move(*e));
                }
                const std::size_t need = limit - out.size();
                const std::size_t start = file_entries.size() > need ? file_entries.size() - need : 0;
                for (std::size_t i = file_entries.size(); i > start; --i) {
                    out.push_back(std::move(file_entries[i - 1]));
                }
            }
            std::ranges::reverse(out);
            return out;
        });
}

std::future<std::vector<ChatEntry>> LogStore::search(SearchQuery query) const {
    return pool_.submit(core::TaskPriority::low, [this, q = std::move(query)]() {
        std::vector<ChatEntry> results;
        const std::string needle = core::to_lower_ascii(core::trim(q.text));
        if (needle.empty() || q.max_results == 0) return results;

        std::vector<std::filesystem::path> files;
        std::error_code ec;
        if (!std::filesystem::exists(root_, ec)) return results;

        if (!q.network_id.empty() && !q.target.empty()) {
            files = sorted_log_files(root_ / core::to_wide(safe_filename(q.network_id)) /
                                     core::to_wide(safe_filename(q.target)));
        } else {
            const auto base = q.network_id.empty()
                                  ? root_
                                  : root_ / core::to_wide(safe_filename(q.network_id));
            if (std::filesystem::exists(base, ec)) {
                for (const auto& entry : std::filesystem::recursive_directory_iterator(base, ec)) {
                    if (entry.is_regular_file() && entry.path().extension() == L".jsonl") {
                        files.push_back(entry.path());
                    }
                }
            }
        }

        if (files.empty()) return results;

        // Deadlock-free parallel work-sharing across ThreadPool workers:
        // helper tasks and this task share an atomic cursor over `files`, so progress is
        // guaranteed even if all other pool workers are occupied.
        auto shared_files = std::make_shared<std::vector<std::filesystem::path>>(std::move(files));
        auto cursor = std::make_shared<std::atomic<std::size_t>>(0);
        auto scan_worker = [shared_files, cursor, needle, cap = q.max_results]() {
            std::vector<ChatEntry> local;
            for (;;) {
                const std::size_t idx = cursor->fetch_add(1, std::memory_order_relaxed);
                if (idx >= shared_files->size()) break;
                std::ifstream in((*shared_files)[idx], std::ios::binary);
                if (!in) continue;
                std::string line;
                while (std::getline(in, line)) {
                    if (line.empty()) continue;
                    if (core::to_lower_ascii(line).find(needle) == std::string::npos) continue;
                    auto doc = core::json::parse(line);
                    if (!doc) continue;
                    auto entry = ChatEntry::from_json(*doc);
                    if (!entry) continue;
                    const std::string plain = core::to_lower_ascii(strip_formatting(entry->text));
                    const std::string sender = core::to_lower_ascii(entry->sender);
                    if (plain.find(needle) != std::string::npos ||
                        sender.find(needle) != std::string::npos) {
                        local.push_back(std::move(*entry));
                        if (local.size() >= cap) break;
                    }
                }
            }
            return local;
        };

        const std::size_t max_helpers = pool_.worker_count() > 1 ? pool_.worker_count() - 1 : 0;
        const std::size_t helpers =
            shared_files->size() > 1 ? std::min<std::size_t>(shared_files->size() - 1, max_helpers)
                                     : 0;
        std::vector<std::future<std::vector<ChatEntry>>> futs;
        futs.reserve(helpers);
        for (std::size_t i = 0; i < helpers; ++i) {
            futs.push_back(pool_.submit(core::TaskPriority::low, scan_worker));
        }

        // Participate directly on the current worker, then collect helper shards.
        auto own = scan_worker();
        for (auto& e : own) results.push_back(std::move(e));
        for (auto& fut : futs) {
            auto part = fut.get();
            for (auto& e : part) results.push_back(std::move(e));
        }

        std::ranges::sort(results, [](const ChatEntry& a, const ChatEntry& b) {
            return a.timestamp_ms > b.timestamp_ms;
        });
        if (results.size() > q.max_results) results.resize(q.max_results);
        return results;
    });
}

} // namespace nullex::irc
