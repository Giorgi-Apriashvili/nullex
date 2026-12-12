#include "core/crypto.hpp"

#include <windows.h>

#include <bcrypt.h>

#include <fstream>
#include <vector>

namespace nullex::core::crypto {

namespace {

struct AlgHandle {
    BCRYPT_ALG_HANDLE h = nullptr;
    ~AlgHandle() {
        if (h) BCryptCloseAlgorithmProvider(h, 0);
    }
};

struct HashHandle {
    BCRYPT_HASH_HANDLE h = nullptr;
    ~HashHandle() {
        if (h) BCryptDestroyHash(h);
    }
};

class Sha256Hasher {
public:
    Result<> init() {
        NTSTATUS st = BCryptOpenAlgorithmProvider(&alg_.h, BCRYPT_SHA256_ALGORITHM, nullptr, 0);
        if (st < 0) return failf("BCryptOpenAlgorithmProvider failed: 0x{:08x}", static_cast<unsigned>(st));

        DWORD obj_len = 0;
        DWORD got = 0;
        st = BCryptGetProperty(alg_.h, BCRYPT_OBJECT_LENGTH, reinterpret_cast<PUCHAR>(&obj_len),
                               sizeof(obj_len), &got, 0);
        if (st < 0) return fail("BCryptGetProperty(OBJECT_LENGTH) failed");

        obj_.resize(obj_len);
        st = BCryptCreateHash(alg_.h, &hash_.h, obj_.data(), obj_len, nullptr, 0, 0);
        if (st < 0) return fail("BCryptCreateHash failed");
        return {};
    }

    Result<> update(std::span<const std::uint8_t> data) {
        if (data.empty()) return {};
        const NTSTATUS st = BCryptHashData(hash_.h, const_cast<PUCHAR>(data.data()),
                                           static_cast<ULONG>(data.size()), 0);
        if (st < 0) return fail("BCryptHashData failed");
        return {};
    }

    Result<Sha256Digest> finish() {
        Sha256Digest out{};
        const NTSTATUS st =
            BCryptFinishHash(hash_.h, out.data(), static_cast<ULONG>(out.size()), 0);
        if (st < 0) return fail("BCryptFinishHash failed");
        return out;
    }

private:
    AlgHandle alg_;
    HashHandle hash_;
    std::vector<std::uint8_t> obj_;
};

} // namespace

Result<Sha256Digest> sha256(std::span<const std::uint8_t> data) {
    Sha256Hasher h;
    if (auto r = h.init(); !r) return std::unexpected(r.error());
    if (auto r = h.update(data); !r) return std::unexpected(r.error());
    return h.finish();
}

Result<Sha256Digest> sha256(std::string_view data) {
    return sha256(
        std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(data.data()),
                                      data.size()));
}

Result<Sha256Digest> sha256_file(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return failf("cannot open '{}' for hashing", to_utf8(path.wstring()));
    Sha256Hasher h;
    if (auto r = h.init(); !r) return std::unexpected(r.error());

    std::array<std::uint8_t, 65536> buf{};
    while (in) {
        in.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(buf.size()));
        const auto got = static_cast<std::size_t>(in.gcount());
        if (got > 0) {
            if (auto r = h.update(std::span<const std::uint8_t>(buf.data(), got)); !r) {
                return std::unexpected(r.error());
            }
        }
    }
    if (in.bad()) return failf("I/O error while hashing '{}'", to_utf8(path.wstring()));
    return h.finish();
}

std::string to_hex(std::span<const std::uint8_t> bytes) {
    static constexpr char hex[] = "0123456789abcdef";
    std::string out;
    out.reserve(bytes.size() * 2);
    for (std::uint8_t b : bytes) {
        out.push_back(hex[b >> 4]);
        out.push_back(hex[b & 0x0F]);
    }
    return out;
}

bool ct_equal(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    unsigned char diff = 0;
    for (std::size_t i = 0; i < a.size(); ++i) {
        diff |= static_cast<unsigned char>(a[i]) ^ static_cast<unsigned char>(b[i]);
    }
    return diff == 0;
}

} // namespace nullex::core::crypto
