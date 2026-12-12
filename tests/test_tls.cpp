#include <doctest/doctest.h>

#include "net/tls_session.hpp"

using namespace nullex::net;

TEST_CASE("TlsSession fingerprint normalization") {
    CHECK(TlsSession::normalize_fingerprint("AB:CD:ef-01 23") == "abcdef0123");
    CHECK(TlsSession::normalize_fingerprint("") == "");
}

TEST_CASE("TlsSession Schannel emits valid TLS ClientHello record") {
    TlsOptions opts;
    opts.server_name = "irc.libera.chat";
    opts.verify_peer = true;

    TlsSession tls(opts);
    REQUIRE(tls.start().has_value());
    CHECK(!tls.handshake_complete());

    const auto hello = tls.take_outgoing();
    // TLS record header: 0x16 (Handshake), 0x03 (TLS major), 0x01..0x03 (minor), length > 40.
    REQUIRE(hello.size() > 45);
    CHECK(hello[0] == 0x16);
    CHECK(hello[1] == 0x03);
    CHECK(hello[5] == 0x01); // HandshakeType::client_hello
    CHECK(tls.take_outgoing().empty());
}
