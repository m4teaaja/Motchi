// Seam tests for client/runtime/core: the shared primitives P1 sessions build against.
#include <cmath>
#include <cstdio>
#include <string>

#include "motchi/core/color.h"
#include "motchi/core/geometry.h"
#include "motchi/core/runtime_status.h"
#include "motchi/core/scope_exit.h"
#include "motchi/core/utf8.h"

namespace {

int g_checks = 0;
int g_failures = 0;

#define CHECK(cond)                                                                    \
    do {                                                                               \
        ++g_checks;                                                                    \
        if (!(cond)) {                                                                 \
            ++g_failures;                                                              \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
        }                                                                              \
    } while (0)

void testUtf8() {
    using namespace motchi::utf;
    const std::string s = "a\xC3\xA9\xE2\x82\xAC\xF0\x9F\x98\x80";  // a, e-acute, euro, emoji
    CHECK(codepointCount(s) == 4);
    size_t i = 0;
    CHECK(next(s, i) == 'a' && i == 1);
    CHECK(next(s, i) == 0xE9 && i == 3);
    CHECK(next(s, i) == 0x20AC && i == 6);
    CHECK(next(s, i) == 0x1F600 && i == 10);
    CHECK(prevBoundary(s, 10) == 6);
    CHECK(nextBoundary(s, 1) == 3);
    std::string out;
    appendUtf8(out, 0x20AC);
    appendUtf8(out, 0xD800);  // surrogate -> replacement
    CHECK(out == "\xE2\x82\xAC\xEF\xBF\xBD");
    std::string bad = "\xC0\x80";
    i = 0;
    CHECK(next(bad, i) == kReplacement);

    CHECK(isValid(s));
    CHECK(isValid(""));
    CHECK(!isValid(std::string("a\0b", 3)));
    CHECK(isValid(std::string("a\0b", 3), true));
    CHECK(!isValid("\xC0\x80"));
    CHECK(!isValid("\xE0\x80\xAF"));
    CHECK(!isValid("\xED\xA0\x80"));
    CHECK(!isValid("\xF4\x90\x80\x80"));
    CHECK(!isValid("\xE2\x82"));
    CHECK(!isValid("\x80"));
    CHECK(!isValid("\xFF"));
}

void testColor() {
    using namespace motchi;
    const Color accent = Color::rgb(0x5B2CEB);
    CHECK(accent.r == 0x5B && accent.g == 0x2C && accent.b == 0xEB && accent.a == 255);
    CHECK(accent.packed() == (0x5Bu | (0x2Cu << 8) | (0xEBu << 16) | (0xFFu << 24)));
    CHECK(toHex(accent, false) == "#5B2CEB");
    const auto parsed = parseHex("#5b2ceb80");
    CHECK(parsed && parsed->a == 0x80 && parsed->r == 0x5B);
    CHECK(!parseHex("#12345"));
    CHECK(!parseHex("#GG0000"));
    const Color back = fromHsv(toHsv(accent));
    CHECK(back == accent);
    CHECK(mix(Color::rgb(0x000000), Color::rgb(0xFFFFFF), 0.5f).r == 128);
}

void testGeometry() {
    using namespace motchi;
    const RectF r{10, 20, 30, 40};
    CHECK(r.right() == 40 && r.bottom() == 60);
    CHECK(r.contains({10, 20}) && !r.contains({40, 60}));
    CHECK(r.intersect(RectF{30, 50, 100, 100}) == RectF::ltrb(30, 50, 40, 60));
    CHECK(RectF{}.unite(r) == r);
    CHECK(clamp01(1.5f) == 1.0f && clamp01(-1.0f) == 0.0f);
    CHECK(lerp(0.0f, 10.0f, 0.25f) == 2.5f);
}

void testStatus() {
    using namespace motchi::core;
    CHECK(categoryOf(MOTCHI_RT_OK) == StatusCategory::Success);
    CHECK(categoryOf(MOTCHI_RT_E_SURFACE_MISMATCH) == StatusCategory::Argument);
    CHECK(categoryOf(MOTCHI_RT_E_QUIESCENCE_TIMEOUT) == StatusCategory::State);
    CHECK(categoryOf(9999) == StatusCategory::Internal);
    CHECK(categoryOf(-5) == StatusCategory::Internal);
    CHECK(categoryOf(150) == StatusCategory::Negotiation);  // unknown value, known category
    CHECK(succeeded(MOTCHI_RT_DROPPED));
    CHECK(!succeeded(MOTCHI_RT_E_BUSY));
    CHECK(statusName(MOTCHI_RT_E_REENTRANT) == "E_REENTRANT");
    CHECK(statusName(150) == "UNKNOWN");
}

void testScopeExit() {
    int n = 0;
    {
        motchi::ScopeExit guard([&] { ++n; });
        CHECK(n == 0);
    }
    CHECK(n == 1);
}

}  // namespace

int main() {
    testUtf8();
    testColor();
    testGeometry();
    testStatus();
    testScopeExit();
    std::printf("runtime core: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
