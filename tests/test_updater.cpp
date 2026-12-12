#include <doctest/doctest.h>

#include "core/crypto.hpp"
#include "update/updater.hpp"

#include <winsock2.h>
#include <ws2tcpip.h>

#include <filesystem>
#include <format>
#include <map>
#include <string>
#include <thread>

using namespace nullex::core;
using namespace nullex::update;

namespace {

// Tiny loopback HTTP/1.1 fixture server for testing WinHTTP check_latest + download_and_verify.
class FakeUpdateServer {
public:
    explicit FakeUpdateServer(std::map<std::string, std::string> routes)
        : routes_(std::move(routes)) {
        WSADATA wsa{};
        WSAStartup(MAKEWORD(2, 2), &wsa);
        sock_ = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = 0;
        bind(sock_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr));
        int len = sizeof(addr);
        getsockname(sock_, reinterpret_cast<sockaddr*>(&addr), &len);
        port_ = ntohs(addr.sin_port);
        listen(sock_, 8);

        thread_ = std::jthread([this](std::stop_token st) {
            while (!st.stop_requested()) {
                SOCKET c = accept(sock_, nullptr, nullptr);
                if (c == INVALID_SOCKET) break;
                char req[4096]{};
                const int n = recv(c, req, sizeof(req) - 1, 0);
                if (n > 0) {
                    std::string_view sv(req, static_cast<std::size_t>(n));
                    std::string path = "/";
                    if (sv.starts_with("GET ")) {
                        const auto sp = sv.find(' ', 4);
                        if (sp != std::string_view::npos) path = std::string(sv.substr(4, sp - 4));
                    }
                    const auto it = routes_.find(path);
                    std::string resp;
                    if (it != routes_.end()) {
                        resp = std::format("HTTP/1.1 200 OK\r\nContent-Length: {}\r\n"
                                           "Connection: close\r\n\r\n{}",
                                           it->second.size(), it->second);
                    } else {
                        resp = "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
                    }
                    ::send(c, resp.data(), static_cast<int>(resp.size()), 0);
                }
                closesocket(c);
            }
        });
    }

    ~FakeUpdateServer() {
        thread_.request_stop();
        if (sock_ != INVALID_SOCKET) closesocket(sock_);
        thread_ = std::jthread{};
        WSACleanup();
    }

    [[nodiscard]] std::uint16_t port() const { return port_; }

private:
    std::map<std::string, std::string> routes_;
    SOCKET sock_ = INVALID_SOCKET;
    std::uint16_t port_ = 0;
    std::jthread thread_;
};

} // namespace

TEST_CASE("updater version parsing, SHA256SUMS, and URL validation") {
    const auto v1 = parse_version("v0.1.0");
    const auto v2 = parse_version("0.2.0");
    REQUIRE(v1.has_value());
    REQUIRE(v2.has_value());
    CHECK(*v1 < *v2);
    CHECK(to_string(*v2) == "0.2.0");
    CHECK(!parse_version("v1.2.3-beta").has_value());
    CHECK(!parse_version("1.2").has_value());

    CHECK(asset_name(*v2, InstallMode::installer) == "nullex-0.2.0-windows-x64-setup.exe");
    CHECK(asset_name(*v2, InstallMode::portable) == "nullex-0.2.0-windows-x64.zip");

    CHECK(is_safe_release_page("https://github.com/Giorgi-Apriashvili/nullex/releases/tag/v0.2.0"));
    CHECK(!is_safe_release_page("https://evil.example/releases/tag/v0.2.0"));
    CHECK(!is_safe_release_page("https://github.com/Giorgi-Apriashvili/nullex/releases/../bad"));

    const std::string sums =
        "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad  nullex-0.2.0-windows-x64.zip\r\n"
        "0000000000000000000000000000000000000000000000000000000000000001 *nullex-0.2.0-windows-x64-setup.exe\n";
    CHECK(find_sha256(sums, "nullex-0.2.0-windows-x64.zip") ==
          "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    CHECK(find_sha256(sums, "nullex-0.2.0-windows-x64-setup.exe") ==
          "0000000000000000000000000000000000000000000000000000000000000001");
    CHECK(!find_sha256(sums, "missing.zip").has_value());

    CHECK(same_windows_dir("C:\\Users\\Demo\\programs\\nullex\\bin\\",
                           "c:/users/demo/programs/nullex/bin"));
}

TEST_CASE("updater WinHTTP end-to-end check, download, and SHA-256 verification") {
    const std::string payload = "FAKE-NULLEX-RELEASE-ARCHIVE-BYTES";
    const auto sha = crypto::sha256(payload);
    REQUIRE(sha.has_value());
    const std::string hex = crypto::to_hex(*sha);

    FakeUpdateServer srv({
        {"/dl/nullex-9.9.9-windows-x64.zip", payload},
        {"/dl/SHA256SUMS.txt", hex + "  nullex-9.9.9-windows-x64.zip\n"},
        {"/dl/bad-sums.txt",
         "0000000000000000000000000000000000000000000000000000000000000000  nullex-9.9.9-windows-x64.zip\n"},
    });
    const std::string base = std::format("http://127.0.0.1:{}", srv.port());

    auto parsed = parse_release(
        std::format(
            R"({{"tag_name":"v9.9.9","html_url":"https://github.com/Giorgi-Apriashvili/nullex/releases/tag/v9.9.9","body":"Test","assets":[{{"name":"nullex-9.9.9-windows-x64.zip","browser_download_url":"{}/dl/nullex-9.9.9-windows-x64.zip","size":{}}},{{"name":"SHA256SUMS.txt","browser_download_url":"{}/dl/SHA256SUMS.txt","size":100}}]}})",
            base, payload.size(), base),
        base + "/latest");
    REQUIRE(parsed.has_value());

    CheckResult cr;
    cr.current = Version{0, 1, 0};
    cr.latest = *parsed;
    cr.update_available = true;
    cr.mode = InstallMode::portable;

    const auto stage_root = std::filesystem::temp_directory_path() / L"nullex_test_updater";
    std::error_code ec;
    std::filesystem::remove_all(stage_root, ec);
    SetEnvironmentVariableW(L"NULLEX_DATA_DIR", stage_root.c_str());

    const auto file = download_and_verify(cr);
    const std::string err = file ? std::string{} : file.error();
    INFO(err);
    REQUIRE(file.has_value());
    CHECK(read_file(*file).value_or("") == payload);

    // Tampered / mismatched SHA-256 must be rejected.
    cr.latest.assets[1].url = base + "/dl/bad-sums.txt";
    const auto bad = download_and_verify(cr);
    CHECK(!bad.has_value());

    SetEnvironmentVariableW(L"NULLEX_DATA_DIR", nullptr);
    std::filesystem::remove_all(stage_root, ec);
}
