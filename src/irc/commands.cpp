#include "irc/commands.hpp"

#include "core/util.hpp"
#include "irc/message.hpp"

#include <format>

namespace nullex::irc {

std::optional<CtcpMessage> parse_ctcp(std::string_view text) {
    if (text.size() < 2 || text.front() != '\x01') return std::nullopt;
    text.remove_prefix(1);
    if (!text.empty() && text.back() == '\x01') text.remove_suffix(1);
    if (text.empty()) return std::nullopt;

    const std::size_t sp = text.find(' ');
    const std::string_view cmd = sp == std::string_view::npos ? text : text.substr(0, sp);
    const std::string_view params = sp == std::string_view::npos ? std::string_view{} : text.substr(sp + 1);

    CtcpMessage out;
    out.command.reserve(cmd.size());
    for (char c : cmd) {
        if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
        out.command.push_back(c);
    }
    out.params = std::string(params);
    return out;
}

std::string format_ctcp(std::string_view command, std::string_view params) {
    std::string out;
    out.push_back('\x01');
    out += sanitize_wire_field(command);
    if (!params.empty()) {
        out.push_back(' ');
        out += sanitize_wire_field(params);
    }
    out.push_back('\x01');
    return out;
}

namespace {

std::pair<std::string_view, std::string_view> pop_token(std::string_view s) {
    while (!s.empty() && s.front() == ' ') s.remove_prefix(1);
    const std::size_t sp = s.find(' ');
    if (sp == std::string_view::npos) return {s, {}};
    std::string_view rest = s.substr(sp + 1);
    while (!rest.empty() && rest.front() == ' ') rest.remove_prefix(1);
    return {s.substr(0, sp), rest};
}

CommandResult make_error(std::string msg) {
    CommandResult r;
    r.kind = CommandActionKind::error;
    r.local_text = std::move(msg);
    return r;
}

bool is_status_target(std::string_view t) { return t.empty() || t == "*status"; }

} // namespace

CommandResult translate_input(std::string_view raw_input, std::string_view active_target,
                              std::string_view default_quit_msg) {
    // Strip trailing CR/LF only; preserve intentional spaces inside chat messages.
    while (!raw_input.empty() && (raw_input.back() == '\r' || raw_input.back() == '\n')) {
        raw_input.remove_suffix(1);
    }
    if (raw_input.empty()) return make_error("Empty message");

    // Plain chat message (or "//..." escaped literal leading slash).
    if (raw_input.front() != '/' || raw_input.starts_with("//")) {
        if (is_status_target(active_target)) {
            return make_error("Join a channel (/join #channel) or open a DM (/query nick) to chat.");
        }
        const std::string_view body = raw_input.starts_with("//") ? raw_input.substr(1) : raw_input;
        CommandResult r;
        r.kind = CommandActionKind::send_wire;
        r.wire_lines.push_back(format_wire_line("PRIVMSG", {active_target, body}, true));
        r.echo_privmsg = true;
        r.echo_target = std::string(active_target);
        r.echo_body = std::string(body);
        return r;
    }

    const auto [raw_cmd, rest] = pop_token(raw_input.substr(1));
    const std::string cmd = core::to_lower_ascii(raw_cmd);

    if (cmd == "join" || cmd == "j") {
        const auto [chan, key] = pop_token(rest);
        if (chan.empty()) return make_error("Usage: /join #channel [key]");
        std::string target(chan);
        if (target.front() != '#' && target.front() != '&') target.insert(target.begin(), '#');
        CommandResult r;
        if (key.empty()) r.wire_lines.push_back(format_wire_line("JOIN", {target}));
        else r.wire_lines.push_back(format_wire_line("JOIN", {target, key}));
        return r;
    }

    if (cmd == "part" || cmd == "p" || cmd == "leave") {
        auto [first, reason] = pop_token(rest);
        std::string chan;
        std::string msg;
        if (!first.empty() && (first.front() == '#' || first.front() == '&')) {
            chan = std::string(first);
            msg = std::string(reason);
        } else {
            if (is_status_target(active_target)) return make_error("Usage: /part [#channel] [reason]");
            chan = std::string(active_target);
            msg = std::string(rest);
        }
        CommandResult r;
        if (msg.empty()) r.wire_lines.push_back(format_wire_line("PART", {chan}));
        else r.wire_lines.push_back(format_wire_line("PART", {chan, msg}, true));
        return r;
    }

    if (cmd == "msg" || cmd == "m") {
        const auto [target, body] = pop_token(rest);
        if (target.empty() || body.empty()) return make_error("Usage: /msg <target> <message>");
        CommandResult r;
        r.wire_lines.push_back(format_wire_line("PRIVMSG", {target, body}, true));
        r.echo_privmsg = true;
        r.echo_target = std::string(target);
        r.echo_body = std::string(body);
        return r;
    }

    if (cmd == "query" || cmd == "q") {
        const auto [nick, body] = pop_token(rest);
        if (nick.empty()) return make_error("Usage: /query <nick> [message]");
        CommandResult r;
        r.kind = CommandActionKind::open_query;
        r.target = std::string(nick);
        if (!body.empty()) {
            r.wire_lines.push_back(format_wire_line("PRIVMSG", {nick, body}, true));
            r.echo_privmsg = true;
            r.echo_target = std::string(nick);
            r.echo_body = std::string(body);
        }
        return r;
    }

    if (cmd == "notice") {
        const auto [target, body] = pop_token(rest);
        if (target.empty() || body.empty()) return make_error("Usage: /notice <target> <message>");
        CommandResult r;
        r.wire_lines.push_back(format_wire_line("NOTICE", {target, body}, true));
        return r;
    }

    if (cmd == "me") {
        if (is_status_target(active_target) || rest.empty()) {
            return make_error("Usage: /me <action>");
        }
        const std::string ctcp = format_ctcp("ACTION", rest);
        CommandResult r;
        r.wire_lines.push_back(format_wire_line("PRIVMSG", {active_target, ctcp}, true));
        r.echo_privmsg = true;
        r.is_action = true;
        r.echo_target = std::string(active_target);
        r.echo_body = std::string(rest);
        return r;
    }

    if (cmd == "nick") {
        const auto [nick, _] = pop_token(rest);
        if (nick.empty()) return make_error("Usage: /nick <new_nick>");
        CommandResult r;
        r.wire_lines.push_back(format_wire_line("NICK", {nick}));
        return r;
    }

    if (cmd == "topic") {
        if (is_status_target(active_target)) return make_error("Usage: /topic [new topic]");
        CommandResult r;
        if (rest.empty()) r.wire_lines.push_back(format_wire_line("TOPIC", {active_target}));
        else r.wire_lines.push_back(format_wire_line("TOPIC", {active_target, rest}, true));
        return r;
    }

    if (cmd == "kick") {
        if (is_status_target(active_target)) return make_error("Usage: /kick <nick> [reason]");
        const auto [nick, reason] = pop_token(rest);
        if (nick.empty()) return make_error("Usage: /kick <nick> [reason]");
        CommandResult r;
        if (reason.empty()) r.wire_lines.push_back(format_wire_line("KICK", {active_target, nick}));
        else r.wire_lines.push_back(format_wire_line("KICK", {active_target, nick, reason}, true));
        return r;
    }

    if (cmd == "ban" || cmd == "unban" || cmd == "op" || cmd == "deop" || cmd == "voice" ||
        cmd == "devoice") {
        if (is_status_target(active_target)) return make_error(std::format("Usage: /{} <nick/mask>", cmd));
        const auto [who, _] = pop_token(rest);
        if (who.empty()) return make_error(std::format("Usage: /{} <nick/mask>", cmd));
        std::string_view mode = "+o";
        std::string arg(who);
        if (cmd == "ban") {
            mode = "+b";
            if (arg.find('!') == std::string::npos && arg.find('@') == std::string::npos) {
                arg += "!*@*";
            }
        } else if (cmd == "unban") {
            mode = "-b";
        } else if (cmd == "deop") {
            mode = "-o";
        } else if (cmd == "voice") {
            mode = "+v";
        } else if (cmd == "devoice") {
            mode = "-v";
        }
        CommandResult r;
        r.wire_lines.push_back(format_wire_line("MODE", {active_target, mode, arg}));
        return r;
    }

    if (cmd == "mode") {
        if (rest.empty()) {
            if (is_status_target(active_target)) return make_error("Usage: /mode <target> [modes]");
            CommandResult r;
            r.wire_lines.push_back(format_wire_line("MODE", {active_target}));
            return r;
        }
        const auto [first, tail] = pop_token(rest);
        CommandResult r;
        if (!first.empty() && (first.front() == '+' || first.front() == '-') &&
            !is_status_target(active_target)) {
            if (tail.empty()) r.wire_lines.push_back(format_wire_line("MODE", {active_target, first}));
            else r.wire_lines.push_back(std::format("MODE {} {} {}\r\n", sanitize_wire_field(active_target),
                                                    sanitize_wire_field(first), sanitize_wire_field(tail)));
        } else {
            r.wire_lines.push_back(std::format("MODE {}\r\n", sanitize_wire_field(rest)));
        }
        return r;
    }

    if (cmd == "whois" || cmd == "wi") {
        const auto [nick, _] = pop_token(rest);
        if (nick.empty()) return make_error("Usage: /whois <nick>");
        CommandResult r;
        r.wire_lines.push_back(format_wire_line("WHOIS", {nick}));
        return r;
    }

    if (cmd == "who") {
        const std::string_view target = rest.empty() ? active_target : rest;
        if (is_status_target(target)) return make_error("Usage: /who <mask|#channel>");
        CommandResult r;
        r.wire_lines.push_back(format_wire_line("WHO", {target}));
        return r;
    }

    if (cmd == "whowas") {
        const auto [nick, _] = pop_token(rest);
        if (nick.empty()) return make_error("Usage: /whowas <nick>");
        CommandResult r;
        r.wire_lines.push_back(format_wire_line("WHOWAS", {nick}));
        return r;
    }

    if (cmd == "invite") {
        const auto [nick, chan] = pop_token(rest);
        const std::string_view target = chan.empty() ? active_target : chan;
        if (nick.empty() || is_status_target(target)) return make_error("Usage: /invite <nick> [#channel]");
        CommandResult r;
        r.wire_lines.push_back(format_wire_line("INVITE", {nick, target}));
        return r;
    }

    if (cmd == "away") {
        CommandResult r;
        if (rest.empty()) r.wire_lines.push_back("AWAY\r\n");
        else r.wire_lines.push_back(format_wire_line("AWAY", {rest}, true));
        return r;
    }

    if (cmd == "back") {
        CommandResult r;
        r.wire_lines.push_back("AWAY\r\n");
        return r;
    }

    if (cmd == "names") {
        const std::string_view target = rest.empty() ? active_target : rest;
        if (is_status_target(target)) return make_error("Usage: /names #channel");
        CommandResult r;
        r.wire_lines.push_back(format_wire_line("NAMES", {target}));
        return r;
    }

    if (cmd == "list") {
        CommandResult r;
        if (rest.empty()) r.wire_lines.push_back("LIST\r\n");
        else r.wire_lines.push_back(format_wire_line("LIST", {rest}));
        return r;
    }

    if (cmd == "raw" || cmd == "quote") {
        if (rest.empty()) return make_error("Usage: /raw <IRC command>");
        CommandResult r;
        r.wire_lines.push_back(sanitize_wire_field(rest) + "\r\n");
        return r;
    }

    if (cmd == "quit" || cmd == "disconnect") {
        const std::string_view msg = rest.empty() ? default_quit_msg : rest;
        CommandResult r;
        r.kind = CommandActionKind::disconnect;
        r.wire_lines.push_back(format_wire_line("QUIT", {msg}, true));
        return r;
    }

    if (cmd == "reconnect") {
        CommandResult r;
        r.kind = CommandActionKind::reconnect;
        return r;
    }

    if (cmd == "clear") {
        CommandResult r;
        r.kind = CommandActionKind::clear_buffer;
        return r;
    }

    if (cmd == "close") {
        CommandResult r;
        r.kind = CommandActionKind::close_buffer;
        return r;
    }

    if (cmd == "ignore") {
        const auto [nick, _] = pop_token(rest);
        if (nick.empty()) return make_error("Usage: /ignore <nick>");
        CommandResult r;
        r.kind = CommandActionKind::ignore_nick;
        r.target = std::string(nick);
        return r;
    }

    if (cmd == "unignore") {
        const auto [nick, _] = pop_token(rest);
        if (nick.empty()) return make_error("Usage: /unignore <nick>");
        CommandResult r;
        r.kind = CommandActionKind::unignore_nick;
        r.target = std::string(nick);
        return r;
    }

    if (cmd == "ctcp") {
        const auto [target, tail] = pop_token(rest);
        const auto [ctcp_cmd, ctcp_arg] = pop_token(tail);
        if (target.empty() || ctcp_cmd.empty()) return make_error("Usage: /ctcp <nick> <CMD> [args]");
        CommandResult r;
        r.wire_lines.push_back(format_wire_line("PRIVMSG", {target, format_ctcp(ctcp_cmd, ctcp_arg)}, true));
        return r;
    }

    if (cmd == "ping") {
        const auto [target, _] = pop_token(rest);
        CommandResult r;
        const std::string ts = std::to_string(core::now_epoch_ms());
        if (target.empty()) {
            r.wire_lines.push_back(format_wire_line("PING", {ts}, true));
        } else {
            r.wire_lines.push_back(format_wire_line("PRIVMSG", {target, format_ctcp("PING", ts)}, true));
        }
        return r;
    }

    if (cmd == "version") {
        const auto [target, _] = pop_token(rest);
        CommandResult r;
        if (target.empty()) {
            r.wire_lines.push_back("VERSION\r\n");
        } else {
            r.wire_lines.push_back(format_wire_line("PRIVMSG", {target, format_ctcp("VERSION")}, true));
        }
        return r;
    }

    if (cmd == "motd" || cmd == "lusers" || cmd == "info" || cmd == "time" || cmd == "links" ||
        cmd == "stats" || cmd == "admin" || cmd == "rules") {
        std::string upper;
        upper.reserve(cmd.size());
        for (char c : cmd) upper.push_back(static_cast<char>(c - 'a' + 'A'));
        CommandResult r;
        if (rest.empty()) r.wire_lines.push_back(upper + "\r\n");
        else r.wire_lines.push_back(std::format("{} {}\r\n", upper, sanitize_wire_field(rest)));
        return r;
    }

    if (cmd == "cycle" || cmd == "hop") {
        const auto [chan, _] = pop_token(rest);
        const std::string_view target = chan.empty() ? active_target : chan;
        if (is_status_target(target)) return make_error("Usage: /cycle [#channel]");
        CommandResult r;
        r.wire_lines.push_back(format_wire_line("PART", {target}));
        r.wire_lines.push_back(format_wire_line("JOIN", {target}));
        return r;
    }

    if (cmd == "ns" || cmd == "nickserv" || cmd == "cs" || cmd == "chanserv" || cmd == "ms" ||
        cmd == "memoserv" || cmd == "hs" || cmd == "hostserv") {
        if (rest.empty()) return make_error(std::format("Usage: /{} <command>", cmd));
        std::string_view service = "NickServ";
        if (cmd == "cs" || cmd == "chanserv") service = "ChanServ";
        else if (cmd == "ms" || cmd == "memoserv") service = "MemoServ";
        else if (cmd == "hs" || cmd == "hostserv") service = "HostServ";
        CommandResult r;
        r.wire_lines.push_back(format_wire_line("PRIVMSG", {service, rest}, true));
        return r;
    }

    if (cmd == "znc") {
        if (rest.empty()) return make_error("Usage: /znc <command>");
        CommandResult r;
        r.wire_lines.push_back(std::format("ZNC {}\r\n", sanitize_wire_field(rest)));
        return r;
    }

    if (cmd == "chathistory") {
        if (is_status_target(active_target)) return make_error("Open a channel or DM for /chathistory");
        const auto [count, _] = pop_token(rest);
        const std::string_view lim = count.empty() ? "50" : count;
        CommandResult r;
        r.wire_lines.push_back(format_wire_line("CHATHISTORY", {"LATEST", active_target, "*", lim}));
        return r;
    }

    if (cmd == "help") {
        CommandResult r;
        r.kind = CommandActionKind::help;
        r.local_text = help_summary();
        return r;
    }

    return make_error(std::format("Unknown command '/{}'. Type /help for available commands.", cmd));
}

std::string help_summary() {
    return "Commands: /join #ch [key], /part [#ch] [msg], /cycle [#ch], /msg <to> <text>, "
           "/query <nick> [text], /me <action>, /notice <to> <text>, /nick <name>, /topic [text], "
           "/whois <nick>, /who [target], /invite <nick> [#ch], /kick <nick> [msg], /ban <nick>, "
           "/unban <mask>, /op /deop /voice /devoice <nick>, /mode [args], /away [msg], /back, "
           "/motd, /lusers, /time, /info, /stats, /version [nick], /ns /cs /ms /hs /znc <args>, "
           "/chathistory [N], /ignore /unignore <nick>, /ctcp <nick> <cmd>, /raw <line>, "
           "/clear, /close, /reconnect, /disconnect, /quit [msg]";
}

} // namespace nullex::irc
