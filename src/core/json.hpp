#pragma once

#include "core/util.hpp"

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace nullex::core::json {

struct Value {
    enum class Kind { null_v, bool_v, int_v, double_v, string_v, array_v, object_v };

    Kind kind = Kind::null_v;
    bool bool_val = false;
    std::int64_t int_val = 0;
    double double_val = 0.0;
    std::string string_val;
    std::vector<Value> array_val;
    std::map<std::string, Value, std::less<>> object_val;

    static Value null() { return Value{}; }
    static Value boolean(bool v) {
        Value out;
        out.kind = Kind::bool_v;
        out.bool_val = v;
        return out;
    }
    static Value integer(std::int64_t v) {
        Value out;
        out.kind = Kind::int_v;
        out.int_val = v;
        return out;
    }
    static Value number(double v) {
        Value out;
        out.kind = Kind::double_v;
        out.double_val = v;
        return out;
    }
    static Value string(std::string v) {
        Value out;
        out.kind = Kind::string_v;
        out.string_val = std::move(v);
        return out;
    }
    static Value array(std::vector<Value> items = {}) {
        Value out;
        out.kind = Kind::array_v;
        out.array_val = std::move(items);
        return out;
    }
    static Value object() {
        Value out;
        out.kind = Kind::object_v;
        return out;
    }

    Value& set(std::string key, Value val) {
        kind = Kind::object_v;
        object_val.insert_or_assign(std::move(key), std::move(val));
        return *this;
    }

    Value& push(Value val) {
        kind = Kind::array_v;
        array_val.push_back(std::move(val));
        return *this;
    }

    [[nodiscard]] const Value* find(std::string_view key) const {
        if (kind != Kind::object_v) return nullptr;
        const auto it = object_val.find(key);
        return it == object_val.end() ? nullptr : &it->second;
    }

    [[nodiscard]] std::optional<std::string> string_of(std::string_view key) const {
        const auto* v = find(key);
        if (!v || v->kind != Kind::string_v) return std::nullopt;
        return v->string_val;
    }

    [[nodiscard]] std::optional<bool> bool_of(std::string_view key) const {
        const auto* v = find(key);
        if (!v || v->kind != Kind::bool_v) return std::nullopt;
        return v->bool_val;
    }

    [[nodiscard]] std::optional<std::int64_t> int_of(std::string_view key) const {
        const auto* v = find(key);
        if (!v) return std::nullopt;
        if (v->kind == Kind::int_v) return v->int_val;
        if (v->kind == Kind::double_v) return static_cast<std::int64_t>(v->double_val);
        return std::nullopt;
    }
};

[[nodiscard]] Result<Value> parse(std::string_view text);
[[nodiscard]] std::string stringify(const Value& v, bool pretty = false);

} // namespace nullex::core::json
