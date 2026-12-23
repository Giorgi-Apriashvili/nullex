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

TEST_CASE("LogStore ZNC daily YYYY-MM-DD.log parsing, cursor pagination, full archive, and custom root") {
    // 1. Direct ZNC line format parsing with fallback YYYY-MM-DD from filename.
    {
        const auto m = LogStore::parse_text_line("[14:23:05] <+alice> hello from znc", "hdb",
                                                 "#hdb", "2025-03-16");
        REQUIRE(m.has_value());
        CHECK(m->kind == EntryKind::message);
        CHECK(m->sender_prefix == "+");
        CHECK(m->sender == "alice");
        CHECK(m->text == "hello from znc");

        const auto j = LogStore::parse_text_line("[14:23:10] *** Joins: bob (b@host.net)", "hdb",
                                                 "#hdb", "2025-03-16");
        REQUIRE(j.has_value());
        CHECK(j->kind == EntryKind::join);
        CHECK(j->sender == "bob");
        CHECK(j->text == "bob joined #hdb");

        const auto p = LogStore::parse_text_line(
            "[14:24:00] *** Parts: bob (b@host.net) (brb coffee)", "hdb", "#hdb", "2025-03-16");
        REQUIRE(p.has_value());
        CHECK(p->kind == EntryKind::part);
        CHECK(p->sender == "bob");
        CHECK(p->text == "bob left #hdb (brb coffee)");

        const auto q = LogStore::parse_text_line(
            "[14:25:00] *** Quits: carol (c@h) (Ping timeout: 240 seconds)", "hdb", "#hdb",
            "2025-03-16");
        REQUIRE(q.has_value());
        CHECK(q->kind == EntryKind::quit);
        CHECK(q->sender == "carol");
        CHECK(q->text == "carol quit (Ping timeout: 240 seconds)");

        const auto n = LogStore::parse_text_line("[14:26:00] *** alice is now known as alice_afk",
                                                 "hdb", "#hdb", "2025-03-16");
        REQUIRE(n.has_value());
        CHECK(n->kind == EntryKind::nick);
        CHECK(n->sender == "alice");
        CHECK(n->text == "alice is now known as alice_afk");

        const auto t = LogStore::parse_text_line(
            "[14:27:00] *** op changes topic to 'Welcome to 2025'", "hdb", "#hdb", "2025-03-16");
        REQUIRE(t.has_value());
        CHECK(t->kind == EntryKind::topic);
        CHECK(t->sender == "op");
        CHECK(t->text == "op changed topic to: Welcome to 2025");

        const auto md = LogStore::parse_text_line("[14:28:00] *** op sets mode: +o alice", "hdb",
                                                  "#hdb", "2025-03-16");
        REQUIRE(md.has_value());
        CHECK(md->kind == EntryKind::mode);
        CHECK(md->sender == "op");
        CHECK(md->text == "op sets mode +o alice");

        const auto k = LogStore::parse_text_line(
            "[14:29:00] *** spammer was kicked by op (no spam)", "hdb", "#hdb", "2025-03-16");
        REQUIRE(k.has_value());
        CHECK(k->kind == EntryKind::kick);
        CHECK(k->sender == "op");
        CHECK(k->text == "op kicked spammer (no spam)");
    }

    // 2. Multi-year ZNC daily logs + Nullex monthly log mixed in the same month.
    const auto dir1 = std::filesystem::temp_directory_path() / L"nullex_test_znc_logs_1";
    const auto dir2 = std::filesystem::temp_directory_path() / L"nullex_test_znc_logs_2";
    std::error_code ec;
    std::filesystem::remove_all(dir1, ec);
    std::filesystem::remove_all(dir2, ec);

    const auto znc_chan = dir2 / L"hdb" / L"#hdb";
    std::filesystem::create_directories(znc_chan, ec);
    {
        std::ofstream f1(znc_chan / L"2025-03-16.log", std::ios::binary);
        f1 << "[09:00:00] <alice> march 2025 line 1\n";
        f1 << "[09:05:00] <bob> march 2025 unique needle\n";

        std::ofstream f2(znc_chan / L"2026-03-20.log", std::ios::binary);
        f2 << "[10:00:00] <alice> march 2026 line 1\n";
        f2 << "[10:05:00] <bob> march 2026 line 2\n";

        std::ofstream f3(znc_chan / L"2026-04-01.log", std::ios::binary);
        f3 << "[11:00:00] <alice> april 1 shared line\n";
        f3 << "[11:05:00] <bob> april 1 second line\n";

        // Overlapping Nullex monthly log in the same month (should deduplicate 11:00:00 line).
        std::ofstream f4(znc_chan / L"2026-04.log", std::ios::binary);
        f4 << "[2026-04-01 11:00:00] <alice> april 1 shared line\n";
        f4 << "[2026-04-02 12:00:00] <giorgi> april 2 newer line\n";
    }

    ThreadPool pool(4);
    {
        LogStore logs(pool, dir1);
        CHECK(!logs.archive_info_sync("hdb", "#hdb").has_logs);

        // Live switch to custom ZNC log root directory.
        logs.set_root_dir(dir2);
        const auto info = logs.archive_info_sync("hdb", "#hdb");
        CHECK(info.has_logs);
        CHECK(info.oldest_date == "2025-03-16");
        CHECK(info.file_count == 4);

        // Page 1: latest 3 entries (april 2, april 1 second, april 1 shared — deduped!).
        const auto p1 = logs.load_history_sync("hdb", "#hdb", 3);
        REQUIRE(p1.entries.size() == 3);
        CHECK(p1.has_more == true);
        CHECK(p1.oldest_date == "2025-03-16");
        CHECK(p1.entries[0].text == "april 1 shared line");
        CHECK(p1.entries[1].text == "april 1 second line");
        CHECK(p1.entries[2].text == "april 2 newer line");

        // Page 2: next 3 strictly older than page 1's oldest entry.
        const auto p2 = logs.load_history_sync("hdb", "#hdb", 3, p1.entries.front().timestamp_ms);
        REQUIRE(p2.entries.size() == 3);
        CHECK(p2.has_more == true);
        CHECK(p2.entries[0].text == "march 2025 unique needle");
        CHECK(p2.entries[1].text == "march 2026 line 1");
        CHECK(p2.entries[2].text == "march 2026 line 2");

        // Page 3: remaining 1 entry -> has_more becomes false.
        const auto p3 = logs.load_history_sync("hdb", "#hdb", 3, p2.entries.front().timestamp_ms);
        REQUIRE(p3.entries.size() == 1);
        CHECK(p3.has_more == false);
        CHECK(p3.entries[0].text == "march 2025 line 1");

        // Load entire archive at once (limit == 0): all 7 unique entries in chronological order.
        const auto all = logs.load_history_sync("hdb", "#hdb", 0);
        REQUIRE(all.entries.size() == 7);
        CHECK(all.has_more == false);
        CHECK(all.truncated == false);
        CHECK(all.entries.front().text == "march 2025 line 1");
        CHECK(all.entries.back().text == "april 2 newer line");
        for (std::size_t i = 1; i < all.entries.size(); ++i) {
            CHECK(all.entries[i - 1].timestamp_ms < all.entries[i].timestamp_ms);
        }

        // Parallel Ctrl+F search also indexes ZNC daily .log files.
        SearchQuery q;
        q.text = "unique needle";
        q.network_id = "hdb";
        const auto hits = logs.search(std::move(q)).get();
        REQUIRE(hits.size() == 1);
        CHECK(hits[0].sender == "bob");
        CHECK(hits[0].target == "#hdb");
    }

    std::filesystem::remove_all(dir1, ec);
    std::filesystem::remove_all(dir2, ec);
}

TEST_CASE("LogStore load_history_until_sync loads target timestamp plus older context") {
    const auto dir = std::filesystem::temp_directory_path() / L"nullex_test_history_until";
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);

    const auto chan_dir = dir / L"hdb" / L"#hdb";
    std::filesystem::create_directories(chan_dir, ec);
    {
        std::ofstream f1(chan_dir / L"2025-03-16.log", std::ios::binary);
        f1 << "[09:00:00] <alice> march 2025 older 1\n";
        f1 << "[09:05:00] <bob> march 2025 older 2\n";

        std::ofstream f2(chan_dir / L"2026-03-20.log", std::ios::binary);
        f2 << "[10:00:00] <alice> march 2026 line 1\n";
        f2 << "[10:05:00] <bob> march 2026 line 2\n";

        std::ofstream f3(chan_dir / L"2026-04-01.log", std::ios::binary);
        f3 << "[11:00:00] <alice> april 2026 line 1\n";
        f3 << "[11:05:00] <bob> april 2026 line 2\n";
    }

    ThreadPool pool(4);
    {
        LogStore logs(pool, dir);
        const auto parsed_target =
            LogStore::parse_text_line("[10:05:00] <bob> march 2026 line 2", "hdb", "#hdb", "2026-03-20");
        REQUIRE(parsed_target.has_value());

        // Request history back to march 2026 line 2 plus 1 older context line.
        const auto page = logs.load_history_until_sync("hdb", "#hdb", parsed_target->timestamp_ms, 1);
        REQUIRE(page.entries.size() == 4);
        CHECK(page.has_more == true);
        CHECK(page.oldest_date == "2025-03-16");
        CHECK(page.entries[0].text == "march 2026 line 1");
        CHECK(page.entries[1].text == "march 2026 line 2");
        CHECK(page.entries[2].text == "april 2026 line 1");
        CHECK(page.entries[3].text == "april 2026 line 2");
        for (std::size_t i = 1; i < page.entries.size(); ++i) {
            CHECK(page.entries[i - 1].timestamp_ms < page.entries[i].timestamp_ms);
        }
    }

    std::filesystem::remove_all(dir, ec);
}
