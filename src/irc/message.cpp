#include "irc/message.hpp"

#include <charconv>

namespace nullex::irc {

std::optional<std::string_view> Message::tag(std::string_view key) const {
    const auto it = tags.find(key);
    if (it == tags.end()) return std::nullopt;
    return it->second;
}

std::string_view Message::param(std::size_t idx) const {
    return idx < params.size() ? std::string_view(params[idx]) : std::string_view{};
}

std::string_view Message::trailing() const {
    return params.empty() ? std::string_view{} : std::string_view(params.back());
}

int Message::numeric() const {
    if (command.size() != 3) return 0;
    int num = 0;
    const auto [p, ec] = std::from_chars(command.data(), command.data() + 3, num);
    if (ec != std::errc{} || p != command.data() + 3 || num <= 0) return 0;
    return num;
}

std::string unescape_tag_value(std::string_view raw) {
    std::string out;
    out.reserve(raw.size());
    for (std::size_t i = 0; i < raw.size(); ++i) {
        if (raw[i] == '\\' && i + 1 < raw.size()) {
            const char next = raw[++i];
            switch (next) {
            case ':': out.push_back(';'); break;
            case 's': out.push_back(' '); break;
            case '\\': out.push_back('\\'); break;
            case 'r': out.push_back('\r'); break;
            case 'n': out.push_back('\n'); break;
            default: out.push_back(next); break;
            }
        } else if (raw[i] != '\\') {
            out.push_back(raw[i]);
        }
    }
    return out;
}

std::string escape_tag_value(std::string_view val) {
    std::string out;
    out.reserve(val.size());
    for (char c : val) {
        switch (c) {
        case ';': out += "\\:"; break;
        case ' ': out += "\\s"; break;
        case '\\': out += "\\\\"; break;
        case '\r': out += "\\r"; break;
        case '\n': out += "\\n"; break;
        default: out.push_back(c); break;
        }
    }
    return out;
}

Prefix parse_prefix(std::string_view raw) {
    Prefix p;
    p.raw = std::string(raw);
    const std::size_t bang = raw.find('!');
    const std::size_t at = raw.find('@');
    if (bang != std::string_view::npos && (at == std::string_view::npos || bang < at)) {
        p.nick = std::string(raw.substr(0, bang));
        if (at != std::string_view::npos) {
            p.user = std::string(raw.substr(bang + 1, at - bang - 1));
            p.host = std::string(raw.substr(at + 1));
        } else {
            p.user = std::string(raw.substr(bang + 1));
        }
    } else if (at != std::string_view::npos) {
        p.nick = std::string(raw.substr(0, at));
        p.host = std::string(raw.substr(at + 1));
    } else {
        p.nick = std::string(raw);
    }
    return p;
}

std::optional<Message> parse_line(std::string_view line) {
    while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.remove_suffix(1);
    while (!line.empty() && line.front() == ' ') line.remove_prefix(1);
    if (line.empty()) return std::nullopt;

    Message msg;
    std::size_t pos = 0;

    auto skip_spaces = [&] {
        while (pos < line.size() && line[pos] == ' ') ++pos;
    };

    // 1. Optional IRCv3 tags: @key=val;key2
    if (pos < line.size() && line[pos] == '@') {
        ++pos;
        const std::size_t space = line.find(' ', pos);
        const std::string_view tag_block =
            space == std::string_view::npos ? line.substr(pos) : line.substr(pos, space - pos);
        std::size_t tpos = 0;
        while (tpos < tag_block.size()) {
            const std::size_t semi = tag_block.find(';', tpos);
            const std::string_view item = semi == std::string_view::npos
                                              ? tag_block.substr(tpos)
                                              : tag_block.substr(tpos, semi - tpos);
            if (!item.empty()) {
                const std::size_t eq = item.find('=');
                if (eq == std::string_view::npos) {
                    msg.tags.insert_or_assign(std::string(item), std::string{});
                } else if (eq > 0) {
                    msg.tags.insert_or_assign(std::string(item.substr(0, eq)),
                                              unescape_tag_value(item.substr(eq + 1)));
                }
            }
            if (semi == std::string_view::npos) break;
            tpos = semi + 1;
        }
        if (space == std::string_view::npos) return std::nullopt;
        pos = space + 1;
        skip_spaces();
    }

    // 2. Optional prefix: :nick!user@host or :server.name
    if (pos < line.size() && line[pos] == ':') {
        ++pos;
        const std::size_t space = line.find(' ', pos);
        if (space == std::string_view::npos) return std::nullopt;
        msg.prefix = parse_prefix(line.substr(pos, space - pos));
        pos = space + 1;
        skip_spaces();
    }

    if (pos >= line.size()) return std::nullopt;

    // 3. Command or 3-digit numeric
    const std::size_t cmd_end = line.find(' ', pos);
    const std::string_view raw_cmd =
        cmd_end == std::string_view::npos ? line.substr(pos) : line.substr(pos, cmd_end - pos);
    if (raw_cmd.empty()) return std::nullopt;
    msg.command.reserve(raw_cmd.size());
    for (char c : raw_cmd) {
        if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
        msg.command.push_back(c);
    }

    if (cmd_end == std::string_view::npos) return msg;
    pos = cmd_end + 1;
    skip_spaces();

    // 4. Parameters & optional :trailing
    while (pos < line.size()) {
        if (line[pos] == ':') {
            msg.params.emplace_back(line.substr(pos + 1));
            break;
        }
        const std::size_t space = line.find(' ', pos);
        if (space == std::string_view::npos) {
            msg.params.emplace_back(line.substr(pos));
            break;
        }
        msg.params.emplace_back(line.substr(pos, space - pos));
        pos = space + 1;
        skip_spaces();
    }

    return msg;
}

std::string sanitize_wire_field(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        if (c == '\r' || c == '\n' || c == '\0') continue;
        out.push_back(c);
    }
    return out;
}

std::string format_wire_line(std::string_view command, std::span<const std::string_view> params,
                             bool force_trailing) {
    std::string out = sanitize_wire_field(command);
    for (std::size_t i = 0; i < params.size(); ++i) {
        const std::string clean = sanitize_wire_field(params[i]);
        const bool is_last = (i + 1 == params.size());
        const bool needs_colon =
            is_last && (force_trailing || clean.empty() || clean.front() == ':' ||
                        clean.find(' ') != std::string::npos);
        out.push_back(' ');
        if (needs_colon) out.push_back(':');
        out += clean;
    }
    out += "\r\n";
    return out;
}

std::string format_wire_line(std::string_view command,
                             std::initializer_list<std::string_view> params, bool force_trailing) {
    return format_wire_line(command, std::span<const std::string_view>(params.begin(), params.size()),
                            force_trailing);
}

std::vector<std::string> LineFramer::feed(std::span<const std::uint8_t> chunk) {
    return feed(std::string_view(reinterpret_cast<const char*>(chunk.data()), chunk.size()));
}

std::vector<std::string> LineFramer::feed(std::string_view text) {
    std::vector<std::string> lines;
    if (text.empty()) return lines;
    buf_.append(text);

    std::size_t start = 0;
    for (;;) {
        const std::size_t nl = buf_.find('\n', start);
        if (nl == std::string::npos) break;
        std::size_t end = nl;
        if (end > start && buf_[end - 1] == '\r') --end;
        if (end > start) {
            lines.emplace_back(buf_.data() + start, end - start);
        }
        start = nl + 1;
    }

    if (start > 0) {
        buf_.erase(0, start);
    }
    if (buf_.size() > max_line_bytes_) {
        lines.push_back(buf_.substr(0, max_line_bytes_));
        buf_.clear();
    }
    return lines;
}

} // namespace nullex::irc
