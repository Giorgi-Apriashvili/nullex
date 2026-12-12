#pragma once

#include "core/thread_pool.hpp"
#include "core/util.hpp"
#include "net/tls_session.hpp"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>

namespace nullex::net {

struct ConnectOptions {
    std::string host;
    std::uint16_t port = 6697;
    bool use_tls = true;
    TlsOptions tls;
};

struct ConnectionCallbacks {
    // Called once TCP (and TLS handshake, if enabled) completes.
    std::function<void(std::optional<TlsInfo>)> on_connected;
    // Called with decrypted application bytes (strictly ordered per connection).
    std::function<void(std::span<const std::uint8_t>)> on_data;
    // Called once when the connection closes or fails. Empty reason means clean close.
    std::function<void(std::string reason)> on_closed;
};

class IocpConnection {
public:
    struct State;

    explicit IocpConnection(std::shared_ptr<State> state);
    ~IocpConnection();

    IocpConnection(const IocpConnection&) = delete;
    IocpConnection& operator=(const IocpConnection&) = delete;
    IocpConnection(IocpConnection&&) noexcept = default;
    IocpConnection& operator=(IocpConnection&&) noexcept = default;

    // Queues plaintext (or encrypted if TLS is enabled) bytes for overlapped WSASend.
    void send(std::span<const std::uint8_t> data);
    void send(std::string_view text);

    // Gracefully closes the connection (sending TLS close_notify if active).
    void close();

    [[nodiscard]] bool is_open() const;

private:
    std::shared_ptr<State> state_;
};

// Parallel asynchronous TCP + Schannel TLS engine backed by Windows I/O Completion Ports (IOCP).
class IocpTransport {
public:
    explicit IocpTransport(core::ThreadPool& dns_pool, std::size_t io_threads = 0);
    ~IocpTransport();

    IocpTransport(const IocpTransport&) = delete;
    IocpTransport& operator=(const IocpTransport&) = delete;

    [[nodiscard]] std::shared_ptr<IocpConnection> connect(ConnectOptions options,
                                                          ConnectionCallbacks callbacks);

    void stop();
    [[nodiscard]] std::size_t io_thread_count() const;

private:
    friend struct IocpConnection::State;
    struct Impl;
    std::shared_ptr<Impl> impl_;
};

} // namespace nullex::net
