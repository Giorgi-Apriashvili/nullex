#include "net/iocp_transport.hpp"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <mswsock.h>
#include <mstcpip.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <deque>
#include <mutex>
#include <thread>
#include <vector>

namespace nullex::net {

namespace {

struct WinsockInit {
    WinsockInit() {
        WSADATA wsa{};
        WSAStartup(MAKEWORD(2, 2), &wsa);
    }
    ~WinsockInit() { WSACleanup(); }
};

void ensure_winsock() {
    static WinsockInit instance;
    (void)instance;
}

LPFN_CONNECTEX load_connect_ex(SOCKET s) {
    GUID guid = WSAID_CONNECTEX;
    LPFN_CONNECTEX fn = nullptr;
    DWORD bytes = 0;
    if (WSAIoctl(s, SIO_GET_EXTENSION_FUNCTION_POINTER, &guid, sizeof(guid), &fn, sizeof(fn),
                 &bytes, nullptr, nullptr) == 0) {
        return fn;
    }
    return nullptr;
}

struct ResolvedAddr {
    int family = AF_UNSPEC;
    int socktype = SOCK_STREAM;
    int protocol = IPPROTO_TCP;
    sockaddr_storage storage{};
    int len = 0;
};

core::Result<std::vector<ResolvedAddr>> resolve_host(const std::string& host, std::uint16_t port) {
    ADDRINFOW hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;

    const std::wstring whost = core::to_wide(host);
    const std::wstring wport = core::to_wide(std::to_string(port));
    PADDRINFOW res = nullptr;
    const int err = GetAddrInfoW(whost.c_str(), wport.c_str(), &hints, &res);
    if (err != 0 || !res) {
        return core::failf("DNS resolution failed for '{}:{}': {}", host, port,
                           core::win32_error_message(static_cast<std::uint32_t>(err)));
    }
    struct Guard {
        PADDRINFOW p;
        ~Guard() { FreeAddrInfoW(p); }
    } guard{res};

    std::vector<ResolvedAddr> out;
    for (PADDRINFOW cur = res; cur != nullptr; cur = cur->ai_next) {
        if (cur->ai_family != AF_INET && cur->ai_family != AF_INET6) continue;
        if (cur->ai_addrlen > sizeof(sockaddr_storage)) continue;
        ResolvedAddr ra;
        ra.family = cur->ai_family;
        ra.socktype = cur->ai_socktype;
        ra.protocol = cur->ai_protocol;
        std::memcpy(&ra.storage, cur->ai_addr, cur->ai_addrlen);
        ra.len = static_cast<int>(cur->ai_addrlen);
        out.push_back(ra);
    }
    if (out.empty()) return core::failf("no IPv4/IPv6 addresses found for '{}'", host);
    return out;
}

enum class OpKind { connect, recv, send };

struct IoOp : OVERLAPPED {
    OpKind kind = OpKind::recv;
    std::shared_ptr<IocpConnection::State> conn;
    std::vector<std::uint8_t> buf;
    WSABUF wsabuf{};

    IoOp(OpKind k, std::shared_ptr<IocpConnection::State> c, std::size_t buf_size = 0)
        : OVERLAPPED{}, kind(k), conn(std::move(c)), buf(buf_size) {}
};

constexpr ULONG_PTR stop_completion_key = 1;

} // namespace

struct IocpTransport::Impl {
    core::ThreadPool& dns_pool;
    HANDLE iocp = nullptr;
    std::atomic<bool> stopping{false};
    std::vector<std::jthread> workers;

    std::mutex conns_mutex;
    std::vector<std::weak_ptr<IocpConnection::State>> conns;

    Impl(core::ThreadPool& pool, std::size_t threads) : dns_pool(pool) {
        ensure_winsock();
        if (threads == 0) {
            const unsigned hw = std::thread::hardware_concurrency();
            threads = std::clamp<std::size_t>(hw == 0 ? 4 : hw / 2, 2, 8);
        }
        iocp = CreateIoCompletionPort(INVALID_HANDLE_VALUE, nullptr, 0,
                                      static_cast<DWORD>(threads));
        workers.reserve(threads);
        for (std::size_t i = 0; i < threads; ++i) {
            workers.emplace_back([this](std::stop_token) { worker_loop(); });
        }
    }

    ~Impl() { stop(); }

    void register_conn(const std::shared_ptr<IocpConnection::State>& c);
    void stop();
    void worker_loop();
};

struct IocpConnection::State : std::enable_shared_from_this<IocpConnection::State> {
    std::weak_ptr<IocpTransport::Impl> transport;
    ConnectOptions options;
    ConnectionCallbacks callbacks;

    mutable std::mutex mutex;
    SOCKET sock = INVALID_SOCKET;
    std::vector<ResolvedAddr> addrs;
    std::size_t next_addr = 0;
    std::unique_ptr<TlsSession> tls;
    bool tcp_connected = false;
    bool app_connected = false;
    bool send_in_flight = false;
    bool closed = false;
    bool close_notified = false;
    std::deque<std::vector<std::uint8_t>> raw_send_queue;
    std::deque<std::vector<std::uint8_t>> pending_plain_sends;

    State(std::weak_ptr<IocpTransport::Impl> tr, ConnectOptions opts, ConnectionCallbacks cbs)
        : transport(std::move(tr)), options(std::move(opts)), callbacks(std::move(cbs)) {}

    ~State() { close_socket_locked(); }

    void close_socket_locked() {
        if (sock != INVALID_SOCKET) {
            CancelIoEx(reinterpret_cast<HANDLE>(sock), nullptr);
            closesocket(sock);
            sock = INVALID_SOCKET;
        }
    }

    void fail_and_close(std::string reason) {
        std::function<void(std::string)> cb;
        {
            std::scoped_lock lock(mutex);
            if (closed && close_notified) return;
            closed = true;
            close_socket_locked();
            raw_send_queue.clear();
            pending_plain_sends.clear();
            if (!close_notified) {
                close_notified = true;
                cb = std::move(callbacks.on_closed);
                callbacks.on_connected = nullptr;
                callbacks.on_data = nullptr;
            }
        }
        if (cb) cb(std::move(reason));
    }

    void start_connect_attempt() {
        auto tr = transport.lock();
        if (!tr || tr->stopping.load(std::memory_order_acquire)) {
            fail_and_close("transport stopped");
            return;
        }

        for (;;) {
            std::scoped_lock lock(mutex);
            if (closed) return;
            if (next_addr >= addrs.size()) break;

            const ResolvedAddr target = addrs[next_addr++];
            close_socket_locked();

            SOCKET s = WSASocketW(target.family, target.socktype, target.protocol, nullptr, 0,
                                  WSA_FLAG_OVERLAPPED);
            if (s == INVALID_SOCKET) continue;

            const BOOL nodelay = TRUE;
            setsockopt(s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&nodelay),
                       sizeof(nodelay));

            tcp_keepalive ka{};
            ka.onoff = 1;
            ka.keepalivetime = 30000;
            ka.keepaliveinterval = 5000;
            DWORD bytes = 0;
            WSAIoctl(s, SIO_KEEPALIVE_VALS, &ka, sizeof(ka), nullptr, 0, &bytes, nullptr, nullptr);

            sockaddr_storage local{};
            int local_len = 0;
            if (target.family == AF_INET) {
                auto* sin = reinterpret_cast<sockaddr_in*>(&local);
                sin->sin_family = AF_INET;
                sin->sin_addr.s_addr = INADDR_ANY;
                sin->sin_port = 0;
                local_len = sizeof(sockaddr_in);
            } else {
                auto* sin6 = reinterpret_cast<sockaddr_in6*>(&local);
                sin6->sin6_family = AF_INET6;
                sin6->sin6_addr = in6addr_any;
                sin6->sin6_port = 0;
                local_len = sizeof(sockaddr_in6);
            }
            if (bind(s, reinterpret_cast<const sockaddr*>(&local), local_len) != 0) {
                closesocket(s);
                continue;
            }
            if (CreateIoCompletionPort(reinterpret_cast<HANDLE>(s), tr->iocp, 0, 0) == nullptr) {
                closesocket(s);
                continue;
            }
            LPFN_CONNECTEX connect_ex = load_connect_ex(s);
            if (!connect_ex) {
                closesocket(s);
                continue;
            }

            sock = s;
            auto* op = new IoOp(OpKind::connect, shared_from_this());
            DWORD sent = 0;
            const BOOL ok = connect_ex(s, reinterpret_cast<const sockaddr*>(&target.storage),
                                       target.len, nullptr, 0, &sent, op);
            if (!ok && WSAGetLastError() != ERROR_IO_PENDING) {
                delete op;
                close_socket_locked();
                continue;
            }
            return;
        }
        fail_and_close("unable to connect to any resolved address");
    }

    std::string post_recv_locked() {
        if (closed || sock == INVALID_SOCKET) return {};
        auto* op = new IoOp(OpKind::recv, shared_from_this(), 16384);
        op->wsabuf.buf = reinterpret_cast<CHAR*>(op->buf.data());
        op->wsabuf.len = static_cast<ULONG>(op->buf.size());
        DWORD flags = 0;
        const int rc = WSARecv(sock, &op->wsabuf, 1, nullptr, &flags, op, nullptr);
        if (rc == SOCKET_ERROR) {
            const int err = WSAGetLastError();
            if (err != WSA_IO_PENDING) {
                delete op;
                return core::win32_error_message(static_cast<std::uint32_t>(err));
            }
        }
        return {};
    }

    std::string flush_raw_send_locked() {
        if (closed || sock == INVALID_SOCKET || send_in_flight || raw_send_queue.empty()) return {};
        std::vector<std::uint8_t> merged = std::move(raw_send_queue.front());
        raw_send_queue.pop_front();
        while (!raw_send_queue.empty() && merged.size() + raw_send_queue.front().size() <= 65536) {
            auto& next = raw_send_queue.front();
            merged.insert(merged.end(), next.begin(), next.end());
            raw_send_queue.pop_front();
        }
        auto* op = new IoOp(OpKind::send, shared_from_this());
        op->buf = std::move(merged);
        op->wsabuf.buf = reinterpret_cast<CHAR*>(op->buf.data());
        op->wsabuf.len = static_cast<ULONG>(op->buf.size());
        send_in_flight = true;
        const int rc = WSASend(sock, &op->wsabuf, 1, nullptr, 0, op, nullptr);
        if (rc == SOCKET_ERROR) {
            const int err = WSAGetLastError();
            if (err != WSA_IO_PENDING) {
                send_in_flight = false;
                delete op;
                return core::win32_error_message(static_cast<std::uint32_t>(err));
            }
        }
        return {};
    }

    std::string queue_raw_locked(std::vector<std::uint8_t> bytes) {
        if (bytes.empty() || closed) return {};
        raw_send_queue.push_back(std::move(bytes));
        return flush_raw_send_locked();
    }

    void send_app_data(std::span<const std::uint8_t> data) {
        if (data.empty()) return;
        std::string err;
        {
            std::scoped_lock lock(mutex);
            if (closed) return;
            if (!app_connected) {
                pending_plain_sends.emplace_back(data.begin(), data.end());
                return;
            }
            if (tls) {
                if (auto r = tls->encrypt(data); !r) {
                    err = r.error();
                } else {
                    err = queue_raw_locked(tls->take_outgoing());
                }
            } else {
                err = queue_raw_locked(std::vector<std::uint8_t>(data.begin(), data.end()));
            }
        }
        if (!err.empty()) {
            // Dispatch asynchronously so send() never re-enters on_closed synchronously.
            if (auto tr = transport.lock()) {
                auto self = shared_from_this();
                tr->dns_pool.post([self = std::move(self), e = std::move(err)]() mutable {
                    self->fail_and_close(std::move(e));
                });
            }
        }
    }

    void flush_pending_plain_locked(std::string& out_err) {
        while (!pending_plain_sends.empty()) {
            auto chunk = std::move(pending_plain_sends.front());
            pending_plain_sends.pop_front();
            if (tls) {
                if (auto r = tls->encrypt(chunk); !r) {
                    out_err = r.error();
                    return;
                }
                queue_raw_locked(tls->take_outgoing());
            } else {
                queue_raw_locked(std::move(chunk));
            }
        }
    }

    void on_connect_done(DWORD err) {
        if (err != 0) {
            bool has_more = false;
            {
                std::scoped_lock lock(mutex);
                if (closed) return;
                has_more = next_addr < addrs.size();
            }
            if (has_more) {
                start_connect_attempt();
            } else {
                fail_and_close(core::win32_error_message(err));
            }
            return;
        }

        std::function<void(std::optional<TlsInfo>)> connected_cb;
        std::string tls_err;
        {
            std::scoped_lock lock(mutex);
            if (closed || sock == INVALID_SOCKET) return;
            setsockopt(sock, SOL_SOCKET, SO_UPDATE_CONNECT_CONTEXT, nullptr, 0);
            tcp_connected = true;

            if (options.use_tls) {
                TlsOptions topts = options.tls;
                if (topts.server_name.empty()) topts.server_name = options.host;
                tls = std::make_unique<TlsSession>(std::move(topts));
                if (auto r = tls->start(); !r) {
                    tls_err = r.error();
                } else {
                    queue_raw_locked(tls->take_outgoing());
                    post_recv_locked();
                }
            } else {
                app_connected = true;
                flush_pending_plain_locked(tls_err);
                post_recv_locked();
                connected_cb = callbacks.on_connected;
            }
        }
        if (!tls_err.empty()) {
            fail_and_close(std::move(tls_err));
            return;
        }
        if (connected_cb) connected_cb(std::nullopt);
    }

    void on_recv_done(DWORD err, DWORD bytes, std::vector<std::uint8_t> buf) {
        if (err != 0) {
            fail_and_close(err == ERROR_OPERATION_ABORTED ? std::string{} : core::win32_error_message(err));
            return;
        }
        if (bytes == 0) {
            fail_and_close({});
            return;
        }

        std::vector<std::uint8_t> app_bytes;
        std::function<void(std::optional<TlsInfo>)> connected_cb;
        std::optional<TlsInfo> tls_info;
        std::function<void(std::span<const std::uint8_t>)> data_cb;
        std::string err_msg;
        bool peer_shutdown = false;

        {
            std::scoped_lock lock(mutex);
            if (closed) return;
            data_cb = callbacks.on_data;

            if (tls) {
                const bool was_done = tls->handshake_complete();
                auto res = tls->feed_encrypted(std::span<const std::uint8_t>(buf.data(), bytes));
                queue_raw_locked(tls->take_outgoing());
                if (!res) {
                    err_msg = res.error();
                } else {
                    if (!was_done && tls->handshake_complete()) {
                        app_connected = true;
                        tls_info = tls->info();
                        connected_cb = callbacks.on_connected;
                        flush_pending_plain_locked(err_msg);
                    }
                    app_bytes = tls->take_decrypted();
                    if (!*res) peer_shutdown = true;
                }
            } else {
                app_bytes.assign(buf.begin(), buf.begin() + static_cast<std::ptrdiff_t>(bytes));
            }
        }

        if (!err_msg.empty()) {
            fail_and_close(std::move(err_msg));
            return;
        }
        if (connected_cb) connected_cb(std::move(tls_info));
        if (!app_bytes.empty() && data_cb) data_cb(app_bytes);
        if (peer_shutdown) {
            fail_and_close({});
            return;
        }

        std::string recv_err;
        {
            std::scoped_lock lock(mutex);
            recv_err = post_recv_locked();
        }
        if (!recv_err.empty()) fail_and_close(std::move(recv_err));
    }

    void on_send_done(DWORD err) {
        if (err != 0) {
            fail_and_close(err == ERROR_OPERATION_ABORTED ? std::string{} : core::win32_error_message(err));
            return;
        }
        std::string send_err;
        {
            std::scoped_lock lock(mutex);
            send_in_flight = false;
            send_err = flush_raw_send_locked();
        }
        if (!send_err.empty()) fail_and_close(std::move(send_err));
    }

    void request_close() {
        {
            std::scoped_lock lock(mutex);
            if (closed) return;
            if (tls && tls->handshake_complete() && sock != INVALID_SOCKET) {
                tls->initiate_shutdown();
                auto alert = tls->take_outgoing();
                if (!alert.empty()) {
                    ::send(sock, reinterpret_cast<const char*>(alert.data()),
                           static_cast<int>(alert.size()), 0);
                }
            }
        }
        fail_and_close({});
    }
};

void IocpTransport::Impl::register_conn(const std::shared_ptr<IocpConnection::State>& c) {
    std::scoped_lock lock(conns_mutex);
    std::erase_if(conns, [](const auto& w) { return w.expired(); });
    conns.push_back(c);
}

void IocpTransport::Impl::stop() {
    if (stopping.exchange(true, std::memory_order_acq_rel)) return;

    std::vector<std::shared_ptr<IocpConnection::State>> active;
    {
        std::scoped_lock lock(conns_mutex);
        for (const auto& w : conns) {
            if (auto s = w.lock()) active.push_back(std::move(s));
        }
        conns.clear();
    }
    for (auto& c : active) c->fail_and_close({});

    if (iocp != nullptr) {
        for (std::size_t i = 0; i < workers.size(); ++i) {
            PostQueuedCompletionStatus(iocp, 0, stop_completion_key, nullptr);
        }
    }
    workers.clear();
    if (iocp != nullptr) {
        CloseHandle(iocp);
        iocp = nullptr;
    }
}

void IocpTransport::Impl::worker_loop() {
    for (;;) {
        DWORD bytes = 0;
        ULONG_PTR key = 0;
        LPOVERLAPPED ov = nullptr;
        const BOOL ok = GetQueuedCompletionStatus(iocp, &bytes, &key, &ov, INFINITE);
        if (key == stop_completion_key && ov == nullptr) return;
        if (ov == nullptr) {
            if (stopping.load(std::memory_order_acquire)) return;
            continue;
        }

        std::unique_ptr<IoOp> op(static_cast<IoOp*>(ov));
        const DWORD err = ok ? 0 : GetLastError();
        switch (op->kind) {
        case OpKind::connect: op->conn->on_connect_done(err); break;
        case OpKind::recv: op->conn->on_recv_done(err, bytes, std::move(op->buf)); break;
        case OpKind::send: op->conn->on_send_done(err); break;
        }
    }
}

IocpConnection::IocpConnection(std::shared_ptr<State> state) : state_(std::move(state)) {}

IocpConnection::~IocpConnection() = default;

void IocpConnection::send(std::span<const std::uint8_t> data) {
    if (state_) state_->send_app_data(data);
}

void IocpConnection::send(std::string_view text) {
    send(std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(text.data()),
                                       text.size()));
}

void IocpConnection::close() {
    if (state_) state_->request_close();
}

bool IocpConnection::is_open() const {
    if (!state_) return false;
    std::scoped_lock lock(state_->mutex);
    return !state_->closed;
}

IocpTransport::IocpTransport(core::ThreadPool& dns_pool, std::size_t io_threads)
    : impl_(std::make_shared<Impl>(dns_pool, io_threads)) {}

IocpTransport::~IocpTransport() { stop(); }

std::shared_ptr<IocpConnection> IocpTransport::connect(ConnectOptions options,
                                                       ConnectionCallbacks callbacks) {
    auto state = std::make_shared<IocpConnection::State>(impl_, std::move(options),
                                                         std::move(callbacks));
    impl_->register_conn(state);

    impl_->dns_pool.post(
        [state] {
            auto addrs = resolve_host(state->options.host, state->options.port);
            if (!addrs) {
                state->fail_and_close(addrs.error());
                return;
            }
            {
                std::scoped_lock lock(state->mutex);
                if (state->closed) return;
                state->addrs = std::move(*addrs);
            }
            state->start_connect_attempt();
        },
        core::TaskPriority::high);

    return std::make_shared<IocpConnection>(std::move(state));
}

void IocpTransport::stop() {
    if (impl_) impl_->stop();
}

std::size_t IocpTransport::io_thread_count() const { return impl_ ? impl_->workers.size() : 0; }

} // namespace nullex::net
