#pragma once

#include "core/util.hpp"

#include <filesystem>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>

namespace nullex::core {

// Per-user DPAPI-encrypted secret vault (Windows CryptProtectData).
// Stores SASL, NickServ, and server passwords encrypted at rest under %APPDATA%\Nullex\secrets.dpapi.
class SecretStore {
public:
    explicit SecretStore(std::filesystem::path file_path = {});

    [[nodiscard]] Result<> load();
    [[nodiscard]] Result<> save() const;

    void set(std::string_view key, std::string_view secret);
    void remove(std::string_view key);
    [[nodiscard]] std::optional<std::string> get(std::string_view key) const;
    [[nodiscard]] bool has(std::string_view key) const;

    [[nodiscard]] static Result<std::string> protect_dpapi(std::string_view plaintext);
    [[nodiscard]] static Result<std::string> unprotect_dpapi(std::string_view ciphertext);

private:
    std::filesystem::path path_;
    mutable std::mutex mutex_;
    std::map<std::string, std::string, std::less<>> entries_;
};

} // namespace nullex::core
