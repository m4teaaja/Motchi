// Provenance: reference A native/src/core/json.cpp (SHA-256 19eed16bfa450a8d2438ad10ce7118af2152a0d6056e4cf7ccaf970b629dd4c7),
// adapted: include paths; strict UTF-8 input, JSON number grammar, duplicate-key rejection and a node limit
// added to the parser. DOM accessors and the writer are unchanged.
// Copyright (c) 2026 The Motchi authors. MIT License; see NOTICE-A.md in this library.
#include "motchi/core/json.h"

#include <charconv>
#include <cmath>
#include <string>
#include <unordered_set>

#include "motchi/core/utf8.h"

namespace motchi::json {

bool Value::asBool(bool def) const noexcept {
    if (auto* b = std::get_if<bool>(&v_)) return *b;
    return def;
}

double Value::asNumber(double def) const noexcept {
    if (auto* d = std::get_if<double>(&v_)) return *d;
    return def;
}

const std::string& Value::asString() const noexcept {
    static const std::string kEmpty;
    if (auto* s = std::get_if<std::string>(&v_)) return *s;
    return kEmpty;
}

const Value* Value::find(std::string_view key) const noexcept {
    if (auto* o = std::get_if<Object>(&v_)) {
        for (const Member& m : *o)
            if (m.key == key) return &m.value;
    }
    return nullptr;
}

const Value::Array& Value::items() const noexcept {
    static const Array kEmpty;
    if (auto* a = std::get_if<Array>(&v_)) return *a;
    return kEmpty;
}

const Value::Object& Value::members() const noexcept {
    static const Object kEmpty;
    if (auto* o = std::get_if<Object>(&v_)) return *o;
    return kEmpty;
}

Value& Value::set(std::string key, Value value) {
    if (!isObject()) v_ = Object{};
    auto& o = std::get<Object>(v_);
    for (Member& m : o) {
        if (m.key == key) {
            m.value = std::move(value);
            return m.value;
        }
    }
    o.push_back(Member{std::move(key), std::move(value)});
    return o.back().value;
}

void Value::push(Value value) {
    if (!isArray()) v_ = Array{};
    std::get<Array>(v_).push_back(std::move(value));
}

// ---------------------------------------------------------------- parser

namespace {

class Parser {
public:
    Parser(std::string_view s, ParseLimits limits) : s_(s), limits_(limits) {}

    std::optional<Value> run(std::string* error) {
        skipWs();
        Value v;
        if (!parseValue(v, 0)) return fail(error);
        skipWs();
        if (pos_ != s_.size()) {
            err_ = "trailing characters";
            return fail(error);
        }
        return v;
    }

private:
    std::optional<Value> fail(std::string* error) {
        if (error) *error = err_ + " at offset " + std::to_string(pos_);
        return std::nullopt;
    }

    void skipWs() {
        while (pos_ < s_.size()) {
            const char c = s_[pos_];
            if (c != ' ' && c != '\n' && c != '\r' && c != '\t') break;
            ++pos_;
        }
    }

    bool literal(std::string_view lit) {
        if (s_.substr(pos_, lit.size()) != lit) {
            err_ = "invalid literal";
            return false;
        }
        pos_ += lit.size();
        return true;
    }

    bool parseValue(Value& out, int depth) {
        if (depth > limits_.maxDepth) {
            err_ = "nesting too deep";
            return false;
        }
        if (++nodes_ > limits_.maxNodes) {
            err_ = "too many values";
            return false;
        }
        if (pos_ >= s_.size()) {
            err_ = "unexpected end";
            return false;
        }
        switch (s_[pos_]) {
            case '{': return parseObject(out, depth);
            case '[': return parseArray(out, depth);
            case '"': {
                std::string str;
                if (!parseString(str)) return false;
                out = Value(std::move(str));
                return true;
            }
            case 't': out = Value(true); return literal("true");
            case 'f': out = Value(false); return literal("false");
            case 'n': out = Value(nullptr); return literal("null");
            default: return parseNumber(out);
        }
    }

    [[nodiscard]] static bool isDigit(char c) { return c >= '0' && c <= '9'; }

    // JSON number grammar: -? (0 | [1-9][0-9]*) (. [0-9]+)? ([eE] [+-]? [0-9]+)?
    // Returns the length of the longest valid number prefix at `p`, 0 if none.
    [[nodiscard]] size_t scanNumber(size_t p) const {
        const size_t start = p;
        auto at = [&](size_t i) { return i < s_.size() ? s_[i] : '\0'; };
        if (at(p) == '-') ++p;
        if (at(p) == '0') {
            ++p;
        } else if (at(p) >= '1' && at(p) <= '9') {
            while (isDigit(at(p))) ++p;
        } else {
            return 0;
        }
        if (at(p) == '.') {
            ++p;
            if (!isDigit(at(p))) return 0;
            while (isDigit(at(p))) ++p;
        }
        if (at(p) == 'e' || at(p) == 'E') {
            ++p;
            if (at(p) == '+' || at(p) == '-') ++p;
            if (!isDigit(at(p))) return 0;
            while (isDigit(at(p))) ++p;
        }
        return p - start;
    }

    bool parseNumber(Value& out) {
        const size_t len = scanNumber(pos_);
        if (len == 0) {
            err_ = "invalid number";
            return false;
        }
        const char* begin = s_.data() + pos_;
        double d = 0;
        auto [ptr, ec] = std::from_chars(begin, begin + len, d);
        if (ec != std::errc() || ptr != begin + len || !std::isfinite(d)) {
            err_ = "invalid number";
            return false;
        }
        pos_ += len;
        out = Value(d);
        return true;
    }

    static int hexDigit(char c) {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    }

    bool parseHex4(uint32_t& v) {
        if (pos_ + 4 > s_.size()) return false;
        v = 0;
        for (int i = 0; i < 4; ++i) {
            const int d = hexDigit(s_[pos_++]);
            if (d < 0) return false;
            v = (v << 4) | static_cast<uint32_t>(d);
        }
        return true;
    }

    bool parseString(std::string& out) {
        ++pos_;  // opening quote
        while (pos_ < s_.size()) {
            const char c = s_[pos_++];
            if (c == '"') return true;
            if (static_cast<unsigned char>(c) < 0x20) {
                err_ = "control character in string";
                return false;
            }
            if (c != '\\') {
                out.push_back(c);
                continue;
            }
            if (pos_ >= s_.size()) break;
            const char e = s_[pos_++];
            switch (e) {
                case '"': out.push_back('"'); break;
                case '\\': out.push_back('\\'); break;
                case '/': out.push_back('/'); break;
                case 'b': out.push_back('\b'); break;
                case 'f': out.push_back('\f'); break;
                case 'n': out.push_back('\n'); break;
                case 'r': out.push_back('\r'); break;
                case 't': out.push_back('\t'); break;
                case 'u': {
                    uint32_t cp = 0;
                    if (!parseHex4(cp)) {
                        err_ = "invalid \\u escape";
                        return false;
                    }
                    if (cp >= 0xD800 && cp <= 0xDBFF) {
                        uint32_t lo = 0;
                        if (pos_ + 2 <= s_.size() && s_[pos_] == '\\' && s_[pos_ + 1] == 'u') {
                            pos_ += 2;
                            if (!parseHex4(lo) || lo < 0xDC00 || lo > 0xDFFF) {
                                err_ = "invalid surrogate pair";
                                return false;
                            }
                            cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                        } else {
                            cp = 0xFFFD;
                        }
                    } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
                        cp = 0xFFFD;
                    }
                    utf::appendUtf8(out, cp);
                    break;
                }
                default: err_ = "invalid escape"; return false;
            }
        }
        err_ = "unterminated string";
        return false;
    }

    bool parseArray(Value& out, int depth) {
        ++pos_;
        Value::Array arr;
        skipWs();
        if (pos_ < s_.size() && s_[pos_] == ']') {
            ++pos_;
            out = Value(std::move(arr));
            return true;
        }
        while (true) {
            skipWs();
            Value item;
            if (!parseValue(item, depth + 1)) return false;
            arr.push_back(std::move(item));
            skipWs();
            if (pos_ >= s_.size()) break;
            const char c = s_[pos_++];
            if (c == ']') {
                out = Value(std::move(arr));
                return true;
            }
            if (c != ',') {
                err_ = "expected ',' or ']'";
                return false;
            }
        }
        err_ = "unterminated array";
        return false;
    }

    bool parseObject(Value& out, int depth) {
        ++pos_;
        Value::Object obj;
        std::unordered_set<std::string> seen;
        skipWs();
        if (pos_ < s_.size() && s_[pos_] == '}') {
            ++pos_;
            out = Value(std::move(obj));
            return true;
        }
        while (true) {
            skipWs();
            if (pos_ >= s_.size() || s_[pos_] != '"') {
                err_ = "expected key";
                return false;
            }
            std::string key;
            if (!parseString(key)) return false;
            if (!seen.insert(key).second) {
                err_ = "duplicate key";
                return false;
            }
            skipWs();
            if (pos_ >= s_.size() || s_[pos_] != ':') {
                err_ = "expected ':'";
                return false;
            }
            ++pos_;
            skipWs();
            Value v;
            if (!parseValue(v, depth + 1)) return false;
            obj.push_back(Member{std::move(key), std::move(v)});
            skipWs();
            if (pos_ >= s_.size()) break;
            const char c = s_[pos_++];
            if (c == '}') {
                out = Value(std::move(obj));
                return true;
            }
            if (c != ',') {
                err_ = "expected ',' or '}'";
                return false;
            }
        }
        err_ = "unterminated object";
        return false;
    }

    std::string_view s_;
    ParseLimits limits_;
    size_t pos_ = 0;
    size_t nodes_ = 0;
    std::string err_;
};

// ---------------------------------------------------------------- writer

void writeString(std::string& out, const std::string& s) {
    out.push_back('"');
    for (const char c : s) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (static_cast<unsigned char>(c) < 0x20) {
                    static constexpr char kHex[] = "0123456789abcdef";
                    out += "\\u00";
                    out.push_back(kHex[(c >> 4) & 0xF]);
                    out.push_back(kHex[c & 0xF]);
                } else {
                    out.push_back(c);
                }
        }
    }
    out.push_back('"');
}

void writeNumber(std::string& out, double d) {
    char buf[32];
    if (!std::isfinite(d)) d = 0;
    if (d == std::floor(d) && std::fabs(d) < 1e15) {
        auto [p, ec] = std::to_chars(buf, buf + sizeof buf, static_cast<long long>(d));
        out.append(buf, p);
        return;
    }
    auto [p, ec] = std::to_chars(buf, buf + sizeof buf, d);
    out.append(buf, p);
}

void writeValue(std::string& out, const Value& v, bool pretty, int indent) {
    auto newline = [&](int level) {
        if (!pretty) return;
        out.push_back('\n');
        out.append(static_cast<size_t>(level) * 2, ' ');
    };
    switch (v.type()) {
        case Value::Type::Null: out += "null"; break;
        case Value::Type::Bool: out += v.asBool() ? "true" : "false"; break;
        case Value::Type::Number: writeNumber(out, v.asNumber()); break;
        case Value::Type::String: writeString(out, v.asString()); break;
        case Value::Type::Array: {
            const auto& a = v.items();
            out.push_back('[');
            for (size_t i = 0; i < a.size(); ++i) {
                if (i) out.push_back(',');
                newline(indent + 1);
                writeValue(out, a[i], pretty, indent + 1);
            }
            if (!a.empty()) newline(indent);
            out.push_back(']');
            break;
        }
        case Value::Type::Object: {
            const auto& o = v.members();
            out.push_back('{');
            for (size_t i = 0; i < o.size(); ++i) {
                if (i) out.push_back(',');
                newline(indent + 1);
                writeString(out, o[i].key);
                out += pretty ? ": " : ":";
                writeValue(out, o[i].value, pretty, indent + 1);
            }
            if (!o.empty()) newline(indent);
            out.push_back('}');
            break;
        }
    }
}

}  // namespace

std::optional<Value> parse(std::string_view text, std::string* error, ParseLimits limits) {
    if (text.size() > limits.maxBytes) {
        if (error) *error = "input too large";
        return std::nullopt;
    }
    // Tolerate a UTF-8 BOM written by external editors.
    if (text.size() >= 3 && static_cast<unsigned char>(text[0]) == 0xEF &&
        static_cast<unsigned char>(text[1]) == 0xBB && static_cast<unsigned char>(text[2]) == 0xBF)
        text.remove_prefix(3);
    // Raw NUL bytes are syntax errors in every position; escapes (\u0000) are decoded by the parser.
    if (!utf::isValid(text, false)) {
        if (error) *error = "input is not valid UTF-8";
        return std::nullopt;
    }
    return Parser(text, limits).run(error);
}

std::string write(const Value& value, bool pretty) {
    std::string out;
    writeValue(out, value, pretty, 0);
    if (pretty) out.push_back('\n');
    return out;
}

}  // namespace motchi::json
