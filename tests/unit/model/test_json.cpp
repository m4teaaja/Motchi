// Q06 support: the configuration JSON parser/writer (core json, steward grant LD-07). Malformed, oversized
// and ambiguous documents are rejected; accepted documents round-trip byte-exactly.
#include <string>

#include "motchi/core/json.h"
#include "motchi_test.h"

using namespace motchi;

namespace {
bool rejects(std::string_view text, json::ParseLimits limits = {}) { return !json::parse(text, nullptr, limits).has_value(); }
}  // namespace

TEST_CASE("json: accepts the RFC 8259 grammar and round-trips") {
    auto v = json::parse(R"({"a":[1,2.5,-3e2,true,false,null,"x\u00e9\n"],"b":{"c":0}})");
    CHECK(v.has_value() && v->isObject());
    CHECK(v->find("a")->items().size() == 7);
    CHECK(v->find("a")->items()[2].asNumber() == -300.0);
    CHECK(v->find("a")->items()[6].asString() == "x\xC3\xA9\n");
    const std::string compact = json::write(*v, false);
    CHECK(json::write(*json::parse(compact), false) == compact);
    CHECK(json::parse(json::write(*v, true)).has_value());
    CHECK(json::parse("  [ ] ").has_value());
    CHECK(json::parse("\xEF\xBB\xBF{}").has_value());  // BOM from an external editor
    auto emoji = json::parse(R"("\ud83d\ude00")");
    CHECK(emoji && emoji->asString() == "\xF0\x9F\x98\x80");
    auto lone = json::parse(R"("\ud83dx")");  // lone high surrogate decodes to U+FFFD, never invalid UTF-8
    CHECK(lone && lone->asString() == "\xEF\xBF\xBD" "x");
    auto lowOnly = json::parse(R"("\udc00")");
    CHECK(lowOnly && lowOnly->asString() == "\xEF\xBF\xBD");
}

TEST_CASE("json: number grammar is strict and finite") {
    for (const char* ok : {"0", "-0", "1", "-12", "0.5", "1e5", "1E+5", "1e-5", "123456789012", "0.1"})
        CHECK(json::parse(ok).has_value());
    for (const char* bad : {"01", "+1", ".5", "1.", "-", "--1", "1e", "1e+", "0x10", "NaN", "Infinity", "-Infinity",
                            "nan", "inf", "1_0", "1,5", "1e999", "-1e999", "1 2"})
        CHECK(rejects(bad));
}

TEST_CASE("json: malformed documents are rejected with an offset") {
    for (const char* bad : {"", " ", "{", "}", "[", "[1,", "[1,]", "{\"a\"}", "{\"a\":}", "{\"a\":1,}", "{a:1}", "{'a':1}",
                            "[1 2]", "\"unterminated", "{} trailing", "tru", "nul", "[\"\\x\"]", "[\"\\u12\"]",
                            "[\"\\u12G4\"]", "\"\t\"", "\"\n\""})
        CHECK(rejects(bad));
    std::string err;
    CHECK(!json::parse("{\"a\": }", &err).has_value());
    CHECK(err.find("offset") != std::string::npos);
    CHECK(rejects(R"("\ud83d\u0041")"));  // high surrogate followed by a non-low escape
}

TEST_CASE("json: duplicate keys are rejected, not resolved") {
    CHECK(rejects(R"({"a":1,"a":2})"));
    CHECK(rejects(R"({"a":{"x":1},"b":2,"a":3})"));
    CHECK(json::parse(R"({"a":{"x":1},"b":{"x":2}})").has_value());  // same key in different objects is fine
}

TEST_CASE("json: input must be strict UTF-8") {
    CHECK(rejects("\"\xFF\""));
    CHECK(rejects("\"\xC0\x80\""));        // overlong
    CHECK(rejects("\"\xED\xA0\x80\""));    // surrogate
    CHECK(rejects("\"\xF4\x90\x80\x80\""));  // above U+10FFFF
    CHECK(rejects("\"\xE2\x82\""));        // truncated
    CHECK(rejects(std::string("{\"a\":1}\0", 8)));  // raw NUL
    CHECK(json::parse("\"caf\xC3\xA9\"").has_value());
}

TEST_CASE("json: size, depth and node limits bound memory") {
    json::ParseLimits tiny;
    tiny.maxBytes = 4;
    CHECK(rejects("[1,2,3]", tiny));
    CHECK(!rejects("[1]", tiny));

    std::string deep(200, '[');
    deep += std::string(200, ']');
    CHECK(rejects(deep));
    std::string ok(60, '[');
    ok += std::string(60, ']');
    CHECK(!rejects(ok));
    json::ParseLimits shallow;
    shallow.maxDepth = 3;
    CHECK(!rejects("[[[1]]]", shallow));
    CHECK(rejects("[[[[1]]]]", shallow));

    json::ParseLimits few;
    few.maxNodes = 10;
    CHECK(!rejects("[1,2,3,4,5,6,7,8,9]", few));
    CHECK(rejects("[1,2,3,4,5,6,7,8,9,10]", few));
    // The default node bound stops a document that is small in bytes but huge as a DOM.
    std::string wide = "[";
    for (int i = 0; i < 250000; ++i) wide += i ? ",0" : "0";
    wide += "]";
    CHECK(wide.size() < json::ParseLimits{}.maxBytes);
    CHECK(rejects(wide));
}

TEST_CASE("json: DOM accessors never throw on the wrong type") {
    json::Value n(5);
    CHECK(n.asBool(true) && n.asString().empty() && n.items().empty() && n.members().empty() && n.find("x") == nullptr);
    json::Value s("text");
    CHECK(s.asNumber(7) == 7 && !s.isNumber() && s.isString());
    json::Value o = json::Value::object();
    o.set("k", 1);
    o.set("k", 2);  // replace, never duplicate
    CHECK(o.members().size() == 1 && o.find("k")->asNumber() == 2);
    json::Value coerced(5);
    coerced.push(1);  // a scalar becomes an array
    CHECK(coerced.isArray() && coerced.items().size() == 1);
    CHECK(json::Value().isNull());
}

TEST_CASE("json: writer output is deterministic and escapes control characters") {
    json::Value o = json::Value::object();
    o.set("s", std::string("a\"b\\c\n\x01", 7));
    o.set("n", 0.1);
    o.set("i", 1234567890123.0);
    o.set("neg", -0.5);
    const std::string compact = json::write(o, false);
    CHECK(compact == "{\"s\":\"a\\\"b\\\\c\\n\\u0001\",\"n\":0.1,\"i\":1234567890123,\"neg\":-0.5}");
    auto back = json::parse(compact);
    CHECK(back && back->find("s")->asString() == std::string("a\"b\\c\n\x01", 7));
    CHECK(json::write(json::Value::array(), false) == "[]");
    CHECK(json::write(json::Value::object(), true) == "{}\n");
}

MOTCHI_TEST_MAIN()
