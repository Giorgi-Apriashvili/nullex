#include <doctest/doctest.h>

#include "core/thread_pool.hpp"
#include "core/util.hpp"
#include "irc/log_store.hpp"

#include <filesystem>

using namespace nullex::core;
using namespace nullex::irc;

TEST_CASE("LogStore async append, recent reload, and parallel multi-channel search") {
    const auto dir = std::filesystem::temp_directory_path() / L"nullex_test_logs";
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);

    ThreadPool pool(4);
    {
        LogStore logs(pool, dir);
        const std::int64_t base_ts = 1797000000000LL;
        for (int i = 0; i < 60; ++i) {
            ChatEntry e;
            e.timestamp_ms = base_ts + i * 1000;
            e.network_id = "libera";
            e.target = (i % 2 == 0) ? "#nullex" : "#cpp";
            e.kind = EntryKind::message;
            e.sender = (i % 3 == 0) ? "giorgi" : "alice";
            e.text = (i == 42) ? "Shipping Nullex v0.1.0 zero noise relay!"
                               : "regular discussion message " + std::to_string(i);
            logs.append(std::move(e));
        }
        logs.flush();

        const auto recent = logs.load_recent("libera", "#nullex", 10).get();
        REQUIRE(recent.size() == 10);
        CHECK(recent.front().timestamp_ms < recent.back().timestamp_ms);

        SearchQuery q;
        q.text = "zero noise";
        q.network_id = "libera";
        const auto hits = logs.search(std::move(q)).get();
        REQUIRE(hits.size() == 1);
        CHECK(hits[0].target == "#nullex");
        CHECK(hits[0].sender == "giorgi");
    }

    std::filesystem::remove_all(dir, ec);
}
