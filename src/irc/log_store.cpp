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

bool is_valid_ymd(std::string_view s, int& y, int& mo, int& d) {
    if (s.size() != 10 || s[4] != '-' || s[7] != '-') return false;
    return parse_int_field(s.substr(0, 4), y) && parse_int_field(s.substr(5, 2), mo) &&
           parse_int_field(s.substr(8, 2), d) && y >= 1970 && y <= 2199 && mo >= 1 && mo <= 12 &&
           d >= 1 && d <= 31;
}

bool is_valid_ym(std::string_view s, int& y, int& mo) {
    if (s.size() != 7 || s[4] != '-') return false;
    return parse_int_field(s.substr(0, 4), y) && parse_int_field(s.substr(5, 2), mo) &&
           y >= 1970 && y <= 2199 && mo >= 1 && mo <= 12;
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

std::string extract_znc_reason(std::string_view after_nick) {
    // Format after nick: "(user@host) (optional reason)" or "(user@host)"
    const auto open1 = after_nick.find('(');
    if (open1 == std::string_view::npos) return {};
    const auto close1 = after_nick.find(')', open1 + 1);
    if (close1 == std::string_view::npos) return {};
    const std::string_view tail = core::trim(after_nick.substr(close1 + 1));
    if (tail.size() > 2 && tail.front() == '(' && tail.back() == ')') {
        return std::string(tail);
    }
    return {};
}

void parse_znc_event(std::string_view body, std::string_view target, ChatEntry& e) {
    if (body.starts_with("Joins: ")) {
        const std::string_view nick = first_word(body.substr(7));
        e.kind = EntryKind::join;
        e.sender = std::string(nick);
        e.text = target.empty() ? std::format("{} joined", nick)
                                : std::format("{} joined {}", nick, target);
        return;
    }
    if (body.starts_with("Parts: ")) {
        const std::string_view rem = body.substr(7);
        const std::string_view nick = first_word(rem);
        const std::string reason = extract_znc_reason(rem.substr(nick.size()));
        e.kind = EntryKind::part;
        e.sender = std::string(nick);
        const std::string_view chan = target.empty() ? std::string_view("channel") : target;
        e.text = reason.empty() ? std::format("{} left {}", nick, chan)
                                : std::format("{} left {} {}", nick, chan, reason);
        return;
    }
    if (body.starts_with("Quits: ")) {
        const std::string_view rem = body.substr(7);
        const std::string_view nick = first_word(rem);
        const std::string reason = extract_znc_reason(rem.substr(nick.size()));
        e.kind = EntryKind::quit;
        e.sender = std::string(nick);
        e.text = reason.empty() ? std::format("{} quit", nick)
                                : std::format("{} quit {}", nick, reason);
        return;
    }
    if (const auto pos = body.find(" is now known as "); pos != std::string_view::npos && pos > 0) {
        const std::string_view old_nick = body.substr(0, pos);
        const std::string_view new_nick = first_word(body.substr(pos + 17));
        e.kind = EntryKind::nick;
        e.sender = std::string(old_nick);
        e.text = std::format("{} is now known as {}", old_nick, new_nick);
        return;
    }
    if (const auto pos = body.find(" changes topic to "); pos != std::string_view::npos && pos > 0) {
        const std::string_view nick = body.substr(0, pos);
        std::string_view topic = body.substr(pos + 18);
        if (topic.size() >= 2 && topic.front() == '\'' && topic.back() == '\'') {
            topic = topic.substr(1, topic.size() - 2);
        }
        e.kind = EntryKind::topic;
        e.sender = std::string(nick);
        e.text = std::format("{} changed topic to: {}", nick, topic);
        return;
    }
    if (const auto pos = body.find(" sets mode: "); pos != std::string_view::npos && pos > 0) {
        const std::string_view nick = body.substr(0, pos);
        const std::string_view modes = body.substr(pos + 12);
        e.kind = EntryKind::mode;
        e.sender = std::string(nick);
        e.text = std::format("{} sets mode {}", nick, modes);
        return;
    }
    if (const auto pos = body.find(" was kicked by "); pos != std::string_view::npos && pos > 0) {
        const std::string_view kicked = body.substr(0, pos);
        const std::string_view after = body.substr(pos + 15);
        const std::string_view op = first_word(after);
        const std::string_view reason = core::trim(after.substr(op.size()));
        e.kind = EntryKind::kick;
        e.sender = std::string(op);
        e.text = (reason.empty() || reason == "()")
                     ? std::format("{} kicked {}", op, kicked)
                     : std::format("{} kicked {} {}", op, kicked, reason);
        return;
    }
    e.kind = EntryKind::system;
    e.text = std::string(body);
}

bool is_log_extension(const std::filesystem::path& p) {
    const auto ext = p.extension();
    return ext == L".log" || ext == L".jsonl";
}

struct LogFileInfo {
    std::filesystem::path path;
    std::string month_key;     // "YYYY-MM" for dated files, else filename stem
    std::string date_label;    // "YYYY-MM-DD" or "YYYY-MM"
    std::string fallback_date; // "YYYY-MM-DD" for daily logs (e.g. ZNC)
    int sort_day = 32;         // 1..31 daily, 32 monthly/other
    int ext_rank = 1;          // 0 .jsonl, 1 .log
    bool is_jsonl = false;
    bool has_month = false;
};

LogFileInfo inspect_log_file(const std::filesystem::path& p) {
    LogFileInfo info;
    info.path = p;
    info.is_jsonl = p.extension() == L".jsonl";
    info.ext_rank = info.is_jsonl ? 0 : 1;

    const std::string stem = core::to_utf8(p.stem().wstring());
    int y = 0, mo = 0, d = 0;
    if (is_valid_ymd(stem, y, mo, d)) {
        info.month_key = stem.substr(0, 7);
        info.date_label = stem;
        info.fallback_date = stem;
        info.sort_day = d;
        info.has_month = true;
    } else if (stem.size() >= 11 &&
               (stem[stem.size() - 11] == '_' || stem[stem.size() - 11] == '-') &&
               is_valid_ymd(std::string_view(stem).substr(stem.size() - 10), y, mo, d)) {
        const std::string tail = stem.substr(stem.size() - 10);
        info.month_key = tail.substr(0, 7);
        info.date_label = tail;
        info.fallback_date = tail;
        info.sort_day = d;
        info.has_month = true;
    } else if (is_valid_ym(stem, y, mo)) {
        info.month_key = stem;
        info.date_label = stem;
        info.sort_day = 32;
        info.has_month = true;
    } else {
        info.month_key = stem;
    }
    return info;
}

void collect_dir_log_files(const std::filesystem::path& dir, std::vector<LogFileInfo>& out) {
    std::error_code ec;
    if (!std::filesystem::exists(dir, ec)) return;
    for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
        if (entry.is_regular_file() && is_log_extension(entry.path())) {
            out.push_back(inspect_log_file(entry.path()));
        }
    }
}

std::vector<LogFileInfo> collect_buffer_log_files(const std::filesystem::path& root,
                                                  std::string_view network_id,
                                                  std::string_view target,
                                                  std::string_view alt_network) {
    std::vector<LogFileInfo> files;
    const std::string safe_net = LogStore::safe_filename(network_id);
    const std::string safe_tgt = LogStore::safe_filename(target);
    const auto primary = root / core::to_wide(safe_net) / core::to_wide(safe_tgt);
    collect_dir_log_files(primary, files);

    if (!alt_network.empty()) {
        const std::string safe_alt = LogStore::safe_filename(alt_network);
        if (safe_alt != safe_net) {
            const auto secondary = root / core::to_wide(safe_alt) / core::to_wide(safe_tgt);
            std::error_code ec;
            if (std::filesystem::exists(secondary, ec) &&
                !std::filesystem::equivalent(primary, secondary, ec)) {
                collect_dir_log_files(secondary, files);
            }
        }
    }

    std::ranges::sort(files, [](const LogFileInfo& a, const LogFileInfo& b) {
        if (a.has_month != b.has_month) return a.has_month < b.has_month;
        if (a.month_key != b.month_key) return a.month_key < b.month_key;
        if (a.sort_day != b.sort_day) return a.sort_day < b.sort_day;
        if (a.ext_rank != b.ext_rank) return a.ext_rank < b.ext_rank;
        return a.path < b.path;
    });
    return files;
}

bool file_is_nonempty(const std::filesystem::path& p) {
    std::error_code ec;
    const auto sz = std::filesystem::file_size(p, ec);
    return !ec && sz > 0;
}

std::string target_from_dir_name(const std::filesystem::path& file) {
    const std::string name = core::to_utf8(file.parent_path().filename().wstring());
    return name == "_status" ? "*status" : name;
}

std::string net_from_dir_name(const std::filesystem::path& file) {
    return core::to_utf8(file.parent_path().parent_path().filename().wstring());
}

std::optional<ChatEntry> parse_disk_line(std::string_view line, bool is_jsonl,
                                         std::string_view net, std::string_view target,
                                         std::string_view fallback_date = {}) {
    if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
    if (line.empty()) return std::nullopt;
    std::string decoded_buf;
    if (!core::is_valid_utf8(line)) {
        decoded_buf = core::decode_irc_encoding(line, 1252);
        line = decoded_buf;
    }
    if (is_jsonl || line.front() == '{') {
        auto doc = core::json::parse(line);
        if (!doc) return std::nullopt;
        return ChatEntry::from_json(*doc);
    }
    return LogStore::parse_text_line(line, net, target, fallback_date);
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
                                                   std::string_view target,
                                                   std::string_view fallback_date) {
    if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
    if (line.size() < 12 || line[0] != '[') return std::nullopt;

    std::optional<std::int64_t> ts;
    std::string_view rest;
    if (line.size() >= 23 && line[20] == ']' && line[21] == ' ') {
        // Nullex / full-date format: "[YYYY-MM-DD HH:MM:SS] "
        ts = parse_local_timestamp(line.substr(1, 19));
        rest = line.substr(22);
    } else if (line.size() >= 12 && line[9] == ']' && line[10] == ' ' &&
               fallback_date.size() == 10) {
        // ZNC daily log format: "[HH:MM:SS] " with YYYY-MM-DD from filename
        std::string combined;
        combined.reserve(19);
        combined += fallback_date;
        combined.push_back(' ');
        combined += line.substr(1, 8);
        ts = parse_local_timestamp(combined);
        rest = line.substr(11);
    }
    if (!ts) return std::nullopt;

    ChatEntry e;
    e.timestamp_ms = *ts;
    e.network_id = std::string(network_id);
    e.target = std::string(target);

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
    if (rest.starts_with("*** ")) {
        parse_znc_event(rest.substr(4), target, e);
        return e;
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

void LogStore::set_root_dir(std::filesystem::path root_dir) {
    flush();
    std::scoped_lock lock(root_mu_);
    root_ = root_dir.empty() ? core::app_data_dir() / L"logs" : std::move(root_dir);
}

std::filesystem::path LogStore::root_dir() const {
    std::scoped_lock lock(root_mu_);
    return root_;
}

void LogStore::write_batch(const std::vector<ChatEntry>& batch) {
    const auto base = root_dir();
    std::map<std::filesystem::path, std::string> grouped;
    for (const auto& e : batch) {
        const auto file = base / core::to_wide(safe_filename(e.network_id)) /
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

ArchiveInfo LogStore::archive_info_sync(std::string_view network_id, std::string_view target,
                                        std::string_view alt_network) const {
    ArchiveInfo info;
    const auto files = collect_buffer_log_files(root_dir(), network_id, target, alt_network);
    for (const auto& f : files) {
        if (!file_is_nonempty(f.path)) continue;
        info.has_logs = true;
        info.file_count++;
        if (info.oldest_date.empty() && !f.date_label.empty()) {
            info.oldest_date = f.date_label;
        }
    }
    return info;
}

namespace {

HistoryPage load_history_impl(const std::filesystem::path& root, std::string_view network_id,
                              std::string_view target, std::size_t limit,
                              std::optional<std::int64_t> before_ts,
                              std::optional<std::int64_t> until_ts, std::size_t context_before,
                              std::size_t max_full_entries, std::string_view alt_network) {
    HistoryPage page;
    const bool until_mode = until_ts.has_value();
    const std::size_t cap =
        (until_mode || limit == 0) ? std::max<std::size_t>(1, max_full_entries) : limit;
    const auto files = collect_buffer_log_files(root, network_id, target, alt_network);
    if (files.empty()) return page;

    for (const auto& f : files) {
        if (!f.date_label.empty() && file_is_nonempty(f.path)) {
            page.oldest_date = f.date_label;
            break;
        }
    }

    // Skip months strictly newer than before_ts (+1 day margin for DST/UTC boundaries).
    const std::string max_ym =
        before_ts ? year_month_local(*before_ts + 86'400'000LL) : std::string{};

    auto has_older_nonempty_file = [&](std::size_t before_idx) {
        for (std::size_t i = before_idx; i > 0; --i) {
            if (file_is_nonempty(files[i - 1].path)) return true;
        }
        return false;
    };

    std::vector<ChatEntry> reversed_out;
    reversed_out.reserve(std::min<std::size_t>(cap, 4096));
    std::size_t older_count = 0;
    bool done = false;

    // Walk contiguous month_key groups from newest to oldest so mixed daily YYYY-MM-DD.log
    // and monthly YYYY-MM.log files within the same month stay strictly chronological.
    std::size_t group_end = files.size();
    while (group_end > 0 && !done && reversed_out.size() < cap) {
        const std::string& mkey = files[group_end - 1].month_key;
        std::size_t group_start = group_end - 1;
        while (group_start > 0 && files[group_start - 1].month_key == mkey) {
            --group_start;
        }

        const bool skip_group =
            before_ts.has_value() && files[group_start].has_month && mkey > max_ym;
        if (!skip_group) {
            std::vector<ChatEntry> group_entries;
            for (std::size_t fi = group_start; fi < group_end; ++fi) {
                const auto& finfo = files[fi];
                std::ifstream in(finfo.path, std::ios::binary);
                if (!in) continue;
                std::string line;
                while (std::getline(in, line)) {
                    if (auto e = parse_disk_line(line, finfo.is_jsonl, network_id, target,
                                                 finfo.fallback_date)) {
                        if (before_ts && e->timestamp_ms >= *before_ts) continue;
                        e->backlog = true;
                        group_entries.push_back(std::move(*e));
                    }
                }
            }

            if (group_end - group_start > 1 && group_entries.size() > 1) {
                std::ranges::stable_sort(group_entries, [](const ChatEntry& a, const ChatEntry& b) {
                    return a.timestamp_ms < b.timestamp_ms;
                });
                // Deduplicate identical entries when both ZNC daily and Nullex monthly logs exist.
                std::vector<ChatEntry> deduped;
                deduped.reserve(group_entries.size());
                for (auto& e : group_entries) {
                    bool dup = false;
                    for (std::size_t k = deduped.size(); k > 0; --k) {
                        const auto& prev = deduped[k - 1];
                        if (e.timestamp_ms - prev.timestamp_ms > 1000) break;
                        if (prev.kind == e.kind && core::iequals_ascii(prev.sender, e.sender) &&
                            prev.text == e.text) {
                            dup = true;
                            break;
                        }
                    }
                    if (!dup) deduped.push_back(std::move(e));
                }
                group_entries = std::move(deduped);
            }

            if (until_mode) {
                for (std::size_t i = group_entries.size(); i > 0; --i) {
                    auto& e = group_entries[i - 1];
                    const std::int64_t ts = e.timestamp_ms;
                    reversed_out.push_back(std::move(e));
                    if (ts < *until_ts) {
                        ++older_count;
                        if (older_count >= context_before) {
                            page.has_more = (i - 1 > 0) || has_older_nonempty_file(group_start);
                            done = true;
                            break;
                        }
                    }
                    if (reversed_out.size() >= cap) {
                        if ((i - 1 > 0) || has_older_nonempty_file(group_start)) {
                            page.truncated = true;
                            page.has_more = false;
                        }
                        done = true;
                        break;
                    }
                }
            } else {
                const std::size_t need = cap - reversed_out.size();
                if (group_entries.size() > need) {
                    const std::size_t start = group_entries.size() - need;
                    for (std::size_t i = group_entries.size(); i > start; --i) {
                        reversed_out.push_back(std::move(group_entries[i - 1]));
                    }
                    if (limit == 0) page.truncated = true;
                    else page.has_more = true;
                    break;
                }
                for (std::size_t i = group_entries.size(); i > 0; --i) {
                    reversed_out.push_back(std::move(group_entries[i - 1]));
                }
                if (reversed_out.size() >= cap) {
                    if (has_older_nonempty_file(group_start)) {
                        if (limit == 0) page.truncated = true;
                        else page.has_more = true;
                    }
                    break;
                }
            }
        }
        group_end = group_start;
    }

    std::ranges::reverse(reversed_out);
    page.entries = std::move(reversed_out);
    return page;
}

} // namespace

HistoryPage LogStore::load_history_sync(std::string_view network_id, std::string_view target,
                                        std::size_t limit, std::optional<std::int64_t> before_ts,
                                        std::size_t max_full_entries,
                                        std::string_view alt_network) const {
    return load_history_impl(root_dir(), network_id, target, limit, before_ts, std::nullopt, 0,
                             max_full_entries, alt_network);
}

HistoryPage LogStore::load_history_until_sync(std::string_view network_id, std::string_view target,
                                              std::int64_t until_ts_ms, std::size_t context_before,
                                              std::optional<std::int64_t> before_ts,
                                              std::size_t max_full_entries,
                                              std::string_view alt_network) const {
    return load_history_impl(root_dir(), network_id, target, 0, before_ts, until_ts_ms,
                             context_before, max_full_entries, alt_network);
}

std::vector<ChatEntry> LogStore::load_recent_sync(std::string_view network_id,
                                                  std::string_view target,
                                                  std::size_t limit) const {
    if (limit == 0) return {};
    return load_history_sync(network_id, target, limit).entries;
}

std::future<std::vector<ChatEntry>> LogStore::load_recent(std::string network_id,
                                                          std::string target,
                                                          std::size_t limit) const {
    return pool_.submit(core::TaskPriority::normal,
                        [this, net = std::move(network_id), tgt = std::move(target), limit]() {
                            return load_recent_sync(net, tgt, limit);
                        });
}

std::vector<ChatEntry> LogStore::search_sync(const SearchQuery& q) const {
    std::vector<ChatEntry> results;
    const std::string needle = core::to_lower_ascii(core::trim(q.text));
    if (needle.empty() || q.max_results == 0) return results;

    std::vector<LogFileInfo> files;
    const auto cur_root = root_dir();
    std::error_code ec;
    if (!std::filesystem::exists(cur_root, ec)) return results;

    if (!q.network_id.empty() && !q.target.empty()) {
        files = collect_buffer_log_files(cur_root, q.network_id, q.target, {});
    } else {
        const auto base = q.network_id.empty()
                              ? cur_root
                              : cur_root / core::to_wide(safe_filename(q.network_id));
        if (std::filesystem::exists(base, ec)) {
            for (const auto& entry : std::filesystem::recursive_directory_iterator(base, ec)) {
                if (entry.is_regular_file() && is_log_extension(entry.path())) {
                    files.push_back(inspect_log_file(entry.path()));
                }
            }
        }
    }

    if (files.empty()) return results;

    // Deadlock-free parallel work-sharing across ThreadPool workers:
    // helper tasks and this task share an atomic cursor over `files`, so progress is
    // guaranteed even if all other pool workers are occupied.
    auto shared_files = std::make_shared<std::vector<LogFileInfo>>(std::move(files));
    auto cursor = std::make_shared<std::atomic<std::size_t>>(0);
    auto scan_worker = [shared_files, cursor, needle, cap = q.max_results,
                        net_hint = q.network_id, tgt_hint = q.target]() {
        std::vector<ChatEntry> local;
        for (;;) {
            const std::size_t idx = cursor->fetch_add(1, std::memory_order_relaxed);
            if (idx >= shared_files->size()) break;
            const auto& finfo = (*shared_files)[idx];
            std::ifstream in(finfo.path, std::ios::binary);
            if (!in) continue;
            const std::string fallback_net =
                net_hint.empty() ? net_from_dir_name(finfo.path) : net_hint;
            const std::string fallback_tgt =
                tgt_hint.empty() ? target_from_dir_name(finfo.path) : tgt_hint;
            std::string line;
            while (std::getline(in, line)) {
                if (line.empty()) continue;
                if (core::to_lower_ascii(line).find(needle) == std::string::npos) continue;
                auto entry = parse_disk_line(line, finfo.is_jsonl, fallback_net, fallback_tgt,
                                             finfo.fallback_date);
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
}

std::future<std::vector<ChatEntry>> LogStore::search(SearchQuery query) const {
    return pool_.submit(core::TaskPriority::low,
                        [this, q = std::move(query)]() { return search_sync(q); });
}

} // namespace nullex::irc
