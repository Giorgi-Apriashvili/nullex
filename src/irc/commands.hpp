#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace nullex::irc {

struct CtcpMessage {
    std::string command; // uppercase, e.g. "ACTION", "VERSION", "PING"
    std::string params;
};

[[nodiscard]] std::optional<CtcpMessage> parse_ctcp(std::string_view text);
[[nodiscard]] std::string format_ctcp(std::string_view command, std::string_view params = {});

enum class CommandActionKind {
    send_wire,
    open_query,
    close_buffer,
    clear_buffer,
    disconnect,
    reconnect,
    ignore_nick,
    unignore_nick,
    help,
    error,
};

struct CommandResult {
    CommandActionKind kind = CommandActionKind::send_wire;
    std::vector<std::string> wire_lines;
    std::string target;      // query nick, ignore nick, etc.
    std::string local_text;  // local feedback, echo text, or error description
    bool is_action = false;  // /me echo marker
    bool echo_privmsg = false; // echo sent PRIVMSG/ACTION when server lacks echo-message
    std::string echo_target;
    std::string echo_body;
};

// Translates user input from a chat buffer into IRC wire lines or local client actions.
[[nodiscard]] CommandResult translate_input(std::string_view raw_input,
                                            std::string_view active_target,
                                            std::string_view default_quit_msg = "Nullex — zero noise, pure relay");

[[nodiscard]] std::string help_summary();

} // namespace nullex::irc
