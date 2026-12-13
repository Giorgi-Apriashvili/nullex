#include "irc/log_store.hpp"

#include "core/util.hpp"
#include "irc/format.hpp"

#include <algorithm>
#include <charconv>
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
    if (backlog) obj.set("backlog", Value::boolean(true));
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
    if (auto b = v.bool_of("backlog")) e.backlog = *b;
    return e;
}

namespace {

std::tm to_local_tm(std::int64_t epoch_ms) {
    const std::time_t secs = static_cast<std::time_t>(epoch_ms / 1000);
    std::tm local{};
    localtime_s(&local, &secs);
    return local;
}

std::string year_month_local(std::int64_t epoch_ms) {
    const std::tm local = to_local_tm(epoch_ms);
    return std::format("{:04d}-{:02d}", local.tm_year + 1900, local.tm_mon + 1);
}

std::string sanitize_single_line(std::string_view raw) {
    std::string plain = strip_formatting(raw);
    for (char& c : plain) {
        if (c == '\r' || c == '\n' || c == '\0') c = ' ';
    }
    return plain;
}

bool parse_int_field(std::string_view s, int& out) {
    const auto [end, ec] = std::from_chars(s.data(), s.data() + s.size(), out);
    return ec == std::errc{} && end == s.data() + s.size();
}

std::optional<std::int64_t> parse_local_timestamp(std::string_view s) {
    // Expected: "YYYY-MM-DD HH:MM:SS" (19 chars)
    if (s.size() != 19 || s[4] != '-' || s[7] != '-' || s[10] != ' ' || s[13] != ':' || s[16] != ':') {
        return std::nullopt;
    }
    int y = 0, mo = 0, d = 0, h = 0, mi = 0, sec = 0;
    if (!parse_int_field(s.substr(0, 4), y) || !parse_int_field(s.substr(5, 2), mo) ||
        !parse_int_field(s.substr(8, 2), d) || !parse_int_field(s.substr(11, 2), h) ||
        !parse_int_field(s.substr(14, 2), mi) || !parse_int_field(s.substr(17, 2), sec)) {
        return std::nullopt;
    }
    std::tm tm{};
    tm.tm_year = y - 1900;
    tm.tm_mon = mo - 1;
    tm.tm_mday = d;
    tm.tm_hour = h;
    tm.tm_min = mi;
    tm.tm_sec = sec;
    tm.tm_isdst = -1;
    const std::time_t t = std::mktime(&tm);
    if (t == static_cast<std::time_t>(-1)) return std::nullopt;
    return static_cast<std::int64_t>(t) * 1000LL;
}

std::string_view first_word(std::string_view s) {
    const auto sp = s.find(' ');
    return sp == std::string_view::npos ? s : s.substr(0, sp);
}

bool is_log_extension(const std::filesystem::path& p) {
    const auto ext = p.extension();
    return ext == L".log" || ext == L".jsonl";
}

std::vector<std::filesystem::path> sorted_log_files(const std::filesystem::path& dir) {
    std::vector<std::filesystem::path> files;
    std::error_code ec;
    if (!std::filesystem::exists(dir, ec)) return files;
    for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
        if (entry.is_regular_file() && is_log_extension(entry.path())) {
            files.push_back(entry.path());
        }
    }
    // Lexicographical sort places legacy YYYY-MM.jsonl before YYYY-MM.log ('j' < 'l').
    std::ranges::sort(files);
    return files;
}

std::string target_from_dir_name(const std::filesystem::path& file) {
    const std::string name = core::to_utf8(file.parent_path().filename().wstring());
    return name == "_status" ? "*status" : name;
}

std::string net_from_dir_name(const std::filesystem::path& file) {
    return core::to_utf8(file.parent_path().parent_path().filename().wstring());
}

std::optional<ChatEntry> parse_disk_line(std::string_view line, bool is_jsonl,
                                         std::string_view net, std::string_view target) {
    if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
    if (line.empty()) return std::nullopt;
    if (is_jsonl || line.front() == '{') {
        auto doc = core::json::parse(line);
        if (!doc) return std::nullopt;
        return ChatEntry::from_json(*doc);
    }
    return LogStore::parse_text_line(line, net, target);
}

} // namespace

std::string LogStore::format_text_line(const ChatEntry& e) {
    const std::tm tm = to_local_tm(e.timestamp_ms);
    const std::string ts = std::format("[{:04d}-{:02d}-{:02d} {:02d}:{:02d}:{:02d}] ",
                                       tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
                                       tm.tm_hour, tm.tm_min, tm.tm_sec);
    const std::string text = sanitize_single_line(e.text);
    switch (e.kind) {
    case EntryKind::message:
        if (!e.sender.empty()) return ts + "<" + e.sender_prefix + e.sender + "> " + text;
        return ts + "\xC2\xB7 " + text;
    case EntryKind::action:
        return e.sender.empty() ? ts + "* " + text : ts + "* " + e.sender + " " + text;
    case EntryKind::notice:
        return e.sender.empty() ? ts + "-- " + text : ts + "-" + e.sender + "- " + text;
    case EntryKind::join:   return ts + "\xE2\x86\x92 " + text; // →
    case EntryKind::part:   return ts + "\xE2\x86\x90 " + text; // ←
    case EntryKind::quit:   return ts + "\xC3\x97 " + text;     // ×
    case EntryKind::kick:   return ts + "\xE2\x8A\x98 " + text; // ⊘
    case EntryKind::nick:   return ts + "\xE2\x87\x84 " + text; // ⇄
    case EntryKind::mode:   return ts + "\xC2\xB1 " + text;     // ±
    case EntryKind::topic:  return ts + "\xE2\x97\x88 " + text; // ◈
    case EntryKind::error:  return ts + "! " + text;
    case EntryKind::system: return ts + "\xC2\xB7 " + text;     // ·
    }
    return ts + "\xC2\xB7 " + text;
}

std::optional<ChatEntry> LogStore::parse_text_line(std::string_view line,
                                                   std::string_view network_id,
                                                   std::string_view target) {
    if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
    // Minimum prefix: "[YYYY-MM-DD HH:MM:SS] " (22 chars)
    if (line.size() < 23 || line[0] != '[' || line[20] != ']' || line[21] != ' ') {
        return std::nullopt;
    }
    const auto ts = parse_local_timestamp(line.substr(1, 19));
    if (!ts) return std::nullopt;

    ChatEntry e;
    e.timestamp_ms = *ts;
    e.network_id = std::string(network_id);
    e.target = std::string(target);

    const std::string_view rest = line.substr(22);
    if (rest.starts_with('<')) {
        if (const auto close = rest.find("> "); close != std::string_view::npos && close > 1) {
            std::string_view who = rest.substr(1, close - 1);
            if (who.size() > 1 && std::string_view("~&@%+").find(who[0]) != std::string_view::npos) {
                e.sender_prefix = std::string(who.substr(0, 1));
                who.remove_prefix(1);
            }
            e.kind = EntryKind::message;
            e.sender = std::string(who);
            e.text = std::string(rest.substr(close + 2));
            return e;
        }
    }
    if (rest.starts_with("* ")) {
        e.kind = EntryKind::action;
        const std::string_view body = rest.substr(2);
        const auto sp = body.find(' ');
        if (sp != std::string_view::npos) {
            e.sender = std::string(body.substr(0, sp));
            e.text = std::string(body.substr(sp + 1));
        } else {
            e.text = std::string(body);
        }
        return e;
    }
    if (rest.starts_with("-- ")) {
        e.kind = EntryKind::notice;
        e.text = std::string(rest.substr(3));
        return e;
    }
    if (rest.starts_with('-')) {
        if (const auto close = rest.find("- ", 1); close != std::string_view::npos && close > 1) {
            const std::string_view who = rest.substr(1, close - 1);
            if (who.find(' ') == std::string_view::npos) {
                e.kind = EntryKind::notice;
                e.sender = std::string(who);
                e.text = std::string(rest.substr(close + 2));
                return e;
            }
        }
    }

    struct GlyphRule {
        std::string_view prefix;
        EntryKind kind;
        bool first_word_is_sender;
    };
    static constexpr GlyphRule rules[] = {
        {"\xE2\x86\x92 ", EntryKind::join, true},    // →
        {"\xE2\x86\x90 ", EntryKind::part, true},    // ←
        {"\xC3\x97 ",     EntryKind::quit, true},    // ×
        {"\xE2\x8A\x98 ", EntryKind::kick, true},    // ⊘
        {"\xE2\x87\x84 ", EntryKind::nick, true},    // ⇄
        {"\xC2\xB1 ",     EntryKind::mode, false},   // ±
        {"\xE2\x97\x88 ", EntryKind::topic, false},  // ◈
        {"! ",            EntryKind::error, false},
        {"\xC2\xB7 ",     EntryKind::system, false}, // ·
    };
    for (const auto& r : rules) {
        if (rest.starts_with(r.prefix)) {
            e.kind = r.kind;
            e.text = std::string(rest.substr(r.prefix.size()));
            if (r.first_word_is_sender) {
                e.sender = std::string(first_word(e.text));
            } else if (r.kind == EntryKind::mode && !std::string_view(e.text).starts_with("User mode ")) {
                e.sender = std::string(first_word(e.text));
            } else if (r.kind == EntryKind::topic &&
                       std::string_view(e.text).find(" changed topic to: ") != std::string_view::npos) {
                e.sender = std::string(first_word(e.text));
            }
            return e;
        }
    }

    e.kind = EntryKind::system;
    e.text = std::string(rest);
    return e;
}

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
                          core::to_wide(year_month_local(e.timestamp_ms) + ".log");
        grouped[file] += format_text_line(e);
        grouped[file].push_back('\n');
    }

    std::error_code ec;
    for (const auto& [path, payload] : grouped) {
        std::filesystem::create_directories(path.parent_path(), ec);
        std::ofstream out(path, std::ios::binary | std::ios::app);
        if (out) out.write(payload.data(), static_cast<std::streamsize>(payload.size()));
    }
}

std::vector<ChatEntry> LogStore::load_recent_sync(std::string_view network_id,
                                                  std::string_view target,
                                                  std::size_t limit) const {
    std::vector<ChatEntry> out;
    if (limit == 0) return out;
    const auto dir = root_ / core::to_wide(safe_filename(network_id)) /
                     core::to_wide(safe_filename(target));
    auto files = sorted_log_files(dir);
    for (auto it = files.rbegin(); it != files.rend() && out.size() < limit; ++it) {
        std::ifstream in(*it, std::ios::binary);
        if (!in) continue;
        const bool is_jsonl = it->extension() == L".jsonl";
        std::vector<ChatEntry> file_entries;
        std::string line;
        while (std::getline(in, line)) {
            if (auto e = parse_disk_line(line, is_jsonl, network_id, target)) {
                e->backlog = true;
                file_entries.push_back(std::move(*e));
            }
        }
        const std::size_t need = limit - out.size();
        const std::size_t start = file_entries.size() > need ? file_entries.size() - need : 0;
        for (std::size_t i = file_entries.size(); i > start; --i) {
            out.push_back(std::move(file_entries[i - 1]));
        }
    }
    std::ranges::reverse(out);
    return out;
}

std::future<std::vector<ChatEntry>> LogStore::load_recent(std::string network_id,
                                                          std::string target,
                                                          std::size_t limit) const {
    return pool_.submit(core::TaskPriority::normal,
                        [this, net = std::move(network_id), tgt = std::move(target), limit]() {
                            return load_recent_sync(net, tgt, limit);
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
                    if (entry.is_regular_file() && is_log_extension(entry.path())) {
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
        auto scan_worker = [shared_files, cursor, needle, cap = q.max_results,
                            net_hint = q.network_id, tgt_hint = q.target]() {
            std::vector<ChatEntry> local;
            for (;;) {
                const std::size_t idx = cursor->fetch_add(1, std::memory_order_relaxed);
                if (idx >= shared_files->size()) break;
                const auto& path = (*shared_files)[idx];
                std::ifstream in(path, std::ios::binary);
                if (!in) continue;
                const bool is_jsonl = path.extension() == L".jsonl";
                const std::string fallback_net = net_hint.empty() ? net_from_dir_name(path) : net_hint;
                const std::string fallback_tgt = tgt_hint.empty() ? target_from_dir_name(path) : tgt_hint;
                std::string line;
                while (std::getline(in, line)) {
                    if (line.empty()) continue;
                    if (core::to_lower_ascii(line).find(needle) == std::string::npos) continue;
                    auto entry = parse_disk_line(line, is_jsonl, fallback_net, fallback_tgt);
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

        std::ranges::stable_sort(results, [](const ChatEntry& a, const ChatEntry& b) {
            return a.timestamp_ms > b.timestamp_ms;
        });
        if (results.size() > q.max_results) results.resize(q.max_results);
        return results;
    });
}

} // namespace nullex::irc
