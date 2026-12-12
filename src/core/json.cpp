#include "core/json.hpp"

#include <charconv>
#include <cmath>
#include <format>

namespace nullex::core::json {

namespace {

void append_utf8(std::string& out, std::uint32_t cp) {
    if (cp <= 0x7F) {
        out.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7FF) {
        out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp <= 0xFFFF) {
        out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp <= 0x10FFFF) {
        out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
}

class Parser {
public:
    explicit Parser(std::string_view src) : src_(src) {}

    Result<Value> parse_root() {
        skip_ws();
        auto val = parse_value(0);
        if (!val) return val;
        skip_ws();
        if (pos_ != src_.size()) return failf("trailing garbage at offset {}", pos_);
        return val;
    }

private:
    static constexpr int max_depth = 128;

    void skip_ws() {
        while (pos_ < src_.size()) {
            const char c = src_[pos_];
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
                ++pos_;
            } else {
                break;
            }
        }
    }

    Result<Value> parse_value(int depth) {
        if (depth > max_depth) return fail("JSON nesting depth exceeded");
        skip_ws();
        if (pos_ >= src_.size()) return fail("unexpected end of JSON");
        const char c = src_[pos_];
        if (c == '{') return parse_object(depth + 1);
        if (c == '[') return parse_array(depth + 1);
        if (c == '"') {
            auto s = parse_string();
            if (!s) return std::unexpected(s.error());
            return Value::string(std::move(*s));
        }
        if (c == 't') return parse_literal("true", Value::boolean(true));
        if (c == 'f') return parse_literal("false", Value::boolean(false));
        if (c == 'n') return parse_literal("null", Value::null());
        if (c == '-' || (c >= '0' && c <= '9')) return parse_number();
        return failf("unexpected character '{}' at offset {}", c, pos_);
    }

    Result<Value> parse_literal(std::string_view lit, Value val) {
        if (src_.substr(pos_, lit.size()) != lit) {
            return failf("expected '{}' at offset {}", lit, pos_);
        }
        pos_ += lit.size();
        return val;
    }

    Result<std::uint16_t> parse_hex4() {
        if (pos_ + 4 > src_.size()) return fail("truncated unicode escape");
        std::uint16_t out = 0;
        for (int i = 0; i < 4; ++i) {
            const char c = src_[pos_++];
            out <<= 4;
            if (c >= '0' && c <= '9') out |= static_cast<std::uint16_t>(c - '0');
            else if (c >= 'a' && c <= 'f') out |= static_cast<std::uint16_t>(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') out |= static_cast<std::uint16_t>(c - 'A' + 10);
            else return fail("invalid hex digit in unicode escape");
        }
        return out;
    }

    Result<std::string> parse_string() {
        ++pos_; // skip opening '"'
        std::string out;
        while (pos_ < src_.size()) {
            const char c = src_[pos_++];
            if (c == '"') return out;
            if (static_cast<unsigned char>(c) < 0x20) {
                return fail("unescaped control character in JSON string");
            }
            if (c != '\\') {
                out.push_back(c);
                continue;
            }
            if (pos_ >= src_.size()) return fail("truncated escape in JSON string");
            const char esc = src_[pos_++];
            switch (esc) {
            case '"': out.push_back('"'); break;
            case '\\': out.push_back('\\'); break;
            case '/': out.push_back('/'); break;
            case 'b': out.push_back('\b'); break;
            case 'f': out.push_back('\f'); break;
            case 'n': out.push_back('\n'); break;
            case 'r': out.push_back('\r'); break;
            case 't': out.push_back('\t'); break;
            case 'u': {
                auto hi = parse_hex4();
                if (!hi) return std::unexpected(hi.error());
                std::uint32_t cp = *hi;
                if (cp >= 0xD800 && cp <= 0xDBFF) {
                    if (pos_ + 2 > src_.size() || src_[pos_] != '\\' || src_[pos_ + 1] != 'u') {
                        return fail("missing low surrogate in JSON string");
                    }
                    pos_ += 2;
                    auto lo = parse_hex4();
                    if (!lo) return std::unexpected(lo.error());
                    if (*lo < 0xDC00 || *lo > 0xDFFF) return fail("invalid low surrogate");
                    cp = 0x10000u + ((cp - 0xD800u) << 10) + (*lo - 0xDC00u);
                }
                append_utf8(out, cp);
                break;
            }
            default: return failf("invalid escape '\\{}' in JSON string", esc);
            }
        }
        return fail("unterminated JSON string");
    }

    Result<Value> parse_number() {
        const std::size_t start = pos_;
        if (src_[pos_] == '-') ++pos_;
        if (pos_ >= src_.size()) return fail("invalid JSON number");
        if (src_[pos_] == '0') {
            ++pos_;
        } else if (src_[pos_] >= '1' && src_[pos_] <= '9') {
            while (pos_ < src_.size() && src_[pos_] >= '0' && src_[pos_] <= '9') ++pos_;
        } else {
            return fail("invalid JSON number");
        }
        bool is_float = false;
        if (pos_ < src_.size() && src_[pos_] == '.') {
            is_float = true;
            ++pos_;
            if (pos_ >= src_.size() || src_[pos_] < '0' || src_[pos_] > '9') {
                return fail("invalid JSON fractional number");
            }
            while (pos_ < src_.size() && src_[pos_] >= '0' && src_[pos_] <= '9') ++pos_;
        }
        if (pos_ < src_.size() && (src_[pos_] == 'e' || src_[pos_] == 'E')) {
            is_float = true;
            ++pos_;
            if (pos_ < src_.size() && (src_[pos_] == '+' || src_[pos_] == '-')) ++pos_;
            if (pos_ >= src_.size() || src_[pos_] < '0' || src_[pos_] > '9') {
                return fail("invalid JSON exponent");
            }
            while (pos_ < src_.size() && src_[pos_] >= '0' && src_[pos_] <= '9') ++pos_;
        }
        const std::string_view token = src_.substr(start, pos_ - start);
        if (!is_float) {
            std::int64_t v = 0;
            const auto [p, ec] = std::from_chars(token.data(), token.data() + token.size(), v);
            if (ec == std::errc{} && p == token.data() + token.size()) return Value::integer(v);
        }
        double d = 0.0;
        const auto [p, ec] = std::from_chars(token.data(), token.data() + token.size(), d);
        if (ec != std::errc{} || p != token.data() + token.size() || !std::isfinite(d)) {
            return fail("JSON number out of range");
        }
        return Value::number(d);
    }

    Result<Value> parse_array(int depth) {
        ++pos_; // skip '['
        Value arr = Value::array();
        skip_ws();
        if (pos_ < src_.size() && src_[pos_] == ']') {
            ++pos_;
            return arr;
        }
        for (;;) {
            auto elem = parse_value(depth);
            if (!elem) return elem;
            arr.array_val.push_back(std::move(*elem));
            skip_ws();
            if (pos_ >= src_.size()) return fail("unterminated JSON array");
            if (src_[pos_] == ']') {
                ++pos_;
                return arr;
            }
            if (src_[pos_] != ',') return fail("expected ',' or ']' in JSON array");
            ++pos_;
        }
    }

    Result<Value> parse_object(int depth) {
        ++pos_; // skip '{'
        Value obj = Value::object();
        skip_ws();
        if (pos_ < src_.size() && src_[pos_] == '}') {
            ++pos_;
            return obj;
        }
        for (;;) {
            skip_ws();
            if (pos_ >= src_.size() || src_[pos_] != '"') {
                return fail("expected string key in JSON object");
            }
            auto key = parse_string();
            if (!key) return std::unexpected(key.error());
            skip_ws();
            if (pos_ >= src_.size() || src_[pos_] != ':') {
                return fail("expected ':' after JSON object key");
            }
            ++pos_;
            auto val = parse_value(depth);
            if (!val) return val;
            obj.object_val.insert_or_assign(std::move(*key), std::move(*val));
            skip_ws();
            if (pos_ >= src_.size()) return fail("unterminated JSON object");
            if (src_[pos_] == '}') {
                ++pos_;
                return obj;
            }
            if (src_[pos_] != ',') return fail("expected ',' or '}' in JSON object");
            ++pos_;
        }
    }

    std::string_view src_;
    std::size_t pos_ = 0;
};

void write_escaped(std::string& out, std::string_view s) {
    out.push_back('"');
    for (unsigned char c : s) {
        switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\b': out += "\\b"; break;
        case '\f': out += "\\f"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (c < 0x20) {
                out += std::format("\\u{:04x}", static_cast<unsigned>(c));
            } else {
                out.push_back(static_cast<char>(c));
            }
            break;
        }
    }
    out.push_back('"');
}

void write_value(std::string& out, const Value& v, bool pretty, int indent) {
    auto newline_indent = [&](int level) {
        out.push_back('\n');
        out.append(static_cast<std::size_t>(level * 2), ' ');
    };
    switch (v.kind) {
    case Value::Kind::null_v: out += "null"; break;
    case Value::Kind::bool_v: out += v.bool_val ? "true" : "false"; break;
    case Value::Kind::int_v: out += std::format("{}", v.int_val); break;
    case Value::Kind::double_v:
        if (std::isfinite(v.double_val)) out += std::format("{}", v.double_val);
        else out += "null";
        break;
    case Value::Kind::string_v: write_escaped(out, v.string_val); break;
    case Value::Kind::array_v:
        out.push_back('[');
        if (!v.array_val.empty()) {
            for (std::size_t i = 0; i < v.array_val.size(); ++i) {
                if (i > 0) out.push_back(',');
                if (pretty) newline_indent(indent + 1);
                write_value(out, v.array_val[i], pretty, indent + 1);
            }
            if (pretty) newline_indent(indent);
        }
        out.push_back(']');
        break;
    case Value::Kind::object_v:
        out.push_back('{');
        if (!v.object_val.empty()) {
            bool first = true;
            for (const auto& [k, val] : v.object_val) {
                if (!first) out.push_back(',');
                first = false;
                if (pretty) newline_indent(indent + 1);
                write_escaped(out, k);
                out.push_back(':');
                if (pretty) out.push_back(' ');
                write_value(out, val, pretty, indent + 1);
            }
            if (pretty) newline_indent(indent);
        }
        out.push_back('}');
        break;
    }
}

} // namespace

Result<Value> parse(std::string_view text) {
    Parser p(text);
    return p.parse_root();
}

std::string stringify(const Value& v, bool pretty) {
    std::string out;
    out.reserve(128);
    write_value(out, v, pretty, 0);
    return out;
}

} // namespace nullex::core::json
