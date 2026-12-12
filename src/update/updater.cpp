#include "update/updater.hpp"

#include "core/crypto.hpp"
#include "core/json.hpp"

#include <windows.h>

#include <winhttp.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <format>
#include <fstream>
#include <vector>

#ifndef NULLEX_VERSION
#define NULLEX_VERSION "0.4.0"
#endif

namespace nullex::update {

std::optional<Version> parse_version(std::string_view text) {
    text = core::trim(text);
    if (text.starts_with('v') || text.starts_with('V')) text.remove_prefix(1);
    const auto parts = core::split(text, '.');
    if (parts.size() != 3) return std::nullopt;
    int nums[3]{};
    for (int i = 0; i < 3; ++i) {
        const auto p = parts[static_cast<std::size_t>(i)];
        if (p.empty()) return std::nullopt;
        const auto [end, ec] = std::from_chars(p.data(), p.data() + p.size(), nums[i]);
        if (ec != std::errc{} || end != p.data() + p.size() || nums[i] < 0) return std::nullopt;
    }
    return Version{nums[0], nums[1], nums[2]};
}

std::string to_string(const Version& v) { return std::format("{}.{}.{}", v.major, v.minor, v.patch); }

Version current_version() { return parse_version(NULLEX_VERSION).value_or(Version{0, 4, 0}); }

bool is_safe_release_page(std::string_view url) {
    if (!url.starts_with(releases_url)) return false;
    if (url.find("..") != std::string_view::npos) return false;
    if (url.find_first_of(" \"'<>\\`?#%") != std::string_view::npos) return false;
    return std::ranges::none_of(url, [](char c) { return static_cast<unsigned char>(c) < 0x20; });
}

namespace {

std::string_view origin_of(std::string_view url) {
    std::size_t start = 0;
    if (url.starts_with("https://")) start = 8;
    else if (url.starts_with("http://")) start = 7;
    else return {};
    const std::size_t end = url.find_first_of("/?#", start);
    if (end == start) return {};
    return url.substr(0, end == std::string_view::npos ? url.size() : end);
}

bool is_hex64(std::string_view s) {
    if (s.size() != 64) return false;
    return std::ranges::all_of(s, [](char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
    });
}

std::string normalize_win_dir(std::string_view p) {
    std::string out;
    out.reserve(p.size());
    bool prev_sep = false;
    for (char c : p) {
        if (c == '/') c = '\\';
        if (c == '\\') {
            if (!prev_sep) out.push_back('\\');
            prev_sep = true;
        } else {
            if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
            out.push_back(c);
            prev_sep = false;
        }
    }
    while (out.size() > 3 && out.back() == '\\') out.pop_back();
    return out;
}

struct WinHttpHandle {
    HINTERNET h = nullptr;
    ~WinHttpHandle() {
        if (h) WinHttpCloseHandle(h);
    }
};

struct ParsedUrl {
    std::wstring host;
    std::wstring path_and_query;
    INTERNET_PORT port = INTERNET_DEFAULT_HTTPS_PORT;
    bool secure = true;
};

core::Result<ParsedUrl> crack_url(std::string_view url) {
    const std::wstring wurl = core::to_wide(url);
    URL_COMPONENTS uc{};
    uc.dwStructSize = sizeof(uc);
    uc.dwHostNameLength = static_cast<DWORD>(-1);
    uc.dwUrlPathLength = static_cast<DWORD>(-1);
    uc.dwExtraInfoLength = static_cast<DWORD>(-1);

    if (!WinHttpCrackUrl(wurl.c_str(), static_cast<DWORD>(wurl.size()), 0, &uc)) {
        return core::failf("invalid URL '{}'", url);
    }
    if (uc.nScheme != INTERNET_SCHEME_HTTPS && uc.nScheme != INTERNET_SCHEME_HTTP) {
        return core::fail("unsupported URL scheme");
    }
    ParsedUrl out;
    out.secure = (uc.nScheme == INTERNET_SCHEME_HTTPS);
    out.port = uc.nPort;
    out.host.assign(uc.lpszHostName, uc.dwHostNameLength);
    if (uc.dwUrlPathLength > 0) out.path_and_query.assign(uc.lpszUrlPath, uc.dwUrlPathLength);
    else out.path_and_query = L"/";
    if (uc.dwExtraInfoLength > 0) out.path_and_query.append(uc.lpszExtraInfo, uc.dwExtraInfoLength);
    return out;
}

core::Result<> http_get_stream(std::string_view url, std::string_view accept,
                               const std::function<bool(std::span<const std::uint8_t>,
                                                        std::uint64_t total)>& sink,
                               std::stop_token st = {}) {
    auto parsed = crack_url(url);
    if (!parsed) return std::unexpected(parsed.error());

    const std::wstring ua = core::to_wide(std::format("Nullex/{} (Windows 11 x64)", NULLEX_VERSION));
    WinHttpHandle session{WinHttpOpen(ua.c_str(), WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                      WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0)};
    if (!session.h) {
        return core::failf("WinHttpOpen failed: {}", core::win32_error_message(GetLastError()));
    }
    WinHttpSetTimeouts(session.h, 10000, 15000, 15000, 30000);

    WinHttpHandle conn{WinHttpConnect(session.h, parsed->host.c_str(), parsed->port, 0)};
    if (!conn.h) {
        return core::failf("WinHttpConnect failed: {}", core::win32_error_message(GetLastError()));
    }

    const DWORD flags = parsed->secure ? WINHTTP_FLAG_SECURE : 0;
    WinHttpHandle req{WinHttpOpenRequest(conn.h, L"GET", parsed->path_and_query.c_str(), nullptr,
                                         WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags)};
    if (!req.h) {
        return core::failf("WinHttpOpenRequest failed: {}",
                           core::win32_error_message(GetLastError()));
    }

    // Allow HTTPS->HTTPS redirects (e.g. GitHub release assets -> objects.githubusercontent.com).
    DWORD redir = WINHTTP_OPTION_REDIRECT_POLICY_ALWAYS;
    WinHttpSetOption(req.h, WINHTTP_OPTION_REDIRECT_POLICY, &redir, sizeof(redir));

    std::wstring headers;
    if (!accept.empty()) {
        headers = core::to_wide(std::format("Accept: {}\r\n", accept));
    }

    if (!WinHttpSendRequest(req.h, headers.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : headers.c_str(),
                            static_cast<DWORD>(headers.size()), WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !WinHttpReceiveResponse(req.h, nullptr)) {
        return core::failf("HTTP request failed: {}", core::win32_error_message(GetLastError()));
    }

    DWORD status = 0;
    DWORD status_sz = sizeof(status);
    WinHttpQueryHeaders(req.h, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                        WINHTTP_HEADER_NAME_BY_INDEX, &status, &status_sz, WINHTTP_NO_HEADER_INDEX);
    if (status < 200 || status >= 300) {
        return core::failf("HTTP {} from update server", status);
    }

    std::uint64_t total = 0;
    wchar_t len_buf[64]{};
    DWORD len_sz = sizeof(len_buf);
    if (WinHttpQueryHeaders(req.h, WINHTTP_QUERY_CONTENT_LENGTH, WINHTTP_HEADER_NAME_BY_INDEX,
                            len_buf, &len_sz, WINHTTP_NO_HEADER_INDEX)) {
        const std::string len_s = core::to_utf8(len_buf);
        std::from_chars(len_s.data(), len_s.data() + len_s.size(), total);
    }

    std::array<std::uint8_t, 65536> buf{};
    for (;;) {
        if (st.stop_requested()) return core::fail("update cancelled");
        DWORD avail = 0;
        if (!WinHttpQueryDataAvailable(req.h, &avail)) {
            return core::failf("WinHttpQueryDataAvailable failed: {}",
                               core::win32_error_message(GetLastError()));
        }
        if (avail == 0) break;
        const DWORD to_read = static_cast<DWORD>(std::min<std::size_t>(avail, buf.size()));
        DWORD read_n = 0;
        if (!WinHttpReadData(req.h, buf.data(), to_read, &read_n)) {
            return core::failf("WinHttpReadData failed: {}",
                               core::win32_error_message(GetLastError()));
        }
        if (read_n == 0) break;
        if (!sink(std::span<const std::uint8_t>(buf.data(), read_n), total)) {
            return core::fail("update download aborted");
        }
    }
    return {};
}

core::Result<std::string> http_get_string(std::string_view url, std::string_view accept,
                                          std::size_t max_bytes = 2 * 1024 * 1024,
                                          std::stop_token st = {}) {
    std::string body;
    auto r = http_get_stream(
        url, accept,
        [&](std::span<const std::uint8_t> chunk, std::uint64_t) {
            if (body.size() + chunk.size() > max_bytes) return false;
            body.append(reinterpret_cast<const char*>(chunk.data()), chunk.size());
            return true;
        },
        st);
    if (!r) return std::unexpected(r.error());
    return body;
}

} // namespace

bool is_allowed_download_url(std::string_view url, std::string_view api_url) {
    if (url.find_first_of(" \"'<>\\`") != std::string_view::npos) return false;
    if (std::ranges::any_of(url, [](char c) { return static_cast<unsigned char>(c) < 0x20; })) {
        return false;
    }
    if (url.starts_with("https://github.com/Giorgi-Apriashvili/nullex/releases/download/")) {
        return true;
    }
    // Allow same-origin URLs when testing against a custom NULLEX_UPDATE_API server.
    const auto api_origin = origin_of(api_url);
    const auto url_origin = origin_of(url);
    return !api_origin.empty() && api_origin == url_origin && api_url != default_api_url;
}

core::Result<Release> parse_release(std::string_view json_text, std::string_view api_url) {
    auto doc = core::json::parse(json_text);
    if (!doc) return core::failf("release metadata: {}", doc.error());
    if (doc->kind != core::json::Value::Kind::object_v) {
        return core::fail("release metadata is not a JSON object");
    }

    auto tag = doc->string_of("tag_name");
    if (!tag) {
        if (auto msg = doc->string_of("message")) return core::failf("GitHub API: {}", *msg);
        return core::fail("release metadata has no tag_name");
    }
    auto ver = parse_version(*tag);
    if (!ver) return core::failf("release tag '{}' is not a semantic version", *tag);

    Release r;
    r.tag = std::move(*tag);
    r.version = *ver;
    if (auto page = doc->string_of("html_url"); page && is_safe_release_page(*page)) {
        r.page = std::move(*page);
    } else {
        r.page = std::string(releases_url);
    }
    if (auto body = doc->string_of("body")) r.notes = std::move(*body);

    if (const auto* assets = doc->find("assets");
        assets && assets->kind == core::json::Value::Kind::array_v) {
        for (const auto& a : assets->array_val) {
            auto name = a.string_of("name");
            auto url = a.string_of("browser_download_url");
            if (!name || !url) continue;
            if (!is_allowed_download_url(*url, api_url)) continue;
            r.assets.push_back(Asset{.name = std::move(*name),
                                     .url = std::move(*url),
                                     .size = a.int_of("size").value_or(0)});
        }
    }
    return r;
}

const Asset* find_asset(const Release& release, std::string_view name) {
    for (const auto& a : release.assets) {
        if (a.name == name) return &a;
    }
    return nullptr;
}

std::string asset_name(const Version& v, InstallMode mode) {
    const std::string ver = to_string(v);
    if (mode == InstallMode::installer) return std::format("nullex-{}-windows-x64-setup.exe", ver);
    return std::format("nullex-{}-windows-x64.zip", ver);
}

std::optional<std::string> find_sha256(std::string_view sums_text, std::string_view file_name) {
    std::size_t pos = 0;
    while (pos < sums_text.size()) {
        const std::size_t nl = sums_text.find('\n', pos);
        std::string_view line = nl == std::string_view::npos ? sums_text.substr(pos)
                                                             : sums_text.substr(pos, nl - pos);
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        pos = (nl == std::string_view::npos) ? sums_text.size() : nl + 1;

        line = core::trim(line);
        if (line.size() < 66) continue;
        const std::string_view digest = line.substr(0, 64);
        if (!is_hex64(digest)) continue;
        std::string_view rest = line.substr(64);
        if (rest.empty() || (rest.front() != ' ' && rest.front() != '\t')) continue;
        while (!rest.empty() && (rest.front() == ' ' || rest.front() == '\t')) rest.remove_prefix(1);
        if (!rest.empty() && rest.front() == '*') rest.remove_prefix(1);
        if (rest == file_name) return core::to_lower_ascii(digest);
    }
    return std::nullopt;
}

bool same_windows_dir(std::string_view a, std::string_view b) {
    return normalize_win_dir(a) == normalize_win_dir(b);
}

InstallMode detect_install_mode() {
    HKEY key = nullptr;
    const std::wstring wkey = core::to_wide(installer_uninstall_key);
    if (RegOpenKeyExW(HKEY_CURRENT_USER, wkey.c_str(), 0, KEY_READ, &key) != ERROR_SUCCESS) {
        return InstallMode::portable;
    }
    wchar_t buf[1024]{};
    DWORD sz = sizeof(buf);
    DWORD type = 0;
    const LONG rc = RegQueryValueExW(key, L"InstallLocation", nullptr, &type,
                                     reinterpret_cast<LPBYTE>(buf), &sz);
    RegCloseKey(key);
    if (rc != ERROR_SUCCESS || (type != REG_SZ && type != REG_EXPAND_SZ)) {
        return InstallMode::portable;
    }
    const std::filesystem::path loc(buf);
    const std::string installed_bin = core::to_utf8((loc / L"bin").wstring());
    const std::string current_dir = core::to_utf8(core::exe_dir().wstring());
    return same_windows_dir(installed_bin, current_dir) ? InstallMode::installer
                                                        : InstallMode::portable;
}

void cleanup_old_binary() {
    std::error_code ec;
    auto old_path = core::exe_path();
    old_path += L".old";
    if (std::filesystem::exists(old_path, ec)) {
        std::filesystem::remove(old_path, ec);
    }
}

core::Result<CheckResult> check_latest(std::string_view api_url) {
    std::string url(api_url);
    if (url.empty()) {
        url = core::getenv_utf8("NULLEX_UPDATE_API").value_or(std::string(default_api_url));
    }
    auto body = http_get_string(url, "application/vnd.github+json");
    if (!body) return std::unexpected(body.error());

    auto rel = parse_release(*body, url);
    if (!rel) return std::unexpected(rel.error());

    CheckResult out;
    out.current = current_version();
    out.latest = std::move(*rel);
    out.update_available = out.latest.version > out.current;
    out.mode = detect_install_mode();
    return out;
}

core::Result<std::filesystem::path> download_and_verify(const CheckResult& check,
                                                        ProgressFn on_progress,
                                                        std::stop_token st) {
    const std::string target_name = asset_name(check.latest.version, check.mode);
    const Asset* target = find_asset(check.latest, target_name);
    if (!target) {
        return core::failf("release {} does not contain expected asset '{}'", check.latest.tag,
                           target_name);
    }
    const Asset* sums = find_asset(check.latest, sums_asset_name);
    if (!sums) {
        return core::failf("release {} is missing {} (refusing unverified download)",
                           check.latest.tag, sums_asset_name);
    }

    if (on_progress) on_progress(DownloadProgress{"checking", 0, 0});
    auto sums_body = http_get_string(sums->url, "text/plain", 256 * 1024, st);
    if (!sums_body) return std::unexpected(sums_body.error());

    const auto expected_sha = find_sha256(*sums_body, target->name);
    if (!expected_sha) {
        return core::failf("{} does not list a SHA-256 digest for '{}'", sums_asset_name,
                           target->name);
    }

    const auto stage_dir = core::local_app_data_dir() / L"updates";
    std::error_code ec;
    std::filesystem::create_directories(stage_dir, ec);
    const auto dest = stage_dir / core::to_wide(target->name);
    auto part = dest;
    part += L".part";

    std::uint64_t received = 0;
    {
        std::ofstream out(part, std::ios::binary | std::ios::trunc);
        if (!out) return core::fail("cannot create staging file for update download");
        auto dl = http_get_stream(
            target->url, "application/octet-stream",
            [&](std::span<const std::uint8_t> chunk, std::uint64_t total) {
                out.write(reinterpret_cast<const char*>(chunk.data()),
                          static_cast<std::streamsize>(chunk.size()));
                if (!out.good()) return false;
                received += chunk.size();
                if (on_progress) {
                    const std::uint64_t t = total > 0 ? total : static_cast<std::uint64_t>(target->size);
                    on_progress(DownloadProgress{"downloading", received, t});
                }
                return true;
            },
            st);
        if (!dl) {
            out.close();
            std::filesystem::remove(part, ec);
            return std::unexpected(dl.error());
        }
    }

    if (on_progress) on_progress(DownloadProgress{"verifying", received, received});
    auto actual = core::crypto::sha256_file(part);
    if (!actual) {
        std::filesystem::remove(part, ec);
        return std::unexpected(actual.error());
    }
    const std::string actual_hex = core::crypto::to_hex(*actual);
    if (!core::crypto::ct_equal(actual_hex, *expected_sha)) {
        std::filesystem::remove(part, ec);
        return core::failf("SHA-256 mismatch for '{}' (expected {}, got {})", target->name,
                           *expected_sha, actual_hex);
    }

    if (!MoveFileExW(part.c_str(), dest.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        const DWORD err = GetLastError();
        std::filesystem::remove(part, ec);
        return core::failf("failed to finalize update file: {}", core::win32_error_message(err));
    }
    return dest;
}

core::Result<> apply_verified_update(const std::filesystem::path& verified_file, InstallMode mode) {
    if (mode == InstallMode::installer) {
        const std::wstring cmd =
            std::format(L"\"{}\" /SILENT /SP- /CLOSEAPPLICATIONS /RESTARTAPPLICATIONS /RELAUNCH",
                        verified_file.wstring());
        std::wstring mutable_cmd = cmd;
        STARTUPINFOW si{};
        si.cb = sizeof(si);
        PROCESS_INFORMATION pi{};
        if (!CreateProcessW(verified_file.c_str(), mutable_cmd.data(), nullptr, nullptr, FALSE,
                            CREATE_NEW_PROCESS_GROUP, nullptr, nullptr, &si, &pi)) {
            return core::failf("failed to launch installer: {}",
                               core::win32_error_message(GetLastError()));
        }
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        return {};
    }

    // Portable zip swap: extract into staging dir, rename running exe to .old, copy new exe, relaunch.
    const auto extract_dir = verified_file.parent_path() / L"extracted";
    std::error_code ec;
    std::filesystem::remove_all(extract_dir, ec);
    std::filesystem::create_directories(extract_dir, ec);

    const std::wstring ps_cmd = std::format(
        L"powershell.exe -NoLogo -NoProfile -NonInteractive -WindowStyle Hidden -Command "
        L"\"Expand-Archive -LiteralPath '{}' -DestinationPath '{}' -Force\"",
        verified_file.wstring(), extract_dir.wstring());
    std::wstring mutable_ps = ps_cmd;
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(nullptr, mutable_ps.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                        nullptr, nullptr, &si, &pi)) {
        return core::failf("failed to extract portable archive: {}",
                           core::win32_error_message(GetLastError()));
    }
    WaitForSingleObject(pi.hProcess, 60'000);
    DWORD exit_code = 1;
    GetExitCodeProcess(pi.hProcess, &exit_code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    if (exit_code != 0) return core::fail("portable zip extraction failed");

    const auto new_exe = extract_dir / L"nullex.exe";
    if (!std::filesystem::exists(new_exe, ec)) {
        return core::fail("update archive does not contain nullex.exe");
    }

    const auto self = core::exe_path();
    auto backup = self;
    backup += L".old";
    std::filesystem::remove(backup, ec);

    if (!MoveFileExW(self.c_str(), backup.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        return core::failf("cannot move running executable aside: {}",
                           core::win32_error_message(GetLastError()));
    }
    if (!MoveFileExW(new_exe.c_str(), self.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        const DWORD err = GetLastError();
        MoveFileExW(backup.c_str(), self.c_str(), MOVEFILE_REPLACE_EXISTING);
        return core::failf("cannot install updated executable: {}", core::win32_error_message(err));
    }

    std::wstring relaunch_cmd = std::format(L"\"{}\" --post-update", self.wstring());
    STARTUPINFOW rsi{};
    rsi.cb = sizeof(rsi);
    PROCESS_INFORMATION rpi{};
    if (CreateProcessW(self.c_str(), relaunch_cmd.data(), nullptr, nullptr, FALSE, 0, nullptr,
                       self.parent_path().c_str(), &rsi, &rpi)) {
        CloseHandle(rpi.hThread);
        CloseHandle(rpi.hProcess);
    }
    return {};
}

} // namespace nullex::update
