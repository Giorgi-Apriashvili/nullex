#include <doctest/doctest.h>

#include "core/crypto.hpp"
#include "core/json.hpp"
#include "core/secrets.hpp"

#include <filesystem>

using namespace nullex::core;

TEST_CASE("json parse and stringify round-trip") {
    const std::string input =
        R"({"name":"Nullex","ver":1,"pi":3.5,"ok":true,"nil":null,"tags":["irc","v3"],"emoji":"\uD83D\uDE80"})";
    const auto parsed = json::parse(input);
    REQUIRE(parsed.has_value());
    CHECK(parsed->string_of("name") == "Nullex");
    CHECK(parsed->int_of("ver") == 1);
    CHECK(parsed->bool_of("ok") == true);
    CHECK(parsed->string_of("emoji") == "🚀");
    const auto* tags = parsed->find("tags");
    REQUIRE(tags != nullptr);
    REQUIRE(tags->array_val.size() == 2);
    CHECK(tags->array_val[0].string_val == "irc");

    const std::string pretty = json::stringify(*parsed, true);
    const auto reparsed = json::parse(pretty);
    REQUIRE(reparsed.has_value());
    CHECK(reparsed->string_of("emoji") == "🚀");

    CHECK(!json::parse("{bad}").has_value());
    CHECK(!json::parse("[1,2,]").has_value());
    CHECK(!json::parse("123 trailing").has_value());
}

TEST_CASE("crypto SHA-256 bytes and file") {
    // NIST SHA-256 test vector for "abc"
    const auto digest = crypto::sha256("abc");
    REQUIRE(digest.has_value());
    const std::string hex = crypto::to_hex(*digest);
    CHECK(hex == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    CHECK(crypto::ct_equal(hex, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
    CHECK(!crypto::ct_equal(hex, "0000000000000000000000000000000000000000000000000000000000000000"));

    const auto tmp = std::filesystem::temp_directory_path() / L"nullex_sha_test.bin";
    REQUIRE(write_file_atomic(tmp, "abc").has_value());
    const auto file_digest = crypto::sha256_file(tmp);
    REQUIRE(file_digest.has_value());
    CHECK(crypto::to_hex(*file_digest) == hex);
    std::error_code ec;
    std::filesystem::remove(tmp, ec);
}

TEST_CASE("SecretStore DPAPI encrypted vault round-trip") {
    const auto dir = std::filesystem::temp_directory_path() / L"nullex_test_secrets";
    const auto vault = dir / L"secrets.dpapi";
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);

    {
        SecretStore store(vault);
        store.set("libera:sasl", "s3cr3t-pass!");
        store.set("oftc:nickserv", "another-key");
        REQUIRE(store.save().has_value());
    }

    // Raw file on disk must not contain plaintext secrets.
    const auto raw = read_file(vault);
    REQUIRE(raw.has_value());
    CHECK(raw->find("s3cr3t-pass!") == std::string::npos);

    {
        SecretStore store(vault);
        REQUIRE(store.load().has_value());
        CHECK(store.get("libera:sasl") == "s3cr3t-pass!");
        CHECK(store.get("oftc:nickserv") == "another-key");
        store.remove("oftc:nickserv");
        CHECK(!store.has("oftc:nickserv"));
    }

    std::filesystem::remove_all(dir, ec);
}
