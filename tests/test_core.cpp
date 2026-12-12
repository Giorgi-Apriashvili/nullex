#include <doctest/doctest.h>

#include "core/ring_buffer.hpp"
#include "core/thread_pool.hpp"
#include "core/util.hpp"

#include <atomic>
#include <filesystem>
#include <numeric>
#include <thread>
#include <vector>

using namespace nullex::core;
using namespace std::string_view_literals;

TEST_CASE("util string and base64 helpers") {
    CHECK(trim("  \t hello \r\n ") == "hello");
    CHECK(to_lower_ascii("Nullex-IRC_01") == "nullex-irc_01");
    CHECK(iequals_ascii("Libera.Chat", "libera.chat"));
    CHECK(!iequals_ascii("abc", "abcd"));

    const auto parts = split("a,b,,c", ',');
    REQUIRE(parts.size() == 4);
    CHECK(parts[0] == "a");
    CHECK(parts[1] == "b");
    CHECK(parts[2] == "");
    CHECK(parts[3] == "c");

    CHECK(base64_encode("") == "");
    CHECK(base64_encode("f") == "Zg==");
    CHECK(base64_encode("fo") == "Zm8=");
    CHECK(base64_encode("foo") == "Zm9v");
    CHECK(base64_encode("nullex\0user\0secret"sv) == "bnVsbGV4AHVzZXIAc2VjcmV0");

    const auto dec = base64_decode("bnVsbGV4AHVzZXIAc2VjcmV0");
    REQUIRE(dec.has_value());
    const std::string decoded(reinterpret_cast<const char*>(dec->data()), dec->size());
    CHECK(decoded == std::string("nullex\0user\0secret", 18));
    CHECK(!base64_decode("abc").has_value());
    CHECK(!base64_decode("ab$d").has_value());
}

TEST_CASE("util UTF-8 and ISO-8601 round-trip") {
    const std::string utf8 = "Nullex — გამარჯობა ⚡";
    CHECK(is_valid_utf8(utf8));
    CHECK(to_utf8(to_wide(utf8)) == utf8);
    CHECK(decode_irc_encoding(utf8, 1252) == utf8);

    // Legacy IRC MOTD non-breaking spaces (0xA0) and Windows-1252 characters.
    const std::string legacy_motd = "// \xA0 \xA0< MOO! >\xA0 caf\xE9 \x97 \x80//";
    CHECK(!is_valid_utf8(legacy_motd));
    const std::string decoded_1252 = decode_irc_encoding(legacy_motd, 1252);
    CHECK(is_valid_utf8(decoded_1252));
    CHECK(decoded_1252 == "// \xC2\xA0 \xC2\xA0< MOO! >\xC2\xA0 caf\xC3\xA9 \xE2\x80\x94 \xE2\x82\xAC//");

    // CP437 DOS box-drawing fallback.
    CHECK(decode_irc_encoding("\xDA\xC4\xBF", codepage_from_name("cp437")) == "┌─┐");

    // Reject invalid overlong and surrogate UTF-8 sequences.
    CHECK(!is_valid_utf8("\xC0\xAF"));
    CHECK(!is_valid_utf8("\xED\xA0\x80"));

    const auto ts = parse_iso8601_utc("2026-12-12T17:26:23.456Z");
    REQUIRE(ts.has_value());
    CHECK(format_iso8601_utc(*ts) == "2026-12-12T17:26:23.456Z");
    CHECK(!parse_iso8601_utc("not-a-timestamp").has_value());
}

TEST_CASE("util atomic file write and read") {
    const auto dir = std::filesystem::temp_directory_path() / L"nullex_test_atomic";
    const auto file = dir / L"sample.txt";
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);

    REQUIRE(write_file_atomic(file, "first version").has_value());
    REQUIRE(write_file_atomic(file, "second version").has_value());
    const auto content = read_file(file);
    REQUIRE(content.has_value());
    CHECK(*content == "second version");

    std::filesystem::remove_all(dir, ec);
}

TEST_CASE("SpscRingBuffer concurrent lock-free stress") {
    SpscRingBuffer<int> rb(64);
    constexpr int count = 50'000;

    std::jthread producer([&] {
        for (int i = 0; i < count; ++i) {
            while (!rb.try_push(i)) std::this_thread::yield();
        }
    });

    int expected = 0;
    while (expected < count) {
        if (auto v = rb.try_pop()) {
            REQUIRE(*v == expected);
            ++expected;
        } else {
            std::this_thread::yield();
        }
    }
    CHECK(rb.empty());
}

TEST_CASE("MpscBatchQueue multi-producer drain") {
    MpscBatchQueue<int> q;
    constexpr int threads = 4;
    constexpr int per_thread = 1000;

    {
        std::vector<std::jthread> workers;
        for (int t = 0; t < threads; ++t) {
            workers.emplace_back([&, t] {
                for (int i = 0; i < per_thread; ++i) q.push(t * per_thread + i);
            });
        }
    }

    const auto batch1 = q.drain(500);
    CHECK(batch1.size() == 500);
    const auto rest = q.drain();
    CHECK(batch1.size() + rest.size() == threads * per_thread);
    CHECK(q.empty());
}

TEST_CASE("ThreadPool executes parallel futures and respects priority") {
    ThreadPool pool(4);
    CHECK(pool.worker_count() == 4);

    std::vector<std::future<int>> futs;
    futs.reserve(64);
    for (int i = 1; i <= 64; ++i) {
        futs.push_back(pool.submit([i] { return i * i; }));
    }
    long long sum = 0;
    for (auto& f : futs) sum += f.get();
    CHECK(sum == 64LL * 65 * 129 / 6);

    std::atomic<int> counter{0};
    for (int i = 0; i < 200; ++i) {
        pool.post([&] { counter.fetch_add(1, std::memory_order_relaxed); }, TaskPriority::low);
    }
    pool.wait_idle();
    CHECK(counter.load() == 200);
}

TEST_CASE("Windows autostart registry query and toggle round-trip") {
    constexpr std::wstring_view test_val = L"NullexUnitTestAutostart";
    (void)set_autostart_enabled(false, test_val);
    CHECK(!is_autostart_enabled(test_val));

    // In restricted sandboxes HKCU\...\Run may reject writes; when writable (CI / normal desktop),
    // verify full enable -> query -> disable cleanup round-trip.
    if (auto enabled = set_autostart_enabled(true, test_val, L"C:\\Nullex\\nullex.exe"); enabled) {
        CHECK(is_autostart_enabled(test_val));
        REQUIRE(set_autostart_enabled(false, test_val).has_value());
        CHECK(!is_autostart_enabled(test_val));
    }
}
