#pragma once

#include <optional>
#include <string_view>

namespace nullex::gui {

struct EmbeddedFile {
    std::string_view data;
    const wchar_t* content_type;
};

[[nodiscard]] std::optional<EmbeddedFile> find_embedded(std::wstring_view path);
[[nodiscard]] std::optional<std::string_view> embedded_license();
[[nodiscard]] std::optional<std::string_view> embedded_font_license();

} // namespace nullex::gui
