// Unit tests for the surface snapshot (Runtime V1 validation, tolerance, mapping) and the content seam types.
// Independently authored.
#include <thread>

#include "gfx_test.h"
#include "motchi/overlay/content.h"
#include "motchi/overlay/surface_state.h"

using namespace motchi;
using namespace motchi::overlay;

namespace {
constexpr uint64_t kHandle = 0x1234;

motchi_rt_surface_info info(uint64_t gen, uint32_t cw, uint32_t ch, uint32_t fw, uint32_t fh, uint32_t dpi = 96,
                            uint32_t flags = MOTCHI_RT_SURFACE_FOCUSED | MOTCHI_RT_SURFACE_VISIBLE) {
    motchi_rt_surface_info s{};
    s.struct_size = MOTCHI_RT_SURFACE_INFO_SIZE_V1_0;
    s.flags = flags;
    s.surface_handle = kHandle;
    s.generation = gen;
    s.client_width = cw;
    s.client_height = ch;
    s.framebuffer_width = fw;
    s.framebuffer_height = fh;
    s.dpi_x = s.dpi_y = dpi;
    return s;
}
}  // namespace

TEST_CASE("surface: borderless 1921x1080 client over a 1920x1080 framebuffer is accepted and maps from the client") {
    SurfaceSnapshot s;
    const auto i = info(1, 1921, 1080, 1920, 1080);
    REQUIRE(SurfaceSnapshot::fromInfo(&i, kHandle, 0, s) == MOTCHI_RT_OK);
    CHECK(s.viewport() == Vec2(1921, 1080));
    CHECK(s.mapNormalized(1.0f, 0.5f) == Vec2(1921, 540));
    CHECK(s.usable());
}

TEST_CASE("surface: framebuffer beyond the 2 px tolerance is SURFACE_SIZE_INCONSISTENT and leaves output untouched") {
    SurfaceSnapshot s;
    s.generation = 77;
    const auto ok = info(2, 1920, 1080, 1922, 1078);
    CHECK(SurfaceSnapshot::fromInfo(&ok, kHandle, 1, s) == MOTCHI_RT_OK);
    SurfaceSnapshot t;
    t.generation = 77;
    const auto bad = info(3, 1920, 1080, 1923, 1080);
    CHECK(SurfaceSnapshot::fromInfo(&bad, kHandle, 2, t) == MOTCHI_RT_E_SURFACE_SIZE_INCONSISTENT);
    CHECK(t.generation == 77);
    const auto unknown = info(4, 800, 600, 0, 0);  // framebuffer unknown
    CHECK(SurfaceSnapshot::fromInfo(&unknown, kHandle, 3, t) == MOTCHI_RT_OK);
}

TEST_CASE("surface: identity, generation order, extents, DPI and flags are validated") {
    SurfaceSnapshot s;
    auto i = info(5, 800, 600, 800, 600);
    CHECK(SurfaceSnapshot::fromInfo(&i, kHandle + 1, 0, s) == MOTCHI_RT_E_SURFACE_MISMATCH);
    CHECK(SurfaceSnapshot::fromInfo(&i, kHandle, 5, s) == MOTCHI_RT_E_STALE_GENERATION);
    CHECK(SurfaceSnapshot::fromInfo(&i, kHandle, 6, s) == MOTCHI_RT_E_STALE_GENERATION);
    CHECK(SurfaceSnapshot::fromInfo(nullptr, kHandle, 0, s) == MOTCHI_RT_E_NULL_ARGUMENT);
    auto big = info(7, 16385, 600, 0, 0);
    CHECK(SurfaceSnapshot::fromInfo(&big, kHandle, 0, s) == MOTCHI_RT_E_INVALID_ARGUMENT);
    auto dpi = info(7, 800, 600, 0, 0, 1000);
    CHECK(SurfaceSnapshot::fromInfo(&dpi, kHandle, 0, s) == MOTCHI_RT_E_INVALID_ARGUMENT);
    auto flags = info(7, 800, 600, 0, 0, 96, 0x8);
    CHECK(SurfaceSnapshot::fromInfo(&flags, kHandle, 0, s) == MOTCHI_RT_E_RESERVED_NONZERO);
    auto undersized = info(7, 800, 600, 0, 0);
    undersized.struct_size = 40;
    CHECK(SurfaceSnapshot::fromInfo(&undersized, kHandle, 0, s) == MOTCHI_RT_E_STRUCT_SIZE);
}

TEST_CASE("surface: minimized 0x0, unfocused and invisible generations are not usable") {
    SurfaceSnapshot s;
    auto m = info(1, 0, 0, 0, 0, 96, MOTCHI_RT_SURFACE_MINIMIZED | MOTCHI_RT_SURFACE_VISIBLE);
    REQUIRE(SurfaceSnapshot::fromInfo(&m, kHandle, 0, s) == MOTCHI_RT_OK);
    CHECK(s.minimized() && !s.usable());
    auto u = info(2, 800, 600, 0, 0, 96, MOTCHI_RT_SURFACE_VISIBLE);
    REQUIRE(SurfaceSnapshot::fromInfo(&u, kHandle, 1, s) == MOTCHI_RT_OK);
    CHECK(!s.focused() && !s.usable());
    auto h = info(3, 800, 600, 0, 0, 96, MOTCHI_RT_SURFACE_FOCUSED);
    REQUIRE(SurfaceSnapshot::fromInfo(&h, kHandle, 2, s) == MOTCHI_RT_OK);
    CHECK(!s.visible() && !s.usable());
    auto zero = info(4, 0, 0, 0, 0);  // 0x0 without MINIMIZED is invalid
    CHECK(SurfaceSnapshot::fromInfo(&zero, kHandle, 3, s) == MOTCHI_RT_E_INVALID_ARGUMENT);
    CHECK(!SurfaceSnapshot{}.usable());
}

TEST_CASE("surface: DPI scale and normalized mapping clamp to the client area") {
    SurfaceSnapshot s;
    auto i = info(1, 2560, 1440, 2560, 1440, 144);
    REQUIRE(SurfaceSnapshot::fromInfo(&i, kHandle, 0, s) == MOTCHI_RT_OK);
    CHECK(s.dpiScale() == 1.5f);
    CHECK(s.mapNormalized(0.25f, 0.75f) == Vec2(640, 1080));
    CHECK(s.mapNormalized(-1.0f, 2.0f) == Vec2(0, 1440));
}

TEST_CASE("content sink: bounded entries, drop count, full viewport flag and clear") {
    ContentSink sink;
    gfx::DrawList dl;
    for (size_t i = 0; i < ContentSink::kMaxEntries; ++i) CHECK(sink.add(dl, RectF{0, 0, 1, 1}));
    CHECK(!sink.add(dl, RectF{0, 0, 1, 1}));
    CHECK(sink.size() == ContentSink::kMaxEntries && sink.dropped() == 1);
    CHECK(!sink.fullViewport());
    sink.requestFullViewport();
    CHECK(sink.fullViewport());
    CHECK(sink.at(3).list == &dl && sink.at(3).opacity == 1.0f && sink.at(3).atlasGeneration == 0);
    sink.clear();
    CHECK(sink.size() == 0 && !sink.fullViewport() && sink.dropped() == 1);
    sink.add(dl, RectF{1, 2, 3, 4}, Vec2{5, 6}, 0.5f, 9);
    CHECK(sink.at(0).bounds == RectF(1, 2, 3, 4) && sink.at(0).offset == Vec2(5, 6) && sink.at(0).atlasGeneration == 9);
}

TEST_CASE("latest snapshot: versioned latest-value publication across threads") {
    struct Hud {
        int fps;
        float scale;
    };
    LatestSnapshot<Hud> cell;
    Hud h{};
    CHECK(cell.read(h) == 0);
    std::thread writer([&cell] {
        for (int i = 1; i <= 1000; ++i) cell.publish(Hud{i, 2.0f});
    });
    writer.join();
    CHECK(cell.read(h) == 1000);
    CHECK(h.fps == 1000 && h.scale == 2.0f);
}

MOTCHI_GFX_TEST_MAIN()
