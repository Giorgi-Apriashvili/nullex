#pragma once

#include "core/util.hpp"

#include <compare>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

namespace nullex::update {

inline constexpr std::string_view repository_url = "https://github.com/Giorgi-Apriashvili/nullex";
inline constexpr std::string_view releases_url =
    "https://github.com/Giorgi-Apriashvili/nullex/releases";
inline constexpr std::string_view default_api_url =
    "https://api.github.com/repos/Giorgi-Apriashvili/nullex/releases/latest";
inline constexpr std::string_view sums_asset_name = "SHA256SUMS.txt";

// Inno Setup HKCU Uninstall key matching AppId in installer/nullex.iss.in.
inline constexpr std::string_view installer_uninstall_key =
    "Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\"
    "{9F4A7D2E-8C11-4E5B-B620-3D1E8A4F5C91}_is1";

struct Version {
    int major = 0;
    int minor = 0;
    int patch = 0;
    auto operator<=>(const Version&) const = default;
};

[[nodiscard]] std::optional<Version> parse_version(std::string_view text);
[[nodiscard]] std::string to_string(const Version& v);
[[nodiscard]] Version current_version();

enum class InstallMode { installer, portable };

struct Asset {
    std::string name;
    std::string url;
    std::int64_t size = 0;
};

struct Release {
    std::string tag;
    Version version;
    std::string page;
    std::string notes;
    std::vector<Asset> assets;
};

struct CheckResult {
    Version current;
    Release latest;
    bool update_available = false;
    InstallMode mode = InstallMode::portable;
};

struct DownloadProgress {
    std::string phase; // "checking", "downloading", "verifying", "installing"
    std::uint64_t received_bytes = 0;
    std::uint64_t total_bytes = 0;
};

using ProgressFn = std::function<void(const DownloadProgress&)>;

[[nodiscard]] bool is_safe_release_page(std::string_view url);
[[nodiscard]] bool is_allowed_download_url(std::string_view url, std::string_view api_url);
[[nodiscard]] core::Result<Release> parse_release(std::string_view json_text,
                                                  std::string_view api_url = default_api_url);
[[nodiscard]] const Asset* find_asset(const Release& release, std::string_view name);
[[nodiscard]] std::string asset_name(const Version& v, InstallMode mode);
[[nodiscard]] std::optional<std::string> find_sha256(std::string_view sums_text,
                                                     std::string_view file_name);
[[nodiscard]] bool same_windows_dir(std::string_view a, std::string_view b);
[[nodiscard]] InstallMode detect_install_mode();

// Removes any leftover nullex.exe.old created by a previous portable self-update.
void cleanup_old_binary();

// Queries GitHub Releases latest endpoint (or NULLEX_UPDATE_API override) via WinHTTP.
[[nodiscard]] core::Result<CheckResult> check_latest(std::string_view api_url = {});

// Downloads the appropriate installer or portable zip, verifies SHA-256 against SHA256SUMS.txt,
// and returns the verified local file path ready to apply.
[[nodiscard]] core::Result<std::filesystem::path>
download_and_verify(const CheckResult& check, ProgressFn on_progress = {},
                    std::stop_token st = {});

// Launches the verified installer silently or swaps the portable binary and spawns the new exe.
// Callers should gracefully exit the current process once this returns success.
[[nodiscard]] core::Result<> apply_verified_update(const std::filesystem::path& verified_file,
                                                   InstallMode mode);

} // namespace nullex::update
