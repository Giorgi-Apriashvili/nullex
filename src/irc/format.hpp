#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace nullex::irc {

struct FormatSpan {
    std::string text;
    bool bold = false;
    bool italic = false;
    bool underline = false;
    bool strikethrough = false;
    bool monospace = false;
    bool reverse = false;
    int fg = -1;            // 0..98 mIRC palette, -1 = default
    int bg = -1;            // 0..98 mIRC palette, -1 = default
    std::string fg_hex;     // optional #rrggbb from \x04
    std::string bg_hex;     // optional #rrggbb from \x04
};

// Parses mIRC / IRCv3 inline formatting codes into structured spans.
[[nodiscard]] std::vector<FormatSpan> parse_formatting(std::string_view text);

// Strips all mIRC color and formatting codes, returning clean UTF-8 text.
[[nodiscard]] std::string strip_formatting(std::string_view text);

// Checks whether `text` mentions `nick` or any custom highlight keyword on word boundaries.
[[nodiscard]] bool matches_highlight(std::string_view plain_text, std::string_view current_nick,
                                     const std::vector<std::string>& extra_words = {});

// Deterministic dark-theme-friendly nick color palette index (0..15).
[[nodiscard]] std::uint8_t nick_color_index(std::string_view nick);

} // namespace nullex::irc
