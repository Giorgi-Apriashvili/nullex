#include <doctest/doctest.h>

#include "irc/manager.hpp"

#include <winsock2.h>
#include <ws2tcpip.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <format>
#include <fstream>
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
                    send_line(c, std::format("@time={} :alice!a@h PRIVMSG {} :hey {}, welcome!",
                                             format_iso8601_utc(now_epoch_ms()), chan, nick));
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

namespace {

// Loopback ZNC-like bouncer test server emitting znc.in/playback BATCH + classic *** playback.
class MiniZncServer {
public:
    MiniZncServer() {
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
                serve(c, ++connections_, base_ts_);
                closesocket(c);
            }
        });
    }

    ~MiniZncServer() {
        thread_.request_stop();
        if (listen_sock_ != INVALID_SOCKET) closesocket(listen_sock_);
        thread_ = std::jthread{};
        WSACleanup();
    }

    [[nodiscard]] std::uint16_t port() const { return port_; }

private:
    static void send_line(SOCKET s, std::string_view line) {
        std::string out(line);
        out += "\r\n";
        ::send(s, out.data(), static_cast<int>(out.size()), 0);
    }

    static void serve(SOCKET c, int conn_num, std::int64_t base_ts) {
        LineFramer framer;
        std::string nick = "giorgi";
        char buf[4096];
        for (;;) {
            const int n = recv(c, buf, sizeof(buf), 0);
            if (n <= 0) break;
            for (const auto& line : framer.feed(std::string_view(buf, static_cast<std::size_t>(n)))) {
                auto msg = parse_line(line);
                if (!msg) continue;
                if (msg->command == "CAP") {
                    const auto sub = msg->param(0);
                    if (sub == "LS") {
                        send_line(c, ":znc.in CAP * LS :batch server-time znc.in/server-time-iso znc.in/self-message");
                    } else if (sub == "REQ") {
                        send_line(c, std::format(":znc.in CAP * ACK :{}", msg->trailing()));
                    } else if (sub == "END") {
                        send_line(c, std::format(":znc.in 001 {} :Welcome to ZNC", nick));
                        send_line(c, std::format(":{}!u@h JOIN #znc", nick));
                        send_line(c, std::format(":znc.in 353 {} = #znc :@alice {}", nick, nick));
                        send_line(c, std::format(":znc.in 366 {} #znc :End of /NAMES", nick));
                        // 1. Modern IRCv3 znc.in/playback BATCH (replayed on every connect).
                        send_line(c, ":znc.in BATCH +pb1 znc.in/playback #znc");
                        send_line(c, std::format("@batch=pb1;time={} :alice!a@h PRIVMSG #znc :hey {}, missed this earlier",
                                                 format_iso8601_utc(base_ts - 300'000), nick));
                        send_line(c, ":znc.in BATCH -pb1");
                        // 2. Classic *** Buffer Playback framing.
                        send_line(c, ":***!znc@znc.in PRIVMSG #znc :Buffer Playback...");
                        send_line(c, std::format("@time={} :alice!a@h PRIVMSG #znc :classic playback line",
                                                 format_iso8601_utc(base_ts - 120'000)));
                        send_line(c, ":***!znc@znc.in PRIVMSG #znc :Playback Complete.");
                        // 3. Live real-time message after playback.
                        send_line(c, std::format("@time={} :alice!a@h PRIVMSG #znc :live msg conn {}",
                                                 format_iso8601_utc(now_epoch_ms()), conn_num));
                    }
                } else if (msg->command == "NICK") {
                    nick = std::string(msg->param(0));
                } else if (msg->command == "QUIT") {
                    return;
                }
            }
        }
    }

    SOCKET listen_sock_ = INVALID_SOCKET;
    std::uint16_t port_ = 0;
    std::int64_t base_ts_ = now_epoch_ms();
    std::atomic<int> connections_{0};
    std::jthread thread_;
};

} // namespace

TEST_CASE("ZNC playback marks backlog, suppresses *** framing, preserves & deduplicates across reconnect") {
    MiniZncServer znc;
    const auto root = std::filesystem::temp_directory_path() / L"nullex_test_znc_backlog";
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
        std::atomic<int> backlog_notifs{0};

        mgr.set_callbacks(
            [&] {
                std::scoped_lock lock(mu);
                cv.notify_all();
            },
            [&](NotificationEvent n) {
                if (n.text.find("missed this earlier") != std::string::npos) {
                    backlog_notifs.fetch_add(1);
                }
            });

        REQUIRE(mgr.start().has_value());
        NetworkConfig net;
        net.id = "znc";
        net.name = "ZNC";
        net.host = "127.0.0.1";
        net.port = znc.port();
        net.tls = false;
        net.nick = "giorgi";
        REQUIRE(mgr.upsert_network(net, std::nullopt, std::nullopt).has_value());

        mgr.connect_network("znc");
        auto wait_for_text = [&](std::string_view needle) {
            std::unique_lock lock(mu);
            return cv.wait_for(lock, std::chrono::seconds(6), [&] {
                const auto msgs = mgr.buffer_messages_json("znc", "#znc");
                const auto* arr = msgs.find("entries");
                if (!arr) return false;
                for (const auto& e : arr->array_val) {
                    if (e.string_of("text").value_or("").find(needle) != std::string::npos) return true;
                }
                return false;
            });
        };

        REQUIRE(wait_for_text("live msg conn 1"));
        CHECK(backlog_notifs.load() == 0);

        {
            const auto msgs = mgr.buffer_messages_json("znc", "#znc");
            const auto* arr = msgs.find("entries");
            REQUIRE(arr != nullptr);
            int saw_batch_pb = 0, saw_classic_pb = 0, saw_markers = 0, saw_live1 = 0;
            for (const auto& e : arr->array_val) {
                const auto t = e.string_of("text").value_or("");
                const bool bl = e.bool_of("backlog").value_or(false);
                if (t.find("missed this earlier") != std::string::npos) {
                    ++saw_batch_pb;
                    CHECK(bl == true);
                }
                if (t == "classic playback line") {
                    ++saw_classic_pb;
                    CHECK(bl == true);
                }
                if (t.find("Buffer Playback") != std::string::npos ||
                    t.find("Playback Complete") != std::string::npos) {
                    ++saw_markers;
                }
                if (t == "live msg conn 1") {
                    ++saw_live1;
                    CHECK(bl == false);
                }
            }
            CHECK(saw_batch_pb == 1);
            CHECK(saw_classic_pb == 1);
            CHECK(saw_markers == 0);
            CHECK(saw_live1 == 1);
        }

        // Reconnect: existing view is kept (now marked backlog), replayed ZNC lines do not duplicate!
        mgr.connect_network("znc");
        REQUIRE(wait_for_text("live msg conn 2"));

        {
            const auto msgs = mgr.buffer_messages_json("znc", "#znc");
            const auto* arr = msgs.find("entries");
            REQUIRE(arr != nullptr);
            int saw_batch_pb = 0, saw_classic_pb = 0, saw_live1 = 0, saw_live2 = 0;
            for (const auto& e : arr->array_val) {
                const auto t = e.string_of("text").value_or("");
                const bool bl = e.bool_of("backlog").value_or(false);
                if (t.find("missed this earlier") != std::string::npos) ++saw_batch_pb;
                if (t == "classic playback line") ++saw_classic_pb;
                if (t == "live msg conn 1") {
                    ++saw_live1;
                    CHECK(bl == true); // previous session's live message preserved as backlog!
                }
                if (t == "live msg conn 2") {
                    ++saw_live2;
                    CHECK(bl == false);
                }
            }
            CHECK(saw_batch_pb == 1);
            CHECK(saw_classic_pb == 1);
            CHECK(saw_live1 == 1);
            CHECK(saw_live2 == 1);
        }

        mgr.stop();
    }

    // Simulate full app restart: local .log auto-preloads live msg conn 1 & 2 as backlog,
    // deduplicating cleanly against ZNC's replay on conn 3!
    {
        IrcManager mgr2(opts);
        std::mutex mu;
        std::condition_variable cv;
        mgr2.set_callbacks(
            [&] {
                std::scoped_lock lock(mu);
                cv.notify_all();
            },
            nullptr);
        REQUIRE(mgr2.start().has_value());
        mgr2.connect_network("znc");
        {
            std::unique_lock lock(mu);
            const bool ready = cv.wait_for(lock, std::chrono::seconds(6), [&] {
                const auto msgs = mgr2.buffer_messages_json("znc", "#znc");
                const auto* arr = msgs.find("entries");
                if (!arr) return false;
                bool has1 = false, has3 = false;
                for (const auto& e : arr->array_val) {
                    const auto t = e.string_of("text").value_or("");
                    if (t == "live msg conn 1") has1 = true;
                    if (t == "live msg conn 3") has3 = true;
                }
                return has1 && has3;
            });
            REQUIRE(ready);
        }
        const auto msgs = mgr2.buffer_messages_json("znc", "#znc");
        const auto* arr = msgs.find("entries");
        REQUIRE(arr != nullptr);
        int saw_batch_pb = 0, saw_live1 = 0, saw_live3 = 0;
        for (const auto& e : arr->array_val) {
            const auto t = e.string_of("text").value_or("");
            const bool bl = e.bool_of("backlog").value_or(false);
            if (t.find("missed this earlier") != std::string::npos) { ++saw_batch_pb; CHECK(bl == true); }
            if (t == "live msg conn 1") { ++saw_live1; CHECK(bl == true); }
            if (t == "live msg conn 3") { ++saw_live3; CHECK(bl == false); }
        }
        CHECK(saw_batch_pb == 1);
        CHECK(saw_live1 == 1);
        CHECK(saw_live3 == 1);
        mgr2.stop();
    }

    std::filesystem::remove_all(root, ec);
}

namespace {

class MiniChatHistoryServer {
public:
    MiniChatHistoryServer() {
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
                serve(c);
                closesocket(c);
            }
        });
    }

    ~MiniChatHistoryServer() {
        thread_.request_stop();
        if (listen_sock_ != INVALID_SOCKET) closesocket(listen_sock_);
        thread_ = std::jthread{};
        WSACleanup();
    }

    [[nodiscard]] std::uint16_t port() const { return port_; }
    [[nodiscard]] int before_requests() const { return before_reqs_.load(); }

private:
    static void send_line(SOCKET s, std::string_view line) {
        std::string out(line);
        out += "\r\n";
        ::send(s, out.data(), static_cast<int>(out.size()), 0);
    }

    void serve(SOCKET c) {
        LineFramer framer;
        std::string nick = "giorgi";
        char buf[4096];
        for (;;) {
            const int n = recv(c, buf, sizeof(buf), 0);
            if (n <= 0) break;
            for (const auto& line : framer.feed(std::string_view(buf, static_cast<std::size_t>(n)))) {
                auto msg = parse_line(line);
                if (!msg) continue;
                if (msg->command == "CAP") {
                    const auto sub = msg->param(0);
                    if (sub == "LS") {
                        send_line(c, ":hist.irc CAP * LS :batch server-time draft/chathistory");
                    } else if (sub == "REQ") {
                        send_line(c, std::format(":hist.irc CAP * ACK :{}", msg->trailing()));
                    } else if (sub == "END") {
                        send_line(c, std::format(":hist.irc 001 {} :Welcome", nick));
                        send_line(c, std::format(":{}!u@h JOIN #hist", nick));
                        send_line(c, std::format(":hist.irc 353 {} = #hist :@alice {}", nick, nick));
                        send_line(c, std::format(":hist.irc 366 {} #hist :End of /NAMES", nick));
                    }
                } else if (msg->command == "NICK") {
                    nick = std::string(msg->param(0));
                } else if (msg->command == "CHATHISTORY") {
                    if (msg->param(0) == "BEFORE" && msg->param(2).starts_with("timestamp=")) {
                        before_reqs_.fetch_add(1);
                        send_line(c, ":hist.irc BATCH +ch1 chathistory #hist");
                        send_line(c, "@batch=ch1;time=2025-03-15T08:00:00.000Z :alice!a@h PRIVMSG #hist :server chathistory 2025-03-15");
                        send_line(c, ":hist.irc BATCH -ch1");
                    }
                } else if (msg->command == "QUIT") {
                    return;
                }
            }
        }
    }

    SOCKET listen_sock_ = INVALID_SOCKET;
    std::uint16_t port_ = 0;
    std::atomic<int> before_reqs_{0};
    std::jthread thread_;
};

} // namespace

TEST_CASE("CHATHISTORY BEFORE pagination and Load Entire Backlog with ZNC daily logs") {
    MiniChatHistoryServer srv;
    const auto root = std::filesystem::temp_directory_path() / L"nullex_test_chathistory";
    std::error_code ec;
    std::filesystem::remove_all(root, ec);

    const auto chan_dir = root / L"logs" / L"histnet" / L"#hist";
    std::filesystem::create_directories(chan_dir, ec);
    {
        std::ofstream f1(chan_dir / L"2025-03-16.log", std::ios::binary);
        f1 << "[09:00:00] <alice> znc 2025 line 1\n";
        f1 << "[09:01:00] <bob> znc 2025 line 2\n";
        f1 << "[09:02:00] <alice> znc 2025 line 3\n";

        std::ofstream f2(chan_dir / L"2026-04-01.log", std::ios::binary);
        f2 << "[10:00:00] <alice> znc 2026 line 1\n";
        f2 << "[10:01:00] <bob> znc 2026 line 2\n";
        f2 << "[10:02:00] <alice> znc 2026 line 3\n";
    }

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
        mgr.set_callbacks(
            [&] {
                std::scoped_lock lock(mu);
                cv.notify_all();
            },
            nullptr);

        REQUIRE(mgr.start().has_value());
        auto ui = mgr.config_copy().ui;
        ui.backlog_preload_lines = 2;
        REQUIRE(mgr.update_ui_config(std::move(ui)).has_value());

        NetworkConfig net;
        net.id = "histnet";
        net.name = "HistNet";
        net.host = "127.0.0.1";
        net.port = srv.port();
        net.tls = false;
        net.nick = "giorgi";
        REQUIRE(mgr.upsert_network(net, std::nullopt, std::nullopt).has_value());

        mgr.connect_network("histnet");

        auto wait_for_pred = [&](auto pred) {
            std::unique_lock lock(mu);
            return cv.wait_for(lock, std::chrono::seconds(6), [&] {
                return pred(mgr.buffer_messages_json("histnet", "#hist"));
            });
        };

        // 1. Auto-preload loads last 2 ZNC lines and reports hasMoreHistory + oldestArchiveDate.
        REQUIRE(wait_for_pred([](const json::Value& m) {
            const auto* arr = m.find("entries");
            if (!arr) return false;
            bool saw_last = false;
            for (const auto& e : arr->array_val) {
                if (e.string_of("text").value_or("") == "znc 2026 line 3") saw_last = true;
            }
            return saw_last && m.bool_of("hasMoreHistory").value_or(false) &&
                   m.string_of("oldestArchiveDate").value_or("") == "2025-03-16" &&
                   m.bool_of("chathistorySupported").value_or(false);
        }));

        // 2. Progressive load (page_size=2) pulls next 2 local lines + sends CHATHISTORY BEFORE.
        mgr.load_buffer_history("histnet", "#hist", false, true, 2);
        REQUIRE(wait_for_pred([](const json::Value& m) {
            const auto* arr = m.find("entries");
            if (!arr) return false;
            bool saw_local_page2 = false;
            bool saw_server_ch = false;
            for (const auto& e : arr->array_val) {
                const auto t = e.string_of("text").value_or("");
                if (t == "znc 2025 line 3") saw_local_page2 = true;
                if (t == "server chathistory 2025-03-15") saw_server_ch = true;
            }
            return saw_local_page2 && saw_server_ch;
        }));
        CHECK(srv.before_requests() >= 1);

        // 3. Load Entire Backlog pulls remaining 2025-03-16 lines cleanly in chronological order.
        mgr.load_buffer_history("histnet", "#hist", true, true);
        REQUIRE(wait_for_pred([](const json::Value& m) {
            const auto* arr = m.find("entries");
            if (!arr) return false;
            bool saw_oldest = false;
            for (const auto& e : arr->array_val) {
                if (e.string_of("text").value_or("") == "znc 2025 line 1") saw_oldest = true;
            }
            return saw_oldest && !m.bool_of("hasMoreHistory").value_or(true);
        }));

        const auto final_msgs = mgr.buffer_messages_json("histnet", "#hist");
        const auto* arr = final_msgs.find("entries");
        REQUIRE(arr != nullptr);
        std::int64_t prev_ts = 0;
        for (const auto& e : arr->array_val) {
            const std::int64_t ts = e.int_of("ts").value_or(0);
            CHECK(ts >= prev_ts);
            prev_ts = ts;
        }
        CHECK(arr->array_val.front().string_of("text").value_or("") == "server chathistory 2025-03-15");

        mgr.stop();
    }

    std::filesystem::remove_all(root, ec);
}

TEST_CASE("Search merges live in-memory entries and jump_to_message loads archived context") {
    const std::string sasl_b64 = base64_encode(std::string("giorgi\0giorgi\0secret42", 22));
    MiniIrcServer srv(sasl_b64);

    const auto root = std::filesystem::temp_directory_path() / L"nullex_test_search_jump";
    std::error_code ec;
    std::filesystem::remove_all(root, ec);

    const auto chan_dir = root / L"logs" / L"jumpnet" / L"#nullex";
    std::filesystem::create_directories(chan_dir, ec);
    {
        std::ofstream f1(chan_dir / L"2025-03-16.log", std::ios::binary);
        f1 << "[09:00:00] <alice> ancient context before\n";
        f1 << "[09:01:00] <bob> ancient needle 2025\n";
        f1 << "[09:02:00] <alice> ancient context after\n";

        std::ofstream f2(chan_dir / L"2026-04-01.log", std::ios::binary);
        f2 << "[10:00:00] <alice> recent line 1\n";
        f2 << "[10:01:00] <bob> recent line 2\n";
        f2 << "[10:02:00] <alice> recent line 3\n";
        f2 << "[10:03:00] <bob> recent line 4\n";
        f2 << "[10:04:00] <alice> recent line 5\n";
    }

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
        mgr.set_callbacks(
            [&] {
                std::scoped_lock lock(mu);
                cv.notify_all();
            },
            nullptr);

        REQUIRE(mgr.start().has_value());
        auto ui = mgr.config_copy().ui;
        ui.backlog_preload_lines = 2;
        ui.logging_enabled = false; // Confirm live in-memory search works even with disk logging off!
        REQUIRE(mgr.update_ui_config(std::move(ui)).has_value());

        NetworkConfig net;
        net.id = "jumpnet";
        net.name = "JumpNet";
        net.host = "127.0.0.1";
        net.port = srv.port();
        net.tls = false;
        net.nick = "giorgi";
        net.sasl = SaslMechanism::plain;
        net.sasl_username = "giorgi";
        net.auto_join = {"#nullex"};
        REQUIRE(mgr.upsert_network(net, "secret42", std::nullopt).has_value());

        mgr.connect_network("jumpnet");

        auto wait_for_pred = [&](auto pred) {
            std::unique_lock lock(mu);
            return cv.wait_for(lock, std::chrono::seconds(6), [&] {
                return pred(mgr.buffer_messages_json("jumpnet", "#nullex"));
            });
        };

        // Wait for live welcome message + preloaded recent line 5.
        REQUIRE(wait_for_pred([](const json::Value& m) {
            const auto* arr = m.find("entries");
            if (!arr) return false;
            bool saw_live = false;
            bool saw_recent = false;
            for (const auto& e : arr->array_val) {
                const auto t = e.string_of("text").value_or("");
                if (t.find("welcome!") != std::string::npos) saw_live = true;
                if (t == "recent line 5") saw_recent = true;
            }
            return saw_live && saw_recent;
        }));

        // 1. Live in-memory search finds "welcome!" with exact id > 0 even when logging_enabled == false.
        {
            SearchQuery q;
            q.text = "welcome!";
            q.network_id = "jumpnet";
            q.target = "#nullex";
            const auto hits = mgr.search_logs_sync(std::move(q));
            REQUIRE(hits.size() == 1);
            CHECK(hits[0].id > 0);
            CHECK(hits[0].sender == "alice");
        }

        // 2. Disk search finds "ancient needle 2025", which is NOT yet in the 2-line preloaded buffer.
        std::int64_t ancient_ts = 0;
        {
            SearchQuery q;
            q.text = "ancient needle 2025";
            q.network_id = "jumpnet";
            q.target = "#nullex";
            const auto hits = mgr.search_logs_sync(std::move(q));
            REQUIRE(hits.size() == 1);
            CHECK(hits[0].sender == "bob");
            ancient_ts = hits[0].timestamp_ms;
        }
        {
            const auto cur = mgr.buffer_messages_json("jumpnet", "#nullex");
            const auto* arr = cur.find("entries");
            REQUIRE(arr != nullptr);
            bool already_there = false;
            for (const auto& e : arr->array_val) {
                if (e.string_of("text").value_or("") == "ancient needle 2025") already_there = true;
            }
            CHECK(!already_there);
        }

        // 3. jump_to_message loads archived history back through ancient_ts + older context cleanly.
        mgr.jump_to_message("jumpnet", "#nullex", ancient_ts);
        REQUIRE(wait_for_pred([](const json::Value& m) {
            const auto* arr = m.find("entries");
            if (!arr) return false;
            bool saw_target = false;
            bool saw_before = false;
            for (const auto& e : arr->array_val) {
                const auto t = e.string_of("text").value_or("");
                if (t == "ancient needle 2025") saw_target = true;
                if (t == "ancient context before") saw_before = true;
            }
            return saw_target && saw_before;
        }));

        // Confirm chronological ordering and zero duplicates after jump + re-search.
        const auto after = mgr.buffer_messages_json("jumpnet", "#nullex");
        const auto* arr = after.find("entries");
        REQUIRE(arr != nullptr);
        std::int64_t prev_ts = 0;
        int needle_count = 0;
        for (const auto& e : arr->array_val) {
            const std::int64_t ts = e.int_of("ts").value_or(0);
            CHECK(ts >= prev_ts);
            prev_ts = ts;
            if (e.string_of("text").value_or("") == "ancient needle 2025") ++needle_count;
        }
        CHECK(needle_count == 1);

        // Searching again now deduplicates in-memory + disk hit into exactly 1 result with id > 0!
        {
            SearchQuery q;
            q.text = "ancient needle 2025";
            q.network_id = "jumpnet";
            q.target = "#nullex";
            const auto hits = mgr.search_logs_sync(std::move(q));
            REQUIRE(hits.size() == 1);
            CHECK(hits[0].id > 0);
        }

        mgr.stop();
    }

    std::filesystem::remove_all(root, ec);
}
