// Provenance: reference A native/src/core/json.h (SHA-256 8b9bbd8e4da657e552781c1717aded0633475ca91d6b49a9486b62fbdfb18792),
// adapted: include path, isNull(), strict grammar and limits (see json.cpp). Public names are unchanged.
// Copyright (c) 2026 The Motchi authors. MIT License; see NOTICE-A.md in this library.
#pragma once
// Small JSON DOM used for configuration and presets. Bounded: input size, depth and node count are
// limited. This is NOT the security-metadata parser; signed metadata uses its own hardened policy.
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace motchi::json {

struct Member;

class Value {
public:
    enum class Type : uint8_t { Null, Bool, Number, String, Array, Object };
    using Array = std::vector<Value>;
    using Object = std::vector<Member>;

    // Constructors are defined below, after Member is complete. Defining them here would instantiate the
    // variant's destructor (and so ~vector<Member>) while Member is still incomplete, which libstdc++
    // rejects under clang.
    Value() noexcept;
    Value(std::nullptr_t) noexcept;
    Value(bool b) noexcept;
    Value(double d) noexcept;
    Value(int i) noexcept;
    Value(std::string s);
    Value(const char* s);
    Value(Array a);
    Value(Object o);

    static Value object();
    static Value array();

    [[nodiscard]] Type type() const noexcept { return static_cast<Type>(v_.index()); }
    [[nodiscard]] bool isNull() const noexcept { return type() == Type::Null; }
    [[nodiscard]] bool isObject() const noexcept { return type() == Type::Object; }
    [[nodiscard]] bool isArray() const noexcept { return type() == Type::Array; }
    [[nodiscard]] bool isNumber() const noexcept { return type() == Type::Number; }
    [[nodiscard]] bool isString() const noexcept { return type() == Type::String; }
    [[nodiscard]] bool isBool() const noexcept { return type() == Type::Bool; }

    [[nodiscard]] bool asBool(bool def = false) const noexcept;
    [[nodiscard]] double asNumber(double def = 0.0) const noexcept;
    [[nodiscard]] const std::string& asString() const noexcept;  // empty if not a string

    [[nodiscard]] const Value* find(std::string_view key) const noexcept;
    [[nodiscard]] const Array& items() const noexcept;     // empty if not an array
    [[nodiscard]] const Object& members() const noexcept;  // empty if not an object

    // Object insert/replace and array append (convert a non-container value into one).
    Value& set(std::string key, Value value);
    void push(Value value);

private:
    std::variant<std::nullptr_t, bool, double, std::string, Array, Object> v_;
};

struct Member {
    std::string key;
    Value value;
};

inline Value::Value() noexcept = default;
inline Value::Value(std::nullptr_t) noexcept {}
inline Value::Value(bool b) noexcept : v_(b) {}
inline Value::Value(double d) noexcept : v_(d) {}
inline Value::Value(int i) noexcept : v_(static_cast<double>(i)) {}
inline Value::Value(std::string s) : v_(std::move(s)) {}
inline Value::Value(const char* s) : v_(std::string(s)) {}
inline Value::Value(Array a) : v_(std::move(a)) {}
inline Value::Value(Object o) : v_(std::move(o)) {}
inline Value Value::object() { return Value(Object{}); }
inline Value Value::array() { return Value(Array{}); }

struct ParseLimits {
    size_t maxBytes = 4u << 20;
    int maxDepth = 64;
    size_t maxNodes = 200000;  // values of any kind, containers included
};

// Strict RFC 8259 grammar with these deliberate properties:
//  - the input must be valid UTF-8 (a leading UTF-8 BOM written by external editors is tolerated);
//  - numbers follow the JSON grammar and must be finite;
//  - duplicate object keys are rejected (a parse is never ambiguous about which value wins);
//  - lone surrogate escapes decode to U+FFFD, a bad pair is an error.
std::optional<Value> parse(std::string_view text, std::string* error = nullptr, ParseLimits limits = {});
std::string write(const Value& value, bool pretty = true);

}  // namespace motchi::json
