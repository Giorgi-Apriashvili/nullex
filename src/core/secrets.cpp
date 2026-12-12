#include "core/secrets.hpp"

#include "core/json.hpp"

#include <windows.h>

#include <dpapi.h>

#include <cstring>

namespace nullex::core {

namespace {

constexpr std::string_view dpapi_entropy = "Nullex.SecretVault.v1";

} // namespace

SecretStore::SecretStore(std::filesystem::path file_path)
    : path_(file_path.empty() ? app_data_dir() / L"secrets.dpapi" : std::move(file_path)) {}

Result<std::string> SecretStore::protect_dpapi(std::string_view plaintext) {
    DATA_BLOB in{};
    in.pbData = reinterpret_cast<BYTE*>(const_cast<char*>(plaintext.data()));
    in.cbData = static_cast<DWORD>(plaintext.size());

    DATA_BLOB entropy{};
    entropy.pbData = reinterpret_cast<BYTE*>(const_cast<char*>(dpapi_entropy.data()));
    entropy.cbData = static_cast<DWORD>(dpapi_entropy.size());

    DATA_BLOB out{};
    if (!CryptProtectData(&in, L"Nullex Secrets", &entropy, nullptr, nullptr,
                          CRYPTPROTECT_UI_FORBIDDEN, &out)) {
        return failf("CryptProtectData failed: {}", win32_error_message(GetLastError()));
    }
    std::string cipher(reinterpret_cast<const char*>(out.pbData), out.cbData);
    SecureZeroMemory(out.pbData, out.cbData);
    LocalFree(out.pbData);
    return cipher;
}

Result<std::string> SecretStore::unprotect_dpapi(std::string_view ciphertext) {
    DATA_BLOB in{};
    in.pbData = reinterpret_cast<BYTE*>(const_cast<char*>(ciphertext.data()));
    in.cbData = static_cast<DWORD>(ciphertext.size());

    DATA_BLOB entropy{};
    entropy.pbData = reinterpret_cast<BYTE*>(const_cast<char*>(dpapi_entropy.data()));
    entropy.cbData = static_cast<DWORD>(dpapi_entropy.size());

    DATA_BLOB out{};
    if (!CryptUnprotectData(&in, nullptr, &entropy, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN,
                            &out)) {
        return failf("CryptUnprotectData failed: {}", win32_error_message(GetLastError()));
    }
    std::string plain(reinterpret_cast<const char*>(out.pbData), out.cbData);
    SecureZeroMemory(out.pbData, out.cbData);
    LocalFree(out.pbData);
    return plain;
}

Result<> SecretStore::load() {
    std::scoped_lock lock(mutex_);
    entries_.clear();
    std::error_code ec;
    if (!std::filesystem::exists(path_, ec)) return {};

    auto raw = read_file(path_);
    if (!raw) return std::unexpected(raw.error());
    if (raw->empty()) return {};

    auto plain = unprotect_dpapi(*raw);
    if (!plain) return std::unexpected(plain.error());

    auto doc = json::parse(*plain);
    SecureZeroMemory(plain->data(), plain->size());
    if (!doc) return std::unexpected(doc.error());
    if (doc->kind != json::Value::Kind::object_v) return fail("corrupt secrets vault");

    for (const auto& [k, v] : doc->object_val) {
        if (v.kind == json::Value::Kind::string_v) entries_[k] = v.string_val;
    }
    return {};
}

Result<> SecretStore::save() const {
    std::string serialized;
    {
        std::scoped_lock lock(mutex_);
        json::Value obj = json::Value::object();
        for (const auto& [k, v] : entries_) obj.set(k, json::Value::string(v));
        serialized = json::stringify(obj);
    }
    auto cipher = protect_dpapi(serialized);
    SecureZeroMemory(serialized.data(), serialized.size());
    if (!cipher) return std::unexpected(cipher.error());
    return write_file_atomic(path_, *cipher);
}

void SecretStore::set(std::string_view key, std::string_view secret) {
    std::scoped_lock lock(mutex_);
    if (secret.empty()) {
        if (const auto it = entries_.find(key); it != entries_.end()) entries_.erase(it);
    } else {
        entries_.insert_or_assign(std::string(key), std::string(secret));
    }
}

void SecretStore::remove(std::string_view key) {
    std::scoped_lock lock(mutex_);
    if (const auto it = entries_.find(key); it != entries_.end()) entries_.erase(it);
}

std::optional<std::string> SecretStore::get(std::string_view key) const {
    std::scoped_lock lock(mutex_);
    const auto it = entries_.find(key);
    if (it == entries_.end()) return std::nullopt;
    return it->second;
}

bool SecretStore::has(std::string_view key) const {
    std::scoped_lock lock(mutex_);
    return entries_.find(key) != entries_.end();
}

} // namespace nullex::core
