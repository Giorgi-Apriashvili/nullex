#include <doctest/doctest.h>

#include "irc/commands.hpp"
#include "irc/isupport.hpp"

using namespace nullex::irc;

TEST_CASE("ISupport parses 005 tokens and RFC1459 casemapping") {
    ISupport isup;
    const auto m = parse_line(
        ":irc.libera.chat 005 giorgi CHANTYPES=# PREFIX=(ov)@+ "
        "CHANMODES=eIbq,k,flj,CFLMPQScgimnprstuz NETWORK=Libera.Chat CASEMAPPING=rfc1459 "
        "CHATHISTORY=100 :are supported by this server");
    REQUIRE(m.has_value());
    isup.apply_numeric_005(*m);

    CHECK(isup.network == "Libera.Chat");
    CHECK(isup.is_channel("#nullex"));
    CHECK(!isup.is_channel("&local"));
    CHECK(isup.equals_ci("Alice[afk]", "alice{AFK}"));
    CHECK(isup.mode_to_symbol('o') == '@');
    CHECK(isup.mode_to_symbol('v') == '+');
    CHECK(isup.prefix_rank('@') < isup.prefix_rank('+'));
    CHECK(isup.mode_takes_param('k', true));
    CHECK(isup.mode_takes_param('l', true));
    CHECK(!isup.mode_takes_param('l', false));
    CHECK(!isup.mode_takes_param('n', true));
    CHECK(isup.chathistory_limit == 100);
}

TEST_CASE("Slash command translator and CTCP framing") {
    const auto plain = translate_input("hello world", "#nullex");
    CHECK(plain.kind == CommandActionKind::send_wire);
    REQUIRE(plain.wire_lines.size() == 1);
    CHECK(plain.wire_lines[0] == "PRIVMSG #nullex :hello world\r\n");
    CHECK(plain.echo_privmsg);

    const auto escaped = translate_input("//not-a-command", "#nullex");
    CHECK(escaped.wire_lines[0] == "PRIVMSG #nullex :/not-a-command\r\n");

    const auto join = translate_input("/j cpp secret", "*status");
    CHECK(join.wire_lines[0] == "JOIN #cpp secret\r\n");

    const auto me = translate_input("/me builds Nullex", "#nullex");
    CHECK(me.is_action);
    CHECK(me.wire_lines[0] == "PRIVMSG #nullex :\x01" "ACTION builds Nullex\x01\r\n");

    const auto ctcp = parse_ctcp("\x01" "ACTION builds Nullex\x01");
    REQUIRE(ctcp.has_value());
    CHECK(ctcp->command == "ACTION");
    CHECK(ctcp->params == "builds Nullex");

    const auto ban = translate_input("/ban troll", "#nullex");
    CHECK(ban.wire_lines[0] == "MODE #nullex +b troll!*@*\r\n");

    const auto query = translate_input("/q bob hey", "#nullex");
    CHECK(query.kind == CommandActionKind::open_query);
    CHECK(query.target == "bob");
    REQUIRE(query.wire_lines.size() == 1);

    CHECK(translate_input("/motd", "*status").wire_lines[0] == "MOTD\r\n");
    CHECK(translate_input("/version", "*status").wire_lines[0] == "VERSION\r\n");
    CHECK(translate_input("/ns identify pass", "*status").wire_lines[0] ==
          "PRIVMSG NickServ :identify pass\r\n");
    CHECK(translate_input("/znc listmods", "*status").wire_lines[0] == "ZNC listmods\r\n");
    const auto cyc = translate_input("/cycle", "#nullex");
    REQUIRE(cyc.wire_lines.size() == 2);
    CHECK(cyc.wire_lines[0] == "PART #nullex\r\n");
    CHECK(cyc.wire_lines[1] == "JOIN #nullex\r\n");

    const auto bad = translate_input("/nonexistent", "#nullex");
    CHECK(bad.kind == CommandActionKind::error);
}
