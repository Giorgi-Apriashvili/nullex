#include <doctest/doctest.h>

#include "core/thread_pool.hpp"
#include "net/iocp_transport.hpp"

#include <winsock2.h>
#include <ws2tcpip.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <format>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

using namespace nullex::core;
using namespace nullex::net;

namespace {

class LoopbackEchoServer {
public:
    LoopbackEchoServer() {
        WSADATA wsa{};
        WSAStartup(MAKEWORD(2, 2), &wsa);
        listen_sock_ = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = 0;
        bind(listen_sock_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr));
        int len = sizeof(addr);
        getsockname(listen_sock_, reinterpret_cast<sockaddr*>(&addr), &len);
        port_ = ntohs(addr.sin_port);
        listen(listen_sock_, SOMAXCONN);

        accept_thread_ = std::jthread([this](std::stop_token st) {
            while (!st.stop_requested()) {
                SOCKET c = accept(listen_sock_, nullptr, nullptr);
                if (c == INVALID_SOCKET) break;
                client_threads_.emplace_back([c] {
                    char buf[4096];
                    for (;;) {
                        const int n = recv(c, buf, sizeof(buf), 0);
                        if (n <= 0) break;
                        int off = 0;
                        while (off < n) {
                            const int w = send(c, buf + off, n - off, 0);
                            if (w <= 0) break;
                            off += w;
                        }
                    }
                    closesocket(c);
                });
            }
        });
    }

    ~LoopbackEchoServer() {
        accept_thread_.request_stop();
        if (listen_sock_ != INVALID_SOCKET) closesocket(listen_sock_);
        accept_thread_ = std::jthread{};
        client_threads_.clear();
        WSACleanup();
    }

    [[nodiscard]] std::uint16_t port() const { return port_; }

private:
    SOCKET listen_sock_ = INVALID_SOCKET;
    std::uint16_t port_ = 0;
    std::jthread accept_thread_;
    std::vector<std::jthread> client_threads_;
};

} // namespace

TEST_CASE("IocpTransport parallel multi-client loopback throughput and ordering") {
    LoopbackEchoServer server;
    REQUIRE(server.port() != 0);

    ThreadPool pool(4);
    IocpTransport transport(pool, 4);
    CHECK(transport.io_thread_count() == 4);

    constexpr int client_count = 12;
    constexpr int lines_per_client = 80;

    std::mutex done_mu;
    std::condition_variable done_cv;
    std::atomic<int> completed{0};
    std::atomic<int> failures{0};

    struct ClientCtx {
        std::string expected;
        std::string received;
        std::shared_ptr<IocpConnection> conn;
    };
    std::vector<std::shared_ptr<ClientCtx>> clients;
    clients.reserve(client_count);

    for (int i = 0; i < client_count; ++i) {
        auto ctx = std::make_shared<ClientCtx>();
        for (int j = 0; j < lines_per_client; ++j) {
            ctx->expected += std::format("PRIVMSG #nullex :client={} seq={}\r\n", i, j);
        }

        ConnectOptions opts;
        opts.host = "127.0.0.1";
        opts.port = server.port();
        opts.use_tls = false;

        ConnectionCallbacks cbs;
        cbs.on_connected = [ctx](std::optional<TlsInfo>) {
            // Send in multiple chunks to exercise overlapped WSASend queueing.
            const std::size_t half = ctx->expected.size() / 2;
            ctx->conn->send(std::string_view(ctx->expected.data(), half));
            ctx->conn->send(std::string_view(ctx->expected.data() + half,
                                             ctx->expected.size() - half));
        };
        cbs.on_data = [ctx, &completed, &done_mu, &done_cv](std::span<const std::uint8_t> data) {
            ctx->received.append(reinterpret_cast<const char*>(data.data()), data.size());
            if (ctx->received.size() >= ctx->expected.size()) {
                ctx->conn->close();
                if (completed.fetch_add(1) + 1 == client_count) {
                    std::scoped_lock lock(done_mu);
                    done_cv.notify_all();
                }
            }
        };
        cbs.on_closed = [&failures](std::string reason) {
            if (!reason.empty()) failures.fetch_add(1);
        };

        ctx->conn = transport.connect(std::move(opts), std::move(cbs));
        clients.push_back(std::move(ctx));
    }

    {
        std::unique_lock lock(done_mu);
        const bool ok = done_cv.wait_for(lock, std::chrono::seconds(10),
                                         [&] { return completed.load() == client_count; });
        REQUIRE(ok);
    }

    CHECK(failures.load() == 0);
    for (const auto& ctx : clients) {
        CHECK(ctx->received == ctx->expected);
    }
    transport.stop();
}
