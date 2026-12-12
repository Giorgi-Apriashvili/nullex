#include "core/util.hpp"

#include <windows.h>

#include <shlobj.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <ctime>
#include <fstream>
#include <iterator>
#include <random>

namespace nullex::core {

std::wstring to_wide(std::string_view utf8) {
    if (utf8.empty()) return {};
    const int needed = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()),
                                           nullptr, 0);
    if (needed <= 0) return {};
    std::wstring out(static_cast<std::size_t>(needed), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), out.data(), needed);
    return out;
}

std::string to_utf8(std::wstring_view wide) {
    if (wide.empty()) return {};
    const int needed = WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()),
                                           nullptr, 0, nullptr, nullptr);
    if (needed <= 0) return {};
    std::string out(static_cast<std::size_t>(needed), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), out.data(), needed,
                        nullptr, nullptr);
    return out;
}

bool is_valid_utf8(std::string_view s) {
    std::size_t i = 0;
    const std::size_t n = s.size();
    while (i < n) {
        const auto c0 = static_cast<unsigned char>(s[i]);
        if (c0 < 0x80) {
            ++i;
            continue;
        }
        if (c0 >= 0xC2 && c0 <= 0xDF) {
            if (i + 1 >= n) return false;
            const auto c1 = static_cast<unsigned char>(s[i + 1]);
            if ((c1 & 0xC0) != 0x80) return false;
            i += 2;
        } else if (c0 >= 0xE0 && c0 <= 0xEF) {
            if (i + 2 >= n) return false;
            const auto c1 = static_cast<unsigned char>(s[i + 1]);
            const auto c2 = static_cast<unsigned char>(s[i + 2]);
            if ((c1 & 0xC0) != 0x80 || (c2 & 0xC0) != 0x80) return false;
            if (c0 == 0xE0 && c1 < 0xA0) return false; // overlong
            if (c0 == 0xED && c1 >= 0xA0) return false; // UTF-16 surrogate
            i += 3;
        } else if (c0 >= 0xF0 && c0 <= 0xF4) {
            if (i + 3 >= n) return false;
            const auto c1 = static_cast<unsigned char>(s[i + 1]);
            const auto c2 = static_cast<unsigned char>(s[i + 2]);
            const auto c3 = static_cast<unsigned char>(s[i + 3]);
            if ((c1 & 0xC0) != 0x80 || (c2 & 0xC0) != 0x80 || (c3 & 0xC0) != 0x80) return false;
            if (c0 == 0xF0 && c1 < 0x90) return false; // overlong
            if (c0 == 0xF4 && c1 > 0x8F) return false; // > U+10FFFF
            i += 4;
        } else {
            return false;
        }
    }
    return true;
}

std::uint32_t codepage_from_name(std::string_view name) {
    if (iequals_ascii(name, "cp437")) return 437;
    if (iequals_ascii(name, "windows-1251") || iequals_ascii(name, "cp1251")) return 1251;
    if (iequals_ascii(name, "windows-1250") || iequals_ascii(name, "cp1250")) return 1250;
    if (iequals_ascii(name, "windows-1253") || iequals_ascii(name, "cp1253")) return 1253;
    if (iequals_ascii(name, "windows-1254") || iequals_ascii(name, "cp1254")) return 1254;
    if (iequals_ascii(name, "iso-8859-1") || iequals_ascii(name, "latin1")) return 28591;
    if (iequals_ascii(name, "shift-jis") || iequals_ascii(name, "cp932")) return 932;
    if (iequals_ascii(name, "utf-8") || iequals_ascii(name, "utf8")) return CP_UTF8;
    return 1252; // Windows-1252 (superset of ISO-8859-1)
}

std::string decode_irc_encoding(std::string_view raw, std::uint32_t fallback_codepage) {
    if (raw.empty() || is_valid_utf8(raw)) return std::string(raw);
    const UINT cp = fallback_codepage == 0 ? 1252u : fallback_codepage;
    const int needed = MultiByteToWideChar(cp, 0, raw.data(), static_cast<int>(raw.size()),
                                           nullptr, 0);
    if (needed <= 0) return std::string(raw);
    std::wstring wide(static_cast<std::size_t>(needed), L'\0');
    MultiByteToWideChar(cp, 0, raw.data(), static_cast<int>(raw.size()), wide.data(), needed);
    return to_utf8(wide);
}

std::string_view trim(std::string_view s) {
    while (!s.empty() &&
           (s.front() == ' ' || s.front() == '\t' || s.front() == '\r' || s.front() == '\n')) {
        s.remove_prefix(1);
    }
    while (!s.empty() &&
           (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n')) {
        s.remove_suffix(1);
    }
    return s;
}

std::vector<std::string_view> split(std::string_view s, char delim) {
    std::vector<std::string_view> parts;
    std::size_t start = 0;
    while (start <= s.size()) {
        const std::size_t pos = s.find(delim, start);
        if (pos == std::string_view::npos) {
            parts.push_back(s.substr(start));
            break;
        }
        parts.push_back(s.substr(start, pos - start));
        start = pos + 1;
    }
    return parts;
}

std::string to_lower_ascii(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        out.push_back(c);
    }
    return out;
}

bool iequals_ascii(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        char ca = a[i];
        char cb = b[i];
        if (ca >= 'A' && ca <= 'Z') ca = static_cast<char>(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z') cb = static_cast<char>(cb - 'A' + 'a');
        if (ca != cb) return false;
    }
    return true;
}

std::string base64_encode(std::span<const std::uint8_t> data) {
    static constexpr char table[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(((data.size() + 2) / 3) * 4);
    std::size_t i = 0;
    while (i + 3 <= data.size()) {
        const std::uint32_t v = (static_cast<std::uint32_t>(data[i]) << 16) |
                                (static_cast<std::uint32_t>(data[i + 1]) << 8) |
                                static_cast<std::uint32_t>(data[i + 2]);
        out.push_back(table[(v >> 18) & 0x3F]);
        out.push_back(table[(v >> 12) & 0x3F]);
        out.push_back(table[(v >> 6) & 0x3F]);
        out.push_back(table[v & 0x3F]);
        i += 3;
    }
    const std::size_t rem = data.size() - i;
    if (rem == 1) {
        const std::uint32_t v = static_cast<std::uint32_t>(data[i]) << 16;
        out.push_back(table[(v >> 18) & 0x3F]);
        out.push_back(table[(v >> 12) & 0x3F]);
        out.push_back('=');
        out.push_back('=');
    } else if (rem == 2) {
        const std::uint32_t v = (static_cast<std::uint32_t>(data[i]) << 16) |
                                (static_cast<std::uint32_t>(data[i + 1]) << 8);
        out.push_back(table[(v >> 18) & 0x3F]);
        out.push_back(table[(v >> 12) & 0x3F]);
        out.push_back(table[(v >> 6) & 0x3F]);
        out.push_back('=');
    }
    return out;
}

std::string base64_encode(std::string_view text) {
    return base64_encode(
        std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(text.data()),
                                      text.size()));
}

std::optional<std::vector<std::uint8_t>> base64_decode(std::string_view encoded) {
    auto decode_char = [](char c) -> int {
        if (c >= 'A' && c <= 'Z') return c - 'A';
        if (c >= 'a' && c <= 'z') return c - 'a' + 26;
        if (c >= '0' && c <= '9') return c - '0' + 52;
        if (c == '+') return 62;
        if (c == '/') return 63;
        return -1;
    };
    encoded = trim(encoded);
    if (encoded.empty()) return std::vector<std::uint8_t>{};
    if (encoded.size() % 4 != 0) return std::nullopt;

    std::vector<std::uint8_t> out;
    out.reserve((encoded.size() / 4) * 3);
    for (std::size_t i = 0; i < encoded.size(); i += 4) {
        const int a = decode_char(encoded[i]);
        const int b = decode_char(encoded[i + 1]);
        const bool pad_c = encoded[i + 2] == '=';
        const bool pad_d = encoded[i + 3] == '=';
        if (a < 0 || b < 0 || (pad_c && !pad_d)) return std::nullopt;
        if ((pad_c || pad_d) && i + 4 != encoded.size()) return std::nullopt;
        const int c = pad_c ? 0 : decode_char(encoded[i + 2]);
        const int d = pad_d ? 0 : decode_char(encoded[i + 3]);
        if ((!pad_c && c < 0) || (!pad_d && d < 0)) return std::nullopt;

        const std::uint32_t v = (static_cast<std::uint32_t>(a) << 18) |
                                (static_cast<std::uint32_t>(b) << 12) |
                                (static_cast<std::uint32_t>(c) << 6) |
                                static_cast<std::uint32_t>(d);
        out.push_back(static_cast<std::uint8_t>((v >> 16) & 0xFF));
        if (!pad_c) out.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFF));
        if (!pad_d) out.push_back(static_cast<std::uint8_t>(v & 0xFF));
    }
    return out;
}

std::int64_t now_epoch_ms() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}

std::string format_iso8601_utc(std::int64_t epoch_ms) {
    const std::time_t secs = static_cast<std::time_t>(epoch_ms / 1000);
    int ms = static_cast<int>(epoch_ms % 1000);
    if (ms < 0) ms += 1000;
    std::tm utc{};
    gmtime_s(&utc, &secs);
    return std::format("{:04d}-{:02d}-{:02d}T{:02d}:{:02d}:{:02d}.{:03d}Z", utc.tm_year + 1900,
                       utc.tm_mon + 1, utc.tm_mday, utc.tm_hour, utc.tm_min, utc.tm_sec, ms);
}

std::optional<std::int64_t> parse_iso8601_utc(std::string_view text) {
    // Expects YYYY-MM-DDTHH:MM:SS[.fff]Z
    if (text.size() < 20 || text[4] != '-' || text[7] != '-' || (text[10] != 'T' && text[10] != ' ') ||
        text[13] != ':' || text[16] != ':') {
        return std::nullopt;
    }
    auto parse_int = [](std::string_view s) -> std::optional<int> {
        int v = 0;
        const auto [p, ec] = std::from_chars(s.data(), s.data() + s.size(), v);
        if (ec != std::errc{} || p != s.data() + s.size()) return std::nullopt;
        return v;
    };
    const auto year = parse_int(text.substr(0, 4));
    const auto mon = parse_int(text.substr(5, 2));
    const auto day = parse_int(text.substr(8, 2));
    const auto hour = parse_int(text.substr(11, 2));
    const auto min = parse_int(text.substr(14, 2));
    const auto sec = parse_int(text.substr(17, 2));
    if (!year || !mon || !day || !hour || !min || !sec) return std::nullopt;

    int ms = 0;
    std::size_t idx = 19;
    if (idx < text.size() && text[idx] == '.') {
        ++idx;
        std::size_t frac_end = idx;
        while (frac_end < text.size() && text[frac_end] >= '0' && text[frac_end] <= '9') {
            ++frac_end;
        }
        std::string_view frac = text.substr(idx, frac_end - idx);
        int scale = 100;
        for (std::size_t i = 0; i < frac.size() && scale > 0; ++i) {
            ms += (frac[i] - '0') * scale;
            scale /= 10;
        }
        idx = frac_end;
    }
    if (idx >= text.size() || (text[idx] != 'Z' && text[idx] != 'z')) return std::nullopt;

    std::tm utc{};
    utc.tm_year = *year - 1900;
    utc.tm_mon = *mon - 1;
    utc.tm_mday = *day;
    utc.tm_hour = *hour;
    utc.tm_min = *min;
    utc.tm_sec = *sec;
    const std::time_t secs = _mkgmtime(&utc);
    if (secs == static_cast<std::time_t>(-1)) return std::nullopt;
    return static_cast<std::int64_t>(secs) * 1000 + ms;
}

std::string format_local_hhmmss(std::int64_t epoch_ms) {
    const std::time_t secs = static_cast<std::time_t>(epoch_ms / 1000);
    std::tm local{};
    localtime_s(&local, &secs);
    return std::format("{:02d}:{:02d}:{:02d}", local.tm_hour, local.tm_min, local.tm_sec);
}

std::optional<std::string> getenv_utf8(std::string_view name) {
    const std::wstring wname = to_wide(name);
    const DWORD needed = GetEnvironmentVariableW(wname.c_str(), nullptr, 0);
    if (needed == 0) return std::nullopt;
    std::wstring buf(needed, L'\0');
    const DWORD got = GetEnvironmentVariableW(wname.c_str(), buf.data(), needed);
    if (got == 0 || got >= needed) return std::nullopt;
    buf.resize(got);
    return to_utf8(buf);
}

namespace {

std::filesystem::path known_folder_or_env(REFKNOWNFOLDERID id, std::string_view env_var) {
    if (const auto custom = getenv_utf8("NULLEX_DATA_DIR"); custom && !custom->empty()) {
        return std::filesystem::path(to_wide(*custom));
    }
    PWSTR raw = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(id, KF_FLAG_CREATE, nullptr, &raw)) && raw != nullptr) {
        std::filesystem::path p(raw);
        CoTaskMemFree(raw);
        return p / L"Nullex";
    }
    if (const auto env = getenv_utf8(env_var); env && !env->empty()) {
        return std::filesystem::path(to_wide(*env)) / L"Nullex";
    }
    return std::filesystem::current_path() / L".nullex";
}

} // namespace

std::filesystem::path app_data_dir() { return known_folder_or_env(FOLDERID_RoamingAppData, "APPDATA"); }

std::filesystem::path local_app_data_dir() {
    return known_folder_or_env(FOLDERID_LocalAppData, "LOCALAPPDATA");
}

std::filesystem::path exe_path() {
    std::wstring buf(260, L'\0');
    for (;;) {
        const DWORD len = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
        if (len == 0) return {};
        if (len < buf.size() - 1) {
            buf.resize(len);
            return std::filesystem::path(buf);
        }
        buf.resize(buf.size() * 2);
    }
}

std::filesystem::path exe_dir() { return exe_path().parent_path(); }

Result<std::string> read_file(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return failf("failed to open '{}' for reading", to_utf8(path.wstring()));
    std::string data((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (in.bad()) return failf("failed to read '{}'", to_utf8(path.wstring()));
    return data;
}

Result<> write_file_atomic(const std::filesystem::path& path, std::string_view data) {
    std::error_code ec;
    if (path.has_parent_path()) {
        std::filesystem::create_directories(path.parent_path(), ec);
        if (ec) {
            return failf("failed to create directory '{}': {}",
                         to_utf8(path.parent_path().wstring()), ec.message());
        }
    }

    static thread_local std::mt19937_64 rng{std::random_device{}()};
    const auto suffix = std::format(L".tmp.{}.{:016x}", GetCurrentProcessId(), rng());
    auto tmp_path = path;
    tmp_path += suffix;

    {
        std::ofstream out(tmp_path, std::ios::binary | std::ios::trunc);
        if (!out) return failf("failed to create temp file '{}'", to_utf8(tmp_path.wstring()));
        if (!data.empty()) {
            out.write(data.data(), static_cast<std::streamsize>(data.size()));
        }
        out.flush();
        if (!out.good()) {
            out.close();
            std::filesystem::remove(tmp_path, ec);
            return failf("failed to write temp file '{}'", to_utf8(tmp_path.wstring()));
        }
    }

    if (!MoveFileExW(tmp_path.c_str(), path.c_str(),
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        const DWORD err = GetLastError();
        std::filesystem::remove(tmp_path, ec);
        return failf("failed to commit '{}': {}", to_utf8(path.wstring()), win32_error_message(err));
    }
    return {};
}

std::string win32_error_message(std::uint32_t code) {
    LPWSTR raw = nullptr;
    const DWORD flags = FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
                        FORMAT_MESSAGE_IGNORE_INSERTS;
    const DWORD len = FormatMessageW(flags, nullptr, code, MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
                                     reinterpret_cast<LPWSTR>(&raw), 0, nullptr);
    if (len == 0 || raw == nullptr) return std::format("Win32 error {}", code);
    std::string msg = std::string(trim(to_utf8(std::wstring_view(raw, len))));
    LocalFree(raw);
    return msg;
}

namespace {

constexpr const wchar_t* run_reg_subkey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr const wchar_t* approved_reg_subkey =
    L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\Run";

void clear_startup_approved(const std::wstring& name) {
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, approved_reg_subkey, 0, KEY_SET_VALUE, &key) == ERROR_SUCCESS) {
        (void)RegDeleteValueW(key, name.c_str());
        RegCloseKey(key);
    }
}

} // namespace

bool is_autostart_enabled(std::wstring_view value_name) {
    const std::wstring name(value_name);
    DWORD bytes = 0;
    const LONG rc = RegGetValueW(HKEY_CURRENT_USER, run_reg_subkey, name.c_str(), RRF_RT_REG_SZ,
                                 nullptr, nullptr, &bytes);
    if (rc != ERROR_SUCCESS || bytes <= sizeof(wchar_t)) return false;

    // Respect Windows Task Manager / Settings "Startup Apps" disabled override if present.
    BYTE approved[16]{};
    DWORD approved_len = sizeof(approved);
    if (RegGetValueW(HKEY_CURRENT_USER, approved_reg_subkey, name.c_str(), RRF_RT_REG_BINARY,
                     nullptr, approved, &approved_len) == ERROR_SUCCESS &&
        approved_len >= 1 && (approved[0] & 0x01) != 0) {
        return false;
    }
    return true;
}

Result<> set_autostart_enabled(bool enabled, std::wstring_view value_name,
                               const std::filesystem::path& exe_override) {
    const std::wstring name(value_name);
    HKEY key = nullptr;
    if (enabled) {
        const auto target = exe_override.empty() ? exe_path() : exe_override;
        if (target.empty()) return fail("cannot locate nullex executable path");
        const std::wstring cmd = L"\"" + target.wstring() + L"\"";

        const LONG open_rc = RegCreateKeyExW(HKEY_CURRENT_USER, run_reg_subkey, 0, nullptr, 0,
                                             KEY_SET_VALUE, nullptr, &key, nullptr);
        if (open_rc != ERROR_SUCCESS) {
            return failf("failed to open startup registry key: {}",
                         win32_error_message(static_cast<std::uint32_t>(open_rc)));
        }
        const DWORD cb = static_cast<DWORD>((cmd.size() + 1) * sizeof(wchar_t));
        const LONG set_rc = RegSetValueExW(key, name.c_str(), 0, REG_SZ,
                                           reinterpret_cast<const BYTE*>(cmd.c_str()), cb);
        RegCloseKey(key);
        if (set_rc != ERROR_SUCCESS) {
            return failf("failed to enable Start with Windows: {}",
                         win32_error_message(static_cast<std::uint32_t>(set_rc)));
        }
        clear_startup_approved(name);
        return {};
    }

    const LONG open_rc = RegOpenKeyExW(HKEY_CURRENT_USER, run_reg_subkey, 0, KEY_SET_VALUE, &key);
    if (open_rc == ERROR_FILE_NOT_FOUND) {
        clear_startup_approved(name);
        return {};
    }
    if (open_rc != ERROR_SUCCESS) {
        return failf("failed to open startup registry key: {}",
                     win32_error_message(static_cast<std::uint32_t>(open_rc)));
    }
    const LONG del_rc = RegDeleteValueW(key, name.c_str());
    RegCloseKey(key);
    if (del_rc != ERROR_SUCCESS && del_rc != ERROR_FILE_NOT_FOUND) {
        return failf("failed to disable Start with Windows: {}",
                     win32_error_message(static_cast<std::uint32_t>(del_rc)));
    }
    clear_startup_approved(name);
    return {};
}

} // namespace nullex::core
