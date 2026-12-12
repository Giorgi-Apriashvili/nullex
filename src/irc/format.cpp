#include "irc/format.hpp"

#include "core/util.hpp"

#include <cctype>

namespace nullex::irc {

namespace {

bool is_digit(char c) { return c >= '0' && c <= '9'; }

bool is_hex(char c) {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

bool is_word_char(char c) {
    const auto u = static_cast<unsigned char>(c);
    return std::isalnum(u) != 0 || c == '_' || c == '-' || c == '[' || c == ']' || c == '\\' ||
           c == '`' || c == '^' || c == '{' || c == '}' || c == '|';
}

bool contains_word_ci(std::string_view haystack, std::string_view needle) {
    if (needle.empty() || needle.size() > haystack.size()) return false;
    const std::string h = core::to_lower_ascii(haystack);
    const std::string n = core::to_lower_ascii(needle);
    std::size_t pos = 0;
    while ((pos = h.find(n, pos)) != std::string::npos) {
        const bool left_ok = (pos == 0) || !is_word_char(h[pos - 1]);
        const std::size_t end = pos + n.size();
        const bool right_ok = (end == h.size()) || !is_word_char(h[end]);
        if (left_ok && right_ok) return true;
        pos += 1;
    }
    return false;
}

} // namespace

std::vector<FormatSpan> parse_formatting(std::string_view text) {
    std::vector<FormatSpan> spans;
    FormatSpan cur;

    auto flush = [&] {
        if (!cur.text.empty()) {
            spans.push_back(cur);
            cur.text.clear();
        }
    };

    for (std::size_t i = 0; i < text.size();) {
        const unsigned char ch = static_cast<unsigned char>(text[i]);
        switch (ch) {
        case 0x02: // Bold
            flush();
            cur.bold = !cur.bold;
            ++i;
            break;
        case 0x1D: // Italic
            flush();
            cur.italic = !cur.italic;
            ++i;
            break;
        case 0x1F: // Underline
            flush();
            cur.underline = !cur.underline;
            ++i;
            break;
        case 0x1E: // Strikethrough
            flush();
            cur.strikethrough = !cur.strikethrough;
            ++i;
            break;
        case 0x11: // Monospace
            flush();
            cur.monospace = !cur.monospace;
            ++i;
            break;
        case 0x16: // Reverse
            flush();
            cur.reverse = !cur.reverse;
            ++i;
            break;
        case 0x0F: // Reset all
            flush();
            cur = FormatSpan{};
            ++i;
            break;
        case 0x03: { // mIRC color: \x03[fg[,bg]]
            flush();
            ++i;
            if (i < text.size() && is_digit(text[i])) {
                int fg = text[i++] - '0';
                if (i < text.size() && is_digit(text[i])) fg = fg * 10 + (text[i++] - '0');
                cur.fg = (fg >= 0 && fg <= 98) ? fg : -1;
                cur.fg_hex.clear();
                if (i + 1 < text.size() && text[i] == ',' && is_digit(text[i + 1])) {
                    ++i; // skip ','
                    int bg = text[i++] - '0';
                    if (i < text.size() && is_digit(text[i])) bg = bg * 10 + (text[i++] - '0');
                    cur.bg = (bg >= 0 && bg <= 98) ? bg : -1;
                    cur.bg_hex.clear();
                }
            } else {
                cur.fg = -1;
                cur.bg = -1;
                cur.fg_hex.clear();
                cur.bg_hex.clear();
            }
            break;
        }
        case 0x04: { // Hex color: \x04RRGGBB[,RRGGBB]
            flush();
            ++i;
            auto read_hex6 = [&]() -> std::string {
                if (i + 6 > text.size()) return {};
                for (std::size_t k = 0; k < 6; ++k) {
                    if (!is_hex(text[i + k])) return {};
                }
                std::string hex = "#" + core::to_lower_ascii(text.substr(i, 6));
                i += 6;
                return hex;
            };
            std::string fg = read_hex6();
            if (!fg.empty()) {
                cur.fg_hex = std::move(fg);
                cur.fg = -1;
                if (i < text.size() && text[i] == ',') {
                    const std::size_t saved = i;
                    ++i;
                    std::string bg = read_hex6();
                    if (!bg.empty()) {
                        cur.bg_hex = std::move(bg);
                        cur.bg = -1;
                    } else {
                        i = saved;
                    }
                }
            } else {
                cur.fg_hex.clear();
                cur.bg_hex.clear();
            }
            break;
        }
        default:
            cur.text.push_back(text[i]);
            ++i;
            break;
        }
    }
    flush();
    return spans;
}

std::string strip_formatting(std::string_view text) {
    const auto spans = parse_formatting(text);
    std::string out;
    out.reserve(text.size());
    for (const auto& s : spans) out += s.text;
    return out;
}

bool matches_highlight(std::string_view plain_text, std::string_view current_nick,
                       const std::vector<std::string>& extra_words) {
    if (!current_nick.empty() && contains_word_ci(plain_text, current_nick)) return true;
    for (const auto& w : extra_words) {
        if (!w.empty() && contains_word_ci(plain_text, w)) return true;
    }
    return false;
}

std::uint8_t nick_color_index(std::string_view nick) {
    // FNV-1a 32-bit over ASCII-lowercased nick for consistent per-user colors.
    std::uint32_t h = 2166136261u;
    for (char c : nick) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        h ^= static_cast<unsigned char>(c);
        h *= 16777619u;
    }
    return static_cast<std::uint8_t>(h % 16u);
}

} // namespace nullex::irc
