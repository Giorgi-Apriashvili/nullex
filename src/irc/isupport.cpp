#include "irc/isupport.hpp"

#include "core/util.hpp"

#include <charconv>

namespace nullex::irc {

ISupport::ISupport() {
    prefixes = {
        {'q', '~', 0},
        {'a', '&', 1},
        {'o', '@', 2},
        {'h', '%', 3},
        {'v', '+', 4},
    };
}

void ISupport::apply_numeric_005(const Message& msg) {
    // 005 <nick> <token1> <token2> ... :are supported by this server
    if (msg.params.size() < 2) return;
    const std::size_t last = msg.params.size() > 2 ? msg.params.size() - 1 : msg.params.size();
    for (std::size_t i = 1; i < last; ++i) {
        std::string_view tok = msg.params[i];
        if (tok.empty() || tok.front() == '-') continue;
        const std::size_t eq = tok.find('=');
        const std::string_view key = eq == std::string_view::npos ? tok : tok.substr(0, eq);
        const std::string_view val = eq == std::string_view::npos ? std::string_view{} : tok.substr(eq + 1);

        if (key == "NETWORK" && !val.empty()) {
            network = std::string(val);
        } else if (key == "CHANTYPES") {
            chantypes = std::string(val);
        } else if (key == "STATUSMSG") {
            statusmsg = std::string(val);
        } else if (key == "CASEMAPPING") {
            casemapping = core::iequals_ascii(val, "ascii") ? CaseMapping::ascii : CaseMapping::rfc1459;
        } else if (key == "PREFIX") {
            // Format: (qaohv)~&@%+
            const std::size_t close = val.find(')');
            if (!val.empty() && val.front() == '(' && close != std::string_view::npos) {
                const std::string_view modes = val.substr(1, close - 1);
                const std::string_view syms = val.substr(close + 1);
                if (modes.size() == syms.size()) {
                    prefixes.clear();
                    for (std::size_t k = 0; k < modes.size(); ++k) {
                        prefixes.push_back(PrefixSpec{modes[k], syms[k], static_cast<int>(k)});
                    }
                }
            }
        } else if (key == "CHANMODES") {
            const auto groups = core::split(val, ',');
            if (groups.size() >= 4) {
                chanmodes_a = std::string(groups[0]);
                chanmodes_b = std::string(groups[1]);
                chanmodes_c = std::string(groups[2]);
                chanmodes_d = std::string(groups[3]);
            }
        } else if (key == "NICKLEN" && !val.empty()) {
            int n = 0;
            if (std::from_chars(val.data(), val.data() + val.size(), n).ec == std::errc{} && n > 0) {
                nicklen = n;
            }
        } else if (key == "LINELEN" && !val.empty()) {
            int n = 0;
            if (std::from_chars(val.data(), val.data() + val.size(), n).ec == std::errc{} && n > 0) {
                linelen = n;
            }
        } else if (key == "CHATHISTORY" && !val.empty()) {
            int n = 0;
            if (std::from_chars(val.data(), val.data() + val.size(), n).ec == std::errc{} && n > 0) {
                chathistory_limit = n;
            }
        }
    }
}

bool ISupport::is_channel(std::string_view name) const {
    return !name.empty() && chantypes.find(name.front()) != std::string::npos;
}

std::string ISupport::casefold(std::string_view text) const {
    std::string out;
    out.reserve(text.size());
    for (char c : text) {
        if (c >= 'A' && c <= 'Z') {
            c = static_cast<char>(c - 'A' + 'a');
        } else if (casemapping == CaseMapping::rfc1459) {
            if (c == '[') c = '{';
            else if (c == ']') c = '}';
            else if (c == '\\') c = '|';
            else if (c == '~') c = '^';
        }
        out.push_back(c);
    }
    return out;
}

bool ISupport::equals_ci(std::string_view a, std::string_view b) const {
    if (a.size() != b.size()) return false;
    return casefold(a) == casefold(b);
}

bool ISupport::is_prefix_symbol(char c) const {
    for (const auto& p : prefixes) {
        if (p.symbol == c) return true;
    }
    return false;
}

int ISupport::prefix_rank(char symbol) const {
    for (const auto& p : prefixes) {
        if (p.symbol == symbol) return p.rank;
    }
    return 999;
}

char ISupport::mode_to_symbol(char mode) const {
    for (const auto& p : prefixes) {
        if (p.mode == mode) return p.symbol;
    }
    return '\0';
}

char ISupport::symbol_to_mode(char symbol) const {
    for (const auto& p : prefixes) {
        if (p.symbol == symbol) return p.mode;
    }
    return '\0';
}

bool ISupport::mode_takes_param(char mode, bool adding) const {
    if (mode_to_symbol(mode) != '\0') return true;
    if (chanmodes_a.find(mode) != std::string::npos) return true;
    if (chanmodes_b.find(mode) != std::string::npos) return true;
    if (adding && chanmodes_c.find(mode) != std::string::npos) return true;
    return false;
}

} // namespace nullex::irc
