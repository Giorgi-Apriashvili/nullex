#include <doctest/doctest.h>

#include "irc/format.hpp"
#include "irc/message.hpp"

#include <ostream>

using namespace nullex::irc;

TEST_CASE("IRC message parsing with IRCv3 tags and escaping") {
    const auto msg = parse_line(
        "@time=2026-12-12T17:26:23.000Z;msgid=abc123;+draft/reply=hello\\sworld\\:ok "
        ":alice!~a@libera/user/alice PRIVMSG #nullex :hello everyone\r\n");
    REQUIRE(msg.has_value());
    CHECK(msg->command == "PRIVMSG");
    CHECK(msg->prefix.nick == "alice");
    CHECK(msg->prefix.user == "~a");
    CHECK(msg->prefix.host == "libera/user/alice");
    CHECK(msg->tag("time") == "2026-12-12T17:26:23.000Z");
    CHECK(msg->tag("msgid") == "abc123");
    CHECK(msg->tag("+draft/reply") == "hello world;ok");
    REQUIRE(msg->params.size() == 2);
    CHECK(msg->param(0) == "#nullex");
    CHECK(msg->trailing() == "hello everyone");
    CHECK(msg->numeric() == 0);

    CHECK(escape_tag_value("a; b\\c\r\n") == "a\\:\\sb\\\\c\\r\\n");
    CHECK(unescape_tag_value("a\\:\\sb\\\\c\\r\\n") == "a; b\\c\r\n");
}

TEST_CASE("IRC numeric and wire formatting prevents CRLF injection") {
    const auto num = parse_line(":irc.libera.chat 001 giorgi :Welcome to Libera.Chat");
    REQUIRE(num.has_value());
    CHECK(num->numeric() == 1);
    CHECK(num->param(0) == "giorgi");

    const std::string wire =
        format_wire_line("PRIVMSG", {"#nullex", "hi there\r\nQUIT :injected"}, true);
    CHECK(wire == "PRIVMSG #nullex :hi thereQUIT :injected\r\n");
}

TEST_CASE("LineFramer splits fragmented streams cleanly") {
    LineFramer framer;
    CHECK(framer.feed("PING :tok").empty());
    auto l1 = framer.feed("en1\r\n:srv 001 me :hi\nPART");
    REQUIRE(l1.size() == 2);
    CHECK(l1[0] == "PING :token1");
    CHECK(l1[1] == ":srv 001 me :hi");
    auto l2 = framer.feed(" #test\r\n");
    REQUIRE(l2.size() == 1);
    CHECK(l2[0] == "PART #test");
}

TEST_CASE("mIRC formatting parser, stripping, and mention matcher") {
    const std::string raw = "\x02" "bold \x03" "04,01red\x0f normal \x04" "8efac4mint\x1d italic";
    const auto spans = parse_formatting(raw);
    REQUIRE(spans.size() == 5);
    CHECK(spans[0].bold);
    CHECK(spans[0].text == "bold ");
    CHECK(spans[1].fg == 4);
    CHECK(spans[1].bg == 1);
    CHECK(spans[1].text == "red");
    CHECK(!spans[2].bold);
    CHECK(spans[2].fg == -1);
    CHECK(spans[3].fg_hex == "#8efac4");
    CHECK(spans[4].italic);

    CHECK(strip_formatting(raw) == "bold red normal mint italic");

    CHECK(matches_highlight("hey giorgi, check this out", "giorgi"));
    CHECK(matches_highlight("GIORGI: ping", "giorgi"));
    CHECK(!matches_highlight("giorgio is here", "giorgi"));
    CHECK(matches_highlight("new nullex build", "alice", {"nullex"}));
}
