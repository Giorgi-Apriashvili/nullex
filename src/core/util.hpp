#pragma once

#include <chrono>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace nullex::core {

template <typename T = void>
using Result = std::expected<T, std::string>;

inline std::unexpected<std::string> fail(std::string msg) {
    return std::unexpected<std::string>(std::move(msg));
}

template <typename... Args>
std::unexpected<std::string> failf(std::format_string<Args...> fmt, Args&&... args) {
    return std::unexpected<std::string>(std::format(fmt, std::forward<Args>(args)...));
}

[[nodiscard]] std::wstring to_wide(std::string_view utf8);
[[nodiscard]] std::string to_utf8(std::wstring_view wide);
[[nodiscard]] bool is_valid_utf8(std::string_view s);
[[nodiscard]] std::uint32_t codepage_from_name(std::string_view name);
[[nodiscard]] std::string decode_irc_encoding(std::string_view raw,
                                              std::uint32_t fallback_codepage = 1252);

[[nodiscard]] std::string_view trim(std::string_view s);
[[nodiscard]] std::vector<std::string_view> split(std::string_view s, char delim);
[[nodiscard]] std::string to_lower_ascii(std::string_view s);
[[nodiscard]] bool iequals_ascii(std::string_view a, std::string_view b);

[[nodiscard]] std::string base64_encode(std::span<const std::uint8_t> data);
[[nodiscard]] std::string base64_encode(std::string_view text);
[[nodiscard]] std::optional<std::vector<std::uint8_t>> base64_decode(std::string_view encoded);

[[nodiscard]] std::int64_t now_epoch_ms();
[[nodiscard]] std::string format_iso8601_utc(std::int64_t epoch_ms);
[[nodiscard]] std::optional<std::int64_t> parse_iso8601_utc(std::string_view text);
[[nodiscard]] std::string format_local_hhmmss(std::int64_t epoch_ms);

[[nodiscard]] std::optional<std::string> getenv_utf8(std::string_view name);
[[nodiscard]] std::filesystem::path app_data_dir();
[[nodiscard]] std::filesystem::path local_app_data_dir();
[[nodiscard]] std::filesystem::path exe_path();
[[nodiscard]] std::filesystem::path exe_dir();

[[nodiscard]] Result<std::string> read_file(const std::filesystem::path& path);
[[nodiscard]] Result<> write_file_atomic(const std::filesystem::path& path, std::string_view data);
[[nodiscard]] std::string win32_error_message(std::uint32_t code);

// Windows per-user Run key (HKCU\Software\Microsoft\Windows\CurrentVersion\Run).
[[nodiscard]] bool is_autostart_enabled(std::wstring_view value_name = L"Nullex");
[[nodiscard]] Result<> set_autostart_enabled(bool enabled, std::wstring_view value_name = L"Nullex",
                                             const std::filesystem::path& exe_override = {});

} // namespace nullex::core
