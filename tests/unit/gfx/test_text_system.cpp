// Unit tests for motchi/gfx/text_system.h (DirectWrite metrics, bounded glyph atlas, generations, fallback
// record). No GPU needed. Independently authored; A's atlas-reset regression test was read for behavior only.
#include <cmath>
#include <cstdio>
#include <string>

#include "alloc_counter.h"
#include "gfx_test.h"
#include "motchi/gfx/text_system.h"

using namespace motchi;
using namespace motchi::gfx;

namespace {
TextSystem& text() {
    static TextSystem t;
    static const bool ok = t.create();
    if (!ok) motchi::gfxtest::skipBlocked("DirectWrite system fonts unavailable");
    return t;
}
}  // namespace

TEST_CASE("fallback record: faces resolve to A's family lists; Mono falls back to Regular only when needed") {
    TextSystem& t = text();
    const std::wstring_view regular = t.family(Font::Regular);
    CHECK(regular == L"Segoe UI" || regular == L"Arial");
    CHECK(t.family(Font::SemiBold) == regular);
    const std::wstring_view mono = t.family(Font::Mono);
    CHECK(t.monoFallsBackToRegular() ? mono == regular
                                     : (mono == L"Consolas" || mono == L"Cascadia Mono" || mono == L"Courier New"));
    if (t.hasIcons()) {
        const std::wstring_view icons = t.family(Font::Icons);
        CHECK(icons == L"Segoe Fluent Icons" || icons == L"Segoe MDL2 Assets");
    } else {
        CHECK(t.family(Font::Icons).empty());
    }
    std::printf("fallback-record regular=%ls semibold=%ls icons=%ls mono=%ls monoFallback=%d\n", regular.data(),
                t.family(Font::SemiBold).data(), t.hasIcons() ? t.family(Font::Icons).data() : L"(none)", mono.data(),
                t.monoFallsBackToRegular() ? 1 : 0);
}

TEST_CASE("metrics: measure scales with size, baseline centering and hit testing") {
    TextSystem& t = text();
    const float w12 = t.measure(Font::Regular, 12, "Motchi ClickGUI");
    const float w24 = t.measure(Font::Regular, 24, "Motchi ClickGUI");
    CHECK(w12 > 0 && std::fabs(w24 - 2 * w12) < 0.5f);
    CHECK(t.measure(Font::Regular, 12, "") == 0);
    CHECK(t.capHeight(Font::Regular, 20) > 10 && t.capHeight(Font::Regular, 20) < 20);
    CHECK(t.ascent(Font::Regular, 20) > t.capHeight(Font::Regular, 20));
    CHECK(t.descent(Font::Regular, 20) > 0);
    const float b = t.centeredBaseline(Font::Regular, 14, 100, 30);
    CHECK(b > 100 && b < 130 && b == std::round(b));
    CHECK(t.hitTest(Font::Regular, 14, "abc", -5) == 0);
    CHECK(t.hitTest(Font::Regular, 14, "abc", 1000) == 3);
    const float wa = t.measure(Font::Regular, 14, "a");
    CHECK(t.hitTest(Font::Regular, 14, "abc", wa * 0.4f) == 0);
    CHECK(t.hitTest(Font::Regular, 14, "abc", wa * 0.6f) == 1);
    CHECK(t.hitTest(Font::Regular, 14, "\xC3\xA9x", 1000) == 3);  // byte offsets on code point boundaries
}

TEST_CASE("draw: glyph instances, ellipsis truncation and dirty-row tracking") {
    TextSystem& t = text();
    t.markAtlasUploaded();
    DrawList dl;
    const float adv = t.draw(dl, Font::Regular, 16, 10, 40, "Hello", Color::rgb(0xFFFFFF));
    CHECK(adv > 0);
    CHECK(dl.size() == 5);
    for (size_t i = 0; i < dl.size(); ++i) CHECK((dl.at(i).flags & 0xF) == static_cast<uint32_t>(PrimitiveKind::Glyph));
    const AtlasSource a = t.atlas();
    CHECK(a.size == TextSystem::kAtlasSize && a.pixels != nullptr);
    CHECK(a.dirtyBottom > a.dirtyTop);  // new glyph rows await upload
    t.markAtlasUploaded();
    DrawList again;
    t.draw(again, Font::Regular, 16, 10, 40, "Hello", Color::rgb(0xFFFFFF));
    CHECK(t.atlas().dirtyBottom <= t.atlas().dirtyTop);  // cached: nothing new to upload
    CHECK(again.size() == dl.size());

    DrawList cut;
    const float full = t.measure(Font::Regular, 16, "A rather long label that will not fit");
    const float drawn = t.draw(cut, Font::Regular, 16, 0, 20, "A rather long label that will not fit",
                               Color::rgb(0xFFFFFF), full / 2);
    CHECK(drawn <= full / 2 + 0.01f);
    CHECK(cut.size() < 37);
    CHECK(t.draw(cut, Font::Regular, 16, 0, 20, "invisible", Color::rgb(0, 0)) == 0);
}

TEST_CASE("missing glyph: maps to the default glyph once and is cached, not retried") {
    TextSystem& t = text();
    DrawList dl;
    const char* pua = "\xEE\x80\x80";  // U+E000 private use: not in the UI faces
    t.draw(dl, Font::Regular, 18, 0, 30, pua, Color::rgb(0xFFFFFF));
    const size_t cached = t.cachedGlyphs();
    for (int i = 0; i < 10; ++i) t.draw(dl, Font::Regular, 18, 0, 30, pua, Color::rgb(0xFFFFFF));
    CHECK(t.cachedGlyphs() == cached);
    CHECK(t.measure(Font::Regular, 18, pua) > 0);  // the default glyph has an advance
}

TEST_CASE("atlas generations: filling the bounded atlas resets it, bumps the generation and re-uploads fully") {
    TextSystem& t = text();
    const uint32_t gen = t.generation();
    DrawList scratch;
    const char* glyphs = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";
    int px = 8;
    for (; px < 400 && t.generation() == gen; ++px) {
        scratch.clear();
        t.draw(scratch, Font::Regular, static_cast<float>(px), 0, 100, glyphs, Color::rgb(0xFFFFFF));
    }
    CHECK(t.generation() == gen + 1);
    const AtlasSource a = t.atlas();
    CHECK(a.dirtyTop == 0 && a.dirtyBottom == TextSystem::kAtlasSize);  // full upload after a reset
    CHECK(t.cachedGlyphs() < 100);
    std::printf("atlas reset after sizes 8..%d px, generation %u -> %u\n", px - 1, gen, t.generation());
}

TEST_CASE("warm text drawing performs no heap allocation") {
    TextSystem& t = text();
    DrawList dl;
    const char* label = "FPS Display 144 FPS (synthetic)";
    for (int i = 0; i < 3; ++i) {  // warmup: glyph cache, draw list capacity
        dl.clear();
        t.draw(dl, Font::SemiBold, 15, 4, 20, label, Color::rgb(0x8B5CF6));
        (void)t.measure(Font::SemiBold, 15, label);
    }
    const unsigned long long before = motchi::gfxtest::allocations();
    for (int i = 0; i < 200; ++i) {
        dl.clear();
        t.draw(dl, Font::SemiBold, 15, 4, 20, label, Color::rgb(0x8B5CF6));
        (void)t.measure(Font::SemiBold, 15, label);
        (void)t.hitTest(Font::SemiBold, 15, label, 40);
    }
    CHECK(motchi::gfxtest::allocations() == before);
}

MOTCHI_GFX_TEST_MAIN()
