// Unit tests for motchi/gfx/draw_list.h and gpu_types.h. Independently authored; A's regression test for deep
// clip nesting was read for behavior only.
#include <cmath>
#include <vector>

#include "gfx_test.h"
#include "motchi/gfx/draw_list.h"

using namespace motchi;
using namespace motchi::gfx;

TEST_CASE("instance packing: rect fields, flags and straight-alpha colors") {
    DrawList dl;
    dl.rect(RectF{10, 20, 30, 40}, Color::rgb(0x112233, 0x80), 4.0f, Color::rgb(0x445566), 2.0f);
    REQUIRE(dl.size() == 1);
    const GpuInstance& g = dl.at(0);
    CHECK(g.rect[0] == 10 && g.rect[1] == 20 && g.rect[2] == 30 && g.rect[3] == 40);
    CHECK(g.params[0] == 4.0f && g.params[1] == 2.0f && g.params[2] == 0 && g.params[3] == 0);
    CHECK(g.color0 == (0x11u | (0x22u << 8) | (0x33u << 16) | (0x80u << 24)));
    CHECK(g.border == Color::rgb(0x445566).packed());
    CHECK((g.flags & 0xF) == static_cast<uint32_t>(PrimitiveKind::Rect));
    CHECK(((g.flags & kOpacityMask) >> kOpacityShift) == 255);
    CHECK(g.clip[0] < -1e6f && g.clip[2] > 1e6f);  // no clip pushed
}

TEST_CASE("primitive kinds and gradient flags") {
    DrawList dl;
    dl.gradient(RectF{0, 0, 10, 10}, Color::rgb(0xFF0000), Color::rgb(0x0000FF), true);
    dl.gradient(RectF{0, 0, 10, 10}, Color::rgb(0xFF0000), Color::rgb(0x0000FF), false);
    dl.shadow(RectF{0, 0, 10, 10}, Color::rgb(0, 128), 3, 0.1f);
    dl.checker(RectF{0, 0, 10, 10}, 1, 4, Color::rgb(0xFFFFFF), Color::rgb(0xCCCCCC));
    dl.hueBar(RectF{0, 0, 10, 10}, 2);
    dl.satVal(RectF{0, 0, 10, 10}, 0.5f, 2);
    dl.glyph(RectF{0, 0, 5, 7}, 0.1f, 0.2f, 0.3f, 0.4f, Color::rgb(0xFFFFFF));
    REQUIRE(dl.size() == 7);
    CHECK(((dl.at(0).flags >> 4) & 0x3) == kGradientVertical);
    CHECK(((dl.at(1).flags >> 4) & 0x3) == kGradientHorizontal);
    CHECK(dl.at(2).params[2] == 0.5f);  // blur clamped to 0.5
    CHECK((dl.at(3).flags & 0xF) == static_cast<uint32_t>(PrimitiveKind::Checker) && dl.at(3).params[3] == 4);
    CHECK((dl.at(4).flags & 0xF) == static_cast<uint32_t>(PrimitiveKind::HueBar));
    CHECK((dl.at(5).flags & 0xF) == static_cast<uint32_t>(PrimitiveKind::SatVal) && dl.at(5).params[3] == 0.5f);
    CHECK((dl.at(6).flags & 0xF) == static_cast<uint32_t>(PrimitiveKind::Glyph));
    CHECK(dl.at(6).params[0] == 0.1f && dl.at(6).params[3] == 0.4f);
}

TEST_CASE("invisible primitives are not emitted") {
    DrawList dl;
    dl.rect(RectF{0, 0, 10, 10}, Color::transparent());
    dl.rect(RectF{0, 0, 0, 10}, Color::rgb(0xFF0000));
    dl.glyph(RectF{0, 0, 5, 5}, 0, 0, 1, 1, Color::rgb(0, 0));
    dl.rect(RectF{0, 0, 10, 10}, Color::transparent(), 0, Color::transparent(), 1);
    CHECK(dl.size() == 0);
    CHECK(dl.empty());
}

TEST_CASE("clip nesting restores every level, culls hidden primitives and stores the clip per instance") {
    DrawList dl;
    std::vector<RectF> clips;
    for (int d = 0; d < 24; ++d) {
        const float i = static_cast<float>(d);
        dl.pushClip(RectF{i, i, 200 - 2 * i, 200 - 2 * i});
        clips.push_back(dl.clip());
    }
    CHECK(dl.clipDepth() == 24);
    for (int d = 23; d >= 0; --d) {
        CHECK(dl.clip() == clips[static_cast<size_t>(d)]);
        dl.popClip();
    }
    CHECK(dl.clipDepth() == 0 && dl.clip().w > 1e6f);
    dl.popClip();  // extra pop is harmless
    CHECK(dl.clipDepth() == 0);
    dl.pushClip(RectF{0, 0, 10, 10});
    dl.rect(RectF{50, 50, 5, 5}, Color::rgb(0xFF0000));
    dl.shadow(RectF{40, 40, 5, 5}, Color::rgb(0, 100), 1, 2);
    CHECK(dl.size() == 0 && dl.culled() == 2);
    dl.shadow(RectF{12, 12, 5, 5}, Color::rgb(0, 100), 1, 2);  // blur reaches into the clip
    dl.rect(RectF{5, 5, 10, 10}, Color::rgb(0xFF0000));
    REQUIRE(dl.size() == 2);
    CHECK(dl.at(1).clip[0] == 0 && dl.at(1).clip[1] == 0 && dl.at(1).clip[2] == 10 && dl.at(1).clip[3] == 10);
    dl.pushClip(RectF{20, 20, 5, 5});  // disjoint: empty clip culls everything
    dl.rect(RectF{0, 0, 100, 100}, Color::rgb(0xFF0000));
    CHECK(dl.size() == 2);
    dl.clear();
    CHECK(dl.size() == 0 && dl.clipDepth() == 0 && dl.culled() == 0);
}

TEST_CASE("emitTo translates geometry and clip and multiplies opacity") {
    DrawList dl;
    dl.pushClip(RectF{0, 0, 50, 50});
    dl.rect(RectF{1, 2, 3, 4}, Color::rgb(0xFFFFFF));
    std::vector<GpuInstance> out(1);
    dl.emitTo(out.data(), Vec2{100, 200}, 0.5f);
    CHECK(out[0].rect[0] == 101 && out[0].rect[1] == 202 && out[0].rect[2] == 3 && out[0].rect[3] == 4);
    CHECK(out[0].clip[0] == 100 && out[0].clip[1] == 200 && out[0].clip[2] == 150 && out[0].clip[3] == 250);
    CHECK(((out[0].flags & kOpacityMask) >> kOpacityShift) == 128);  // (255 * 128 + 127) / 255
    CHECK((out[0].flags & 0xFF) == (dl.at(0).flags & 0xFF));
    dl.emitTo(out.data(), Vec2{}, 2.0f);  // clamped
    CHECK(((out[0].flags & kOpacityMask) >> kOpacityShift) == 255);
    dl.emitTo(out.data(), Vec2{}, -1.0f);
    CHECK(((out[0].flags & kOpacityMask) >> kOpacityShift) == 0);
}

TEST_CASE("steady-state repaint keeps capacity: no reallocation after warmup") {
    DrawList dl;
    for (int i = 0; i < 1000; ++i) dl.rect(RectF{float(i), 0, 1, 1}, Color::rgb(0xFFFFFF));
    const GpuInstance* first = dl.data();
    for (int frame = 0; frame < 10; ++frame) {
        dl.clear();
        for (int i = 0; i < 1000; ++i) dl.rect(RectF{float(i), 0, 1, 1}, Color::rgb(0xFFFFFF));
        CHECK(dl.data() == first);
    }
}

TEST_CASE("makeFlags and the 64-byte instance layout") {
    static_assert(sizeof(GpuInstance) == 64);
    CHECK(makeFlags(PrimitiveKind::Glyph) == (1u | kOpacityMask));
    CHECK(makeFlags(PrimitiveKind::Rect, kGradientVertical) == ((2u << 4) | kOpacityMask));
}

MOTCHI_GFX_TEST_MAIN()
