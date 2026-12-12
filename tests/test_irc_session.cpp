#include <doctest/doctest.h>

#include "irc/manager.hpp"

#include <winsock2.h>
#include <ws2tcpip.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <format>
#include <mutex>
#include <string>
#include <thread>

using namespace nullex::core;
using namespace nullex::irc;

namespace {

// Minimal loopback IRCv3 test server supporting CAP LS 302, SASL PLAIN, JOIN, NAMES, PRIVMSG, PING.
class MiniIrcServer {
public:
    explicit MiniIrcServer(std::string expected_sasl_b64)
        : expected_sasl_(std::move(expected_sasl_b64)) {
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
        listen(listen_sock_, 4);

        thread_ = std::jthread([this](std::stop_token st) {
            while (!st.stop_requested()) {
                SOCKET c = accept(listen_sock_, nullptr, nullptr);
                if (c == INVALID_SOCKET) break;
                serve_client(c);
                closesocket(c);
            }
        });
    }

    ~MiniIrcServer() {
        thread_.request_stop();
        if (listen_sock_ != INVALID_SOCKET) closesocket(listen_sock_);
        thread_ = std::jthread{};
        WSACleanup();
    }

    [[nodiscard]] std::uint16_t port() const { return port_; }
    [[nodiscard]] bool sasl_ok() const { return sasl_ok_.load(); }
    [[nodiscard]] int privmsg_received() const { return privmsgs_.load(); }

private:
    static void send_line(SOCKET s, std::string_view line) {
        std::string out(line);
        out += "\r\n";
        ::send(s, out.data(), static_cast<int>(out.size()), 0);
    }

    void serve_client(SOCKET c) {
        LineFramer framer;
        std::string nick = "guest";
        bool cap_open = false;
        bool registered = false;
        char buf[4096];

        for (;;) {
            const int n = recv(c, buf, sizeof(buf), 0);
            if (n <= 0) break;
            for (const auto& line : framer.feed(std::string_view(buf, static_cast<std::size_t>(n)))) {
                auto msg = parse_line(line);
                if (!msg) continue;

                if (msg->command == "CAP") {
                    const auto sub = msg->param(1).empty() ? msg->param(0) : msg->param(0);
                    if (sub == "LS") {
                        cap_open = true;
                        send_line(c, ":mini.irc CAP * LS :sasl=PLAIN server-time message-tags multi-prefix echo-message");
                    } else if (sub == "REQ") {
                        send_line(c, std::format(":mini.irc CAP * ACK :{}", msg->trailing()));
                    } else if (sub == "END") {
                        cap_open = false;
                        if (!registered) {
                            registered = true;
                            send_welcome(c, nick);
                        }
                    }
                } else if (msg->command == "AUTHENTICATE") {
                    if (msg->param(0) == "PLAIN") {
                        send_line(c, "AUTHENTICATE +");
                    } else if (msg->param(0) == expected_sasl_) {
                        sasl_ok_.store(true);
                        send_line(c, std::format(":mini.irc 903 {} :SASL authentication successful", nick));
                    } else {
                        send_line(c, std::format(":mini.irc 904 {} :SASL authentication failed", nick));
                    }
                } else if (msg->command == "NICK") {
                    nick = std::string(msg->param(0));
                } else if (msg->command == "USER") {
                    if (!cap_open && !registered) {
                        registered = true;
                        send_welcome(c, nick);
                    }
                } else if (msg->command == "JOIN") {
                    const std::string chan(msg->param(0));
                    send_line(c, std::format(":{}!u@h JOIN {}", nick, chan));
                    send_line(c, std::format(":mini.irc 332 {} {} :Zero noise. Pure relay.", nick, chan));
                    send_line(c, std::format(":mini.irc 353 {} = {} :@alice +bob {}", nick, chan, nick));
                    send_line(c, std::format(":mini.irc 366 {} {} :End of /NAMES list.", nick, chan));
                    send_line(c, std::format("@time=2026-12-12T18:00:00.000Z :alice!a@h PRIVMSG {} :hey {}, welcome!",
                                             chan, nick));
                } else if (msg->command == "PRIVMSG") {
                    privmsgs_.fetch_add(1);
                    send_line(c, std::format(":{}!u@h PRIVMSG {} :{}", nick, msg->param(0), msg->trailing()));
                } else if (msg->command == "PING") {
                    send_line(c, std::format(":mini.irc PONG mini.irc :{}", msg->trailing()));
                } else if (msg->command == "QUIT") {
                    return;
                }
            }
        }
    }

    static void send_welcome(SOCKET c, const std::string& nick) {
        send_line(c, std::format(":mini.irc 001 {} :Welcome to MiniIRCv3", nick));
        send_line(c, std::format(":mini.irc 005 {} NETWORK=MiniNet PREFIX=(ov)@+ CHANTYPES=# :are supported", nick));
    }

    std::string expected_sasl_;
    SOCKET listen_sock_ = INVALID_SOCKET;
    std::uint16_t port_ = 0;
    std::jthread thread_;
    std::atomic<bool> sasl_ok_{false};
    std::atomic<int> privmsgs_{0};
};

} // namespace

TEST_CASE("IrcManager parallel IRCv3 sessions with SASL, auto-join, mentions, and logs") {
    const std::string sasl_b64 = base64_encode(std::string("giorgi\0giorgi\0secret42", 22));
    MiniIrcServer srv1(sasl_b64);
    MiniIrcServer srv2(sasl_b64);

    const auto root = std::filesystem::temp_directory_path() / L"nullex_test_manager";
    std::error_code ec;
    std::filesystem::remove_all(root, ec);

    ManagerOptions opts;
    opts.config_path = root / L"config.json";
    opts.secrets_path = root / L"secrets.dpapi";
    opts.logs_dir = root / L"logs";
    opts.worker_threads = 4;
    opts.io_threads = 2;

    {
        IrcManager mgr(opts);
        std::mutex mu;
        std::condition_variable cv;
        std::atomic<int> mention_count{0};

        mgr.set_callbacks(
            [&] {
                std::scoped_lock lock(mu);
                cv.notify_all();
            },
            [&](NotificationEvent n) {
                if (n.target == "#nullex" && n.sender == "alice") {
                    mention_count.fetch_add(1);
                    std::scoped_lock lock(mu);
                    cv.notify_all();
                }
            });

        REQUIRE(mgr.start().has_value());

        for (int i = 1; i <= 2; ++i) {
            NetworkConfig net;
            net.id = "mini" + std::to_string(i);
            net.name = "Mini " + std::to_string(i);
            net.host = "127.0.0.1";
            net.port = (i == 1) ? srv1.port() : srv2.port();
            net.tls = false;
            net.nick = "giorgi";
            net.sasl = SaslMechanism::plain;
            net.sasl_username = "giorgi";
            net.auto_join = {"#nullex"};
            REQUIRE(mgr.upsert_network(net, "secret42", std::nullopt).has_value());
        }

        mgr.connect_network("mini1");
        mgr.connect_network("mini2");

        {
            std::unique_lock lock(mu);
            const bool got_both = cv.wait_for(lock, std::chrono::seconds(8), [&] {
                return mention_count.load() >= 2;
            });
            REQUIRE(got_both);
        }

        CHECK(srv1.sasl_ok());
        CHECK(srv2.sasl_ok());

        mgr.send_input("mini1", "#nullex", "hello from nullex");
        {
            std::unique_lock lock(mu);
            cv.wait_for(lock, std::chrono::seconds(3), [&] { return srv1.privmsg_received() >= 1; });
        }
        CHECK(srv1.privmsg_received() >= 1);

        const auto members = mgr.buffer_members_json("mini1", "#nullex");
        const auto* arr = members.find("members");
        REQUIRE(arr != nullptr);
        REQUIRE(arr->array_val.size() == 3);
        // Sorted by rank: @alice, +bob, giorgi.
        CHECK(arr->array_val[0].string_of("nick") == "alice");
        CHECK(arr->array_val[0].string_of("prefix") == "@");
        CHECK(arr->array_val[1].string_of("nick") == "bob");
        CHECK(arr->array_val[1].string_of("prefix") == "+");

        mgr.log_store().flush();
        SearchQuery q;
        q.text = "welcome";
        const auto hits = mgr.search_logs(std::move(q)).get();
        CHECK(hits.size() >= 2);

        mgr.stop();
    }

    std::filesystem::remove_all(root, ec);
}

TEST_CASE("IrcSession Save & Connect while connecting or already connected never crashes") {
    const std::string sasl_b64 = base64_encode(std::string("giorgi\0giorgi\0secret42", 22));
    MiniIrcServer srv(sasl_b64);

    const auto root = std::filesystem::temp_directory_path() / L"nullex_test_reconnect";
    std::error_code ec;
    std::filesystem::remove_all(root, ec);

    ManagerOptions opts;
    opts.config_path = root / L"config.json";
    opts.secrets_path = root / L"secrets.dpapi";
    opts.logs_dir = root / L"logs";
    opts.worker_threads = 4;
    opts.io_threads = 2;

    {
        IrcManager mgr(opts);
        std::mutex mu;
        std::condition_variable cv;
        std::atomic<bool> saw_first{false};
        std::atomic<bool> saw_third{false};

        mgr.set_callbacks(
            [&] {
                std::scoped_lock lock(mu);
                cv.notify_all();
            },
            [&](NotificationEvent n) {
                if (n.target == "#nullex") {
                    if (n.text.find("giorgi2") != std::string::npos) saw_first.store(true);
                    if (n.text.find("giorgi3") != std::string::npos) saw_third.store(true);
                    std::scoped_lock lock(mu);
                    cv.notify_all();
                }
            });

        REQUIRE(mgr.start().has_value());

        NetworkConfig net;
        net.id = "reconn";
        net.name = "Reconn";
        net.host = "127.0.0.1";
        net.port = srv.port();
        net.tls = false;
        net.nick = "giorgi";
        net.sasl = SaslMechanism::plain;
        net.sasl_username = "giorgi";
        net.auto_join = {"#nullex"};
        REQUIRE(mgr.upsert_network(net, "secret42", std::nullopt).has_value());

        // 1. Trigger Save & Connect repeatedly while still connecting.
        mgr.connect_network("reconn");
        net.nick = "giorgi2";
        REQUIRE(mgr.upsert_network(net, std::nullopt, std::nullopt).has_value());
        mgr.connect_network("reconn");

        {
            std::unique_lock lock(mu);
            REQUIRE(cv.wait_for(lock, std::chrono::seconds(8), [&] { return saw_first.load(); }));
        }

        // 2. Now already connected: edit preferences and Save & Connect again.
        net.nick = "giorgi3";
        REQUIRE(mgr.upsert_network(net, std::nullopt, std::nullopt).has_value());
        mgr.connect_network("reconn");

        {
            std::unique_lock lock(mu);
            REQUIRE(cv.wait_for(lock, std::chrono::seconds(8), [&] { return saw_third.load(); }));
        }

        const auto state = mgr.full_state_json();
        const auto* nets = state.find("networks");
        REQUIRE(nets != nullptr);
        bool saw_giorgi3 = false;
        for (const auto& n : nets->array_val) {
            if (n.string_of("net") == "reconn") {
                CHECK(n.string_of("state").value_or("") == "connected");
                saw_giorgi3 = (n.string_of("nick").value_or("") == "giorgi3");
            }
        }
        CHECK(saw_giorgi3);

        mgr.stop();
    }

    std::filesystem::remove_all(root, ec);
}
