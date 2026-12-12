#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace nullex::irc {

struct Prefix {
    std::string raw;
    std::string nick;
    std::string user;
    std::string host;

    [[nodiscard]] bool empty() const { return raw.empty(); }
    [[nodiscard]] bool is_user() const { return !user.empty() || !host.empty(); }
};

struct Message {
    std::map<std::string, std::string, std::less<>> tags;
    Prefix prefix;
    std::string command; // uppercase normalized
    std::vector<std::string> params;

    [[nodiscard]] std::optional<std::string_view> tag(std::string_view key) const;
    [[nodiscard]] std::string_view param(std::size_t idx) const;
    [[nodiscard]] std::string_view trailing() const;
    [[nodiscard]] int numeric() const; // 0 if not a 3-digit numeric
};

[[nodiscard]] std::string unescape_tag_value(std::string_view raw);
[[nodiscard]] std::string escape_tag_value(std::string_view val);
[[nodiscard]] Prefix parse_prefix(std::string_view raw);
[[nodiscard]] std::optional<Message> parse_line(std::string_view line);

// Safe IRC wire formatter: strips CR/LF/NUL from parameters and appends CRLF.
[[nodiscard]] std::string format_wire_line(std::string_view command,
                                           std::span<const std::string_view> params,
                                           bool force_trailing = false);
[[nodiscard]] std::string format_wire_line(std::string_view command,
                                           std::initializer_list<std::string_view> params,
                                           bool force_trailing = false);
[[nodiscard]] std::string sanitize_wire_field(std::string_view s);

// Incremental CRLF/LF stream framer with line-length protection.
class LineFramer {
public:
    explicit LineFramer(std::size_t max_line_bytes = 65536) : max_line_bytes_(max_line_bytes) {}

    [[nodiscard]] std::vector<std::string> feed(std::span<const std::uint8_t> chunk);
    [[nodiscard]] std::vector<std::string> feed(std::string_view text);
    void clear() { buf_.clear(); }

private:
    std::size_t max_line_bytes_;
    std::string buf_;
};

} // namespace nullex::irc
