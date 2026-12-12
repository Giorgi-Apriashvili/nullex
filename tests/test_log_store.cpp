#include <doctest/doctest.h>

#include "core/thread_pool.hpp"
#include "core/util.hpp"
#include "irc/log_store.hpp"

#include <filesystem>
#include <fstream>
#include <string>

using namespace nullex::core;
using namespace nullex::irc;

TEST_CASE("LogStore plain-text .log formatting and round-trip parsing") {
    const std::int64_t ts = 1797000000000LL;

    ChatEntry msg;
    msg.timestamp_ms = ts;
    msg.kind = EntryKind::message;
    msg.sender_prefix = "+";
    msg.sender = "WhitewinD";
    msg.text = "\x03" "04yup\x0F\nline2";
    const std::string line = LogStore::format_text_line(msg);
    CHECK(line.find("<+WhitewinD> yup line2") != std::string::npos);
    CHECK(line.find('\x03') == std::string::npos);

    const auto parsed_msg = LogStore::parse_text_line(line, "hdb", "#hdb");
    REQUIRE(parsed_msg.has_value());
    CHECK(parsed_msg->kind == EntryKind::message);
    CHECK(parsed_msg->sender_prefix == "+");
    CHECK(parsed_msg->sender == "WhitewinD");
    CHECK(parsed_msg->text == "yup line2");
    CHECK(parsed_msg->timestamp_ms == ts);

    ChatEntry act;
    act.timestamp_ms = ts;
    act.kind = EntryKind::action;
    act.sender = "alice";
    act.text = "grabs coffee";
    const auto parsed_act = LogStore::parse_text_line(LogStore::format_text_line(act), "hdb", "#hdb");
    REQUIRE(parsed_act.has_value());
    CHECK(parsed_act->kind == EntryKind::action);
    CHECK(parsed_act->sender == "alice");
    CHECK(parsed_act->text == "grabs coffee");

    ChatEntry notc;
    notc.timestamp_ms = ts;
    notc.kind = EntryKind::notice;
    notc.sender = "ChanServ";
    notc.text = "Welcome to #hdb";
    const auto parsed_notc = LogStore::parse_text_line(LogStore::format_text_line(notc), "hdb", "#hdb");
    REQUIRE(parsed_notc.has_value());
    CHECK(parsed_notc->kind == EntryKind::notice);
    CHECK(parsed_notc->sender == "ChanServ");
    CHECK(parsed_notc->text == "Welcome to #hdb");

    ChatEntry quit;
    quit.timestamp_ms = ts;
    quit.kind = EntryKind::quit;
    quit.sender = "Guest32385";
    quit.text = "Guest32385 quit (Ping timeout: 360 seconds)";
    const auto parsed_quit = LogStore::parse_text_line(LogStore::format_text_line(quit), "hdb", "#hdb");
    REQUIRE(parsed_quit.has_value());
    CHECK(parsed_quit->kind == EntryKind::quit);
    CHECK(parsed_quit->sender == "Guest32385");
    CHECK(parsed_quit->text == quit.text);

    ChatEntry nick;
    nick.timestamp_ms = ts;
    nick.kind = EntryKind::nick;
    nick.sender = "Guest323856";
    nick.text = "Guest323856 is now known as Guest32385";
    const auto parsed_nick = LogStore::parse_text_line(LogStore::format_text_line(nick), "hdb", "#hdb");
    REQUIRE(parsed_nick.has_value());
    CHECK(parsed_nick->kind == EntryKind::nick);
    CHECK(parsed_nick->sender == "Guest323856");
    CHECK(parsed_nick->text == nick.text);
}

TEST_CASE("LogStore async .log append, legacy .jsonl compatibility, and parallel search") {
    const auto dir = std::filesystem::temp_directory_path() / L"nullex_test_logs";
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);

    // Seed a legacy .jsonl file to confirm transparent backwards compatibility.
    const auto legacy_dir = dir / L"libera" / L"#nullex";
    std::filesystem::create_directories(legacy_dir, ec);
    {
        std::ofstream legacy(legacy_dir / L"2026-11.jsonl", std::ios::binary);
        legacy << R"({"kind":"message","net":"libera","prefix":"@","sender":"legacy_op","target":"#nullex","text":"ancient legacy archive hit","ts":1795000000000})"
               << '\n';
    }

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
            e.sender_prefix = (i % 3 == 0) ? "@" : "";
            e.text = (i == 42) ? "Shipping Nullex zero noise relay!"
                               : "regular discussion message " + std::to_string(i);
            logs.append(std::move(e));
        }
        logs.flush();

        // Confirm new output is plain-text .log, not .jsonl.
        bool saw_plain_log = false;
        for (const auto& f : std::filesystem::directory_iterator(legacy_dir, ec)) {
            if (f.path().extension() == L".log") saw_plain_log = true;
        }
        CHECK(saw_plain_log);

        const auto recent = logs.load_recent("libera", "#nullex", 10).get();
        REQUIRE(recent.size() == 10);
        CHECK(recent.front().timestamp_ms < recent.back().timestamp_ms);

        // Search finds new .log entry.
        SearchQuery q;
        q.text = "zero noise";
        q.network_id = "libera";
        const auto hits = logs.search(std::move(q)).get();
        REQUIRE(hits.size() == 1);
        CHECK(hits[0].target == "#nullex");
        CHECK(hits[0].sender == "giorgi");
        CHECK(hits[0].sender_prefix == "@");

        // Search also still reads legacy .jsonl archive transparently.
        SearchQuery lq;
        lq.text = "legacy archive";
        const auto legacy_hits = logs.search(std::move(lq)).get();
        REQUIRE(legacy_hits.size() == 1);
        CHECK(legacy_hits[0].sender == "legacy_op");
        CHECK(legacy_hits[0].target == "#nullex");
    }

    std::filesystem::remove_all(dir, ec);
}
