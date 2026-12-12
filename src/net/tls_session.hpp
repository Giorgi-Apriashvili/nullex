#pragma once

#include "core/util.hpp"

#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace nullex::net {

struct TlsOptions {
    std::string server_name;
    bool verify_peer = true;
    std::string pin_sha256;            // optional lowercase hex SHA-256 of leaf DER cert
    std::string client_cert_thumbprint; // optional cert thumbprint in CurrentUser\MY for CertFP
};

struct TlsInfo {
    std::string protocol;          // e.g. "TLS 1.3", "TLS 1.2"
    std::string cipher_info;       // e.g. "AES-256"
    std::string peer_sha256;       // lowercase hex SHA-256 of server leaf cert
    bool verified = false;
};

// Non-blocking memory-buffer TLS 1.2/1.3 client backed by Windows 11 Schannel (SSPI).
// Designed to plug directly into asynchronous IOCP socket I/O with zero blocking syscalls.
class TlsSession {
public:
    explicit TlsSession(TlsOptions options);
    ~TlsSession();

    TlsSession(const TlsSession&) = delete;
    TlsSession& operator=(const TlsSession&) = delete;

    // Initiates the TLS ClientHello. Call take_outgoing() afterward to transmit handshake bytes.
    [[nodiscard]] core::Result<> start();

    // Feeds encrypted bytes read from the socket. Advances handshake or decrypts application data.
    // Returns false when the peer sent a clean TLS close_notify.
    [[nodiscard]] core::Result<bool> feed_encrypted(std::span<const std::uint8_t> data);

    // Encrypts application plaintext into TLS records appended to the outgoing buffer.
    [[nodiscard]] core::Result<> encrypt(std::span<const std::uint8_t> plaintext);

    // Produces a TLS close_notify alert into the outgoing buffer.
    void initiate_shutdown();

    [[nodiscard]] std::vector<std::uint8_t> take_outgoing();
    [[nodiscard]] std::vector<std::uint8_t> take_decrypted();

    [[nodiscard]] bool handshake_complete() const;
    [[nodiscard]] const TlsInfo& info() const;

    [[nodiscard]] static std::string normalize_fingerprint(std::string_view fp);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace nullex::net
