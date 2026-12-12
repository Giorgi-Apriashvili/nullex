#pragma once

#include "irc/message.hpp"

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace nullex::irc {

enum class CaseMapping { rfc1459, ascii };

struct PrefixSpec {
    char mode = '\0';   // e.g. 'o'
    char symbol = '\0'; // e.g. '@'
    int rank = 0;       // lower = higher privilege
};

// Parsed server capabilities advertised via 005 RPL_ISUPPORT.
class ISupport {
public:
    ISupport();

    void apply_numeric_005(const Message& msg);

    [[nodiscard]] bool is_channel(std::string_view name) const;
    [[nodiscard]] std::string casefold(std::string_view text) const;
    [[nodiscard]] bool equals_ci(std::string_view a, std::string_view b) const;

    [[nodiscard]] bool is_prefix_symbol(char c) const;
    [[nodiscard]] int prefix_rank(char symbol) const;
    [[nodiscard]] char mode_to_symbol(char mode) const;
    [[nodiscard]] char symbol_to_mode(char symbol) const;
    [[nodiscard]] bool mode_takes_param(char mode, bool adding) const;

    std::string network;
    std::string chantypes = "#&";
    std::string statusmsg;
    CaseMapping casemapping = CaseMapping::rfc1459;
    std::vector<PrefixSpec> prefixes;
    std::string chanmodes_a = "b";   // list modes (always take param)
    std::string chanmodes_b = "k";   // always take param
    std::string chanmodes_c = "l";   // take param only when set (+)
    std::string chanmodes_d = "imnpst"; // never take param
    int nicklen = 30;
    int linelen = 512;
    int chathistory_limit = 0;
};

} // namespace nullex::irc
