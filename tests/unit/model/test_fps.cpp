// FPS Display (MOD-01): host frame samples only, cadence, stale and invalid samples, hidden without an
// approved counter. The real-game profile is BLOCKED (OD-01); every sample here is synthetic or a contract
// fixture, never a game counter.
#include <cstdint>

#include "motchi/model/demo_modules.h"
#include "motchi/model/fps_display.h"
#include "motchi/model/frame_sample.h"
#include "motchi_test.h"

using namespace motchi;
using namespace motchi::app;

namespace {
constexpr uint64_t kMs = 1'000'000;

FrameSample intervalSample(uint64_t index, uint64_t intervalNs, bool synthetic) {
    FrameSample s;
    s.flags = FrameSample::kHasInterval | (synthetic ? FrameSample::kSynthetic : 0u);
    s.frameIndex = index;
    s.intervalNs = intervalNs;
    return s;
}

FrameSample timestampSample(uint64_t index, uint64_t timestampNs, bool synthetic) {
    FrameSample s;
    s.flags = FrameSample::kHasTimestamp | (synthetic ? FrameSample::kSynthetic : 0u);
    s.frameIndex = index;
    s.timestampNs = timestampNs;
    return s;
}

// Feeds `count` interval samples of `intervalMs` at consecutive host times; returns the last verdict.
SampleVerdict feed(FpsSampler& f, uint64_t& index, uint64_t& now, int count, uint64_t intervalMs, bool synthetic = true) {
    SampleVerdict v = SampleVerdict::Dropped;
    for (int i = 0; i < count; ++i) {
        now += intervalMs * kMs;
        v = f.offer(intervalSample(++index, intervalMs * kMs, synthetic), now);
    }
    return v;
}
}  // namespace

TEST_CASE("fps: hidden without an approved host counter, whatever arrives") {
    FpsSampler f;
    CHECK(f.source() == SampleSource::None);
    CHECK(f.offer(intervalSample(1, 16 * kMs, true), 1 * kMs) == SampleVerdict::Unavailable);
    CHECK(f.offer(intervalSample(2, 16 * kMs, false), 2 * kMs) == SampleVerdict::Unavailable);
    CHECK(!f.read(3 * kMs).visible);
    CHECK(!f.read(0).visible);
}

TEST_CASE("fps: overlay refresh can never become a reading (nothing but samples publishes)") {
    FpsSampler f;
    f.setSource(SampleSource::Real);
    // The overlay would call read() every present; with no host sample the answer never changes.
    for (uint64_t t = 0; t < 10'000; ++t) CHECK(!f.read(t * 16 * kMs).visible);
    // An API that accepts anything but a host sample does not exist: the only inputs are offer() overloads.
    CHECK(f.read(1).fps == 0);
}

TEST_CASE("fps: steady 60 Hz synthetic stream publishes at a bounded cadence") {
    FpsSampler f;
    f.setSource(SampleSource::Synthetic);
    uint64_t idx = 0, now = 1000 * kMs;
    int published = 0, coalesced = 0;
    for (int i = 0; i < 600; ++i) {  // ten seconds of 16 ms frames
        now += 16 * kMs;
        const SampleVerdict v = f.offer(intervalSample(++idx, 16 * kMs, true), now);
        if (v == SampleVerdict::Published) ++published;
        if (v == SampleVerdict::Coalesced) ++coalesced;
    }
    // One value per 250 ms window of host time (16 frames per 256 ms), not one per sample.
    CHECK(published >= 35 && published <= 40);
    CHECK(published + coalesced == 600);
    const FpsReading r = f.read(now);
    CHECK(r.visible && r.synthetic);
    CHECK(r.fps == 63);  // 16 frames per 256 ms
}

TEST_CASE("fps: value tracks the host frame time and is clamped") {
    FpsSampler f;
    f.setSource(SampleSource::Synthetic);
    uint64_t idx = 0, now = 0;
    feed(f, idx, now, 100, 10);  // 10 ms frames: 100 FPS
    CHECK(f.read(now).fps == 100);
    feed(f, idx, now, 20, 50);  // 50 ms frames: 20 FPS
    CHECK(f.read(now).fps == 20);
    // 1 ns intervals are legal in the contract: the reading is clamped to the display maximum.
    uint64_t t = now;
    for (int i = 0; i < 100; ++i) {
        t += 20 * kMs;
        f.offer(intervalSample(++idx, 1, true), t);
    }
    CHECK(f.read(t).fps == FpsSampler::kMaxFps);
    // A 10 s frame (contract maximum) is a valid, slow reading.
    FpsSampler slow;
    slow.setSource(SampleSource::Synthetic);
    CHECK(slow.offer(intervalSample(1, MOTCHI_RT_MAX_FRAME_INTERVAL_NS, true), 11'000 * kMs) == SampleVerdict::Published);
    CHECK(slow.read(11'000 * kMs).visible && slow.read(11'000 * kMs).fps == 0);
}

TEST_CASE("fps: stale and duplicate samples are dropped, indices strictly increase") {
    FpsSampler f;
    f.setSource(SampleSource::Synthetic);
    CHECK(f.offer(intervalSample(0, 16 * kMs, true), kMs) == SampleVerdict::Dropped);  // first index must be >= 1
    CHECK(f.offer(intervalSample(5, 300 * kMs, true), 2 * kMs) == SampleVerdict::Published);
    CHECK(f.offer(intervalSample(5, 100 * kMs, true), 3 * kMs) == SampleVerdict::Dropped);  // duplicate
    CHECK(f.offer(intervalSample(4, 100 * kMs, true), 4 * kMs) == SampleVerdict::Dropped);  // older
    CHECK(f.offer(intervalSample(6, 100 * kMs, true), 5 * kMs) == SampleVerdict::Coalesced);
    CHECK(f.offer(intervalSample(1000, 100 * kMs, true), 6 * kMs) == SampleVerdict::Coalesced);  // gaps are fine
    CHECK(f.offer(intervalSample(999, 100 * kMs, true), 7 * kMs) == SampleVerdict::Dropped);
    // A dropped sample leaves the readout untouched.
    const FpsReading before = f.read(8 * kMs);
    f.offer(intervalSample(3, kMs, true), 9 * kMs);
    CHECK(f.read(8 * kMs).fps == before.fps);
}

TEST_CASE("fps: readings go stale and the display hides") {
    FpsSampler f;
    f.setSource(SampleSource::Synthetic);
    uint64_t idx = 0, now = 5000 * kMs;
    feed(f, idx, now, 50, 10);  // two full windows: the last value was published at `now`
    CHECK(f.read(now).visible);
    CHECK(f.read(now + FpsSampler::kStaleNs - 10 * kMs).visible);
    CHECK(!f.read(now + FpsSampler::kStaleNs + 10 * kMs).visible);  // nothing fresh for 2 s
    // A reader whose clock is behind the receipt time is not confused by unsigned wrap-around.
    CHECK(f.read(now - 100 * kMs).visible);
    // A new sample after a long silence restarts the window instead of blending old and new timing.
    now += 5000 * kMs;
    f.offer(intervalSample(++idx, 10 * kMs, true), now);
    CHECK(!f.read(now).visible);  // the old value is 5 s old and the new window is not complete
    feed(f, idx, now, 40, 20);
    CHECK(f.read(now).visible && f.read(now).fps == 50);
}

TEST_CASE("fps: malformed samples are rejected without effect") {
    FpsSampler f;
    f.setSource(SampleSource::Synthetic);
    FrameSample s = intervalSample(1, 16 * kMs, true);
    FrameSample bad = s;
    bad.flags = FrameSample::kSynthetic;  // no timing at all
    CHECK(f.offer(bad, kMs) == SampleVerdict::Rejected);
    bad = s;
    bad.intervalNs = 0;
    CHECK(f.offer(bad, kMs) == SampleVerdict::Rejected);
    bad.intervalNs = MOTCHI_RT_MAX_FRAME_INTERVAL_NS + 1;
    CHECK(f.offer(bad, kMs) == SampleVerdict::Rejected);
    bad = timestampSample(1, 0, true);  // zero timestamp
    CHECK(f.offer(bad, kMs) == SampleVerdict::Rejected);
    bad = s;
    bad.flags |= 0x80000000u;  // unknown flag
    CHECK(f.offer(bad, kMs) == SampleVerdict::Rejected);
    CHECK(!f.read(kMs).visible);
    CHECK(f.offer(s, 2 * kMs) == SampleVerdict::Coalesced);  // accepted: none of the above consumed index 1
    CHECK(f.offer(s, 3 * kMs) == SampleVerdict::Dropped);
}

TEST_CASE("fps: a synthetic sample is never a game counter, and the reverse") {
    FpsSampler real;
    real.setSource(SampleSource::Real);
    CHECK(real.offer(intervalSample(1, 16 * kMs, true), kMs) == SampleVerdict::Rejected);
    CHECK(!real.read(kMs).visible);
    CHECK(real.offer(intervalSample(1, 300 * kMs, false), 2 * kMs) == SampleVerdict::Published);
    CHECK(real.read(2 * kMs).visible && !real.read(2 * kMs).synthetic);

    FpsSampler harness;
    harness.setSource(SampleSource::Synthetic);
    CHECK(harness.offer(intervalSample(1, 16 * kMs, false), kMs) == SampleVerdict::Rejected);

    // Switching source forgets the old readout and frame counter.
    FpsSampler f;
    f.setSource(SampleSource::Synthetic);
    uint64_t idx = 0, now = 0;
    feed(f, idx, now, 50, 10);
    CHECK(f.read(now).visible);
    f.setSource(SampleSource::Real);
    CHECK(!f.read(now).visible);
    CHECK(f.offer(intervalSample(1, 300 * kMs, false), now + kMs) == SampleVerdict::Published);
    f.setSource(SampleSource::None);
    CHECK(!f.read(now).visible);
}

TEST_CASE("fps: timestamp-only samples derive the interval from the frame time") {
    FpsSampler f;
    f.setSource(SampleSource::Synthetic);
    uint64_t now = 100 * kMs;
    uint64_t ts = 50 * kMs;
    CHECK(f.offer(timestampSample(1, ts, true), now) == SampleVerdict::Coalesced);  // first: nothing to measure
    CHECK(!f.read(now).visible);
    SampleVerdict v = SampleVerdict::Dropped;
    for (uint64_t i = 2; i <= 40; ++i) {
        ts += 8 * kMs;
        now += 8 * kMs;
        v = f.offer(timestampSample(i, ts, true), now);
    }
    CHECK(v == SampleVerdict::Published || v == SampleVerdict::Coalesced);
    CHECK(f.read(now).visible && f.read(now).fps == 125);
    // Time did not advance: stale.
    CHECK(f.offer(timestampSample(41, ts, true), now) == SampleVerdict::Dropped);
    CHECK(f.offer(timestampSample(42, ts - kMs, true), now) == SampleVerdict::Dropped);
    // Skipped host samples still count their frames: 4 frames in 40 ms is 100 FPS.
    FpsSampler g;
    g.setSource(SampleSource::Synthetic);
    g.offer(timestampSample(1, 10 * kMs, true), kMs);
    g.offer(timestampSample(5, 50 * kMs, true), 2 * kMs);
    g.offer(timestampSample(9, 90 * kMs, true), 3 * kMs);
    g.offer(timestampSample(13, 130 * kMs, true), 4 * kMs);
    g.offer(timestampSample(17, 170 * kMs, true), 5 * kMs);
    g.offer(timestampSample(21, 210 * kMs, true), 6 * kMs);
    g.offer(timestampSample(25, 250 * kMs, true), 7 * kMs);
    CHECK(g.offer(timestampSample(29, 290 * kMs, true), 8 * kMs) == SampleVerdict::Published);  // 7 x 40 ms
    CHECK(g.read(8 * kMs).visible && g.read(8 * kMs).fps == 100);
}

TEST_CASE("fps: a degenerate stream still publishes within the receipt bound") {
    FpsSampler f;
    f.setSource(SampleSource::Synthetic);
    // 1 ns intervals never fill a 250 ms host window; the receipt-time bound publishes anyway.
    uint64_t now = 0;
    SampleVerdict v = SampleVerdict::Dropped;
    int published = 0;
    for (uint64_t i = 1; i <= 3000; ++i) {
        now += kMs;
        v = f.offer(intervalSample(i, 1, true), now);
        if (v == SampleVerdict::Published) ++published;
    }
    CHECK(published >= 2 && published <= 3);  // about one per second of receipt time
    CHECK(f.read(now).visible);
}

TEST_CASE("fps: contract samples are validated by the contract's own rules") {
    FpsSampler f;
    f.setSource(SampleSource::Synthetic);
    motchi_rt_frame_sample c{};
    c.struct_size = MOTCHI_RT_FRAME_SAMPLE_SIZE_V1_0;
    c.flags = MOTCHI_RT_SAMPLE_HAS_INTERVAL | MOTCHI_RT_SAMPLE_SYNTHETIC;
    c.frame_index = 1;
    c.interval_ns = 300 * kMs;
    CHECK(f.offer(c, kMs) == SampleVerdict::Published);
    c.frame_index = 1;
    CHECK(f.offer(c, 2 * kMs) == SampleVerdict::Dropped);
    c.frame_index = 2;
    c.struct_size = 8;  // wrong size
    CHECK(f.offer(c, 3 * kMs) == SampleVerdict::Rejected);
    c.struct_size = MOTCHI_RT_FRAME_SAMPLE_SIZE_V1_0;
    c.flags = 0x40;  // reserved bit
    CHECK(f.offer(c, 4 * kMs) == SampleVerdict::Rejected);
    c.flags = MOTCHI_RT_SAMPLE_HAS_INTERVAL | MOTCHI_RT_SAMPLE_SYNTHETIC;
    c.interval_ns = 0;
    CHECK(f.offer(c, 5 * kMs) == SampleVerdict::Rejected);
    c.interval_ns = 20 * kMs;
    CHECK(f.offer(c, 6 * kMs) == SampleVerdict::Coalesced);

    FrameSample out;
    CHECK(frameSampleFromContract(nullptr, 0, out) == MOTCHI_RT_E_NULL_ARGUMENT);
    CHECK(frameSampleFromContract(&c, 0, out) == MOTCHI_RT_OK && out.frameIndex == 2 && out.intervalNs == 20 * kMs);
    CHECK(frameSampleFromContract(&c, 2, out) == MOTCHI_RT_DROPPED);
}

TEST_CASE("fps display: module off or hidden counter draws nothing, settings drive the model") {
    ModuleRegistry r;
    registerModules(r, {});
    auto fps = FpsDisplay::attach(r);
    CHECK(fps != nullptr);
    CHECK(!fps->hud(0).has_value());  // enabled by default, but no approved counter yet

    fps->sampler().setSource(SampleSource::Synthetic);
    uint64_t idx = 0, now = 1000 * kMs;
    feed(fps->sampler(), idx, now, 30, 20);
    auto hud = fps->hud(now);
    CHECK(hud.has_value());
    CHECK(hud->text == "50 FPS (synthetic)" && hud->synthetic);
    CHECK(hud->scale == 2.0f && hud->background && hud->corner == HudCorner::TopLeft);
    CHECK(hud->color == Color::rgb(0x8B5CF6));

    static_cast<NumberSetting*>(r.findSetting("fpsDisplay", "scale"))->set(9);
    static_cast<BoolSetting*>(r.findSetting("fpsDisplay", "background"))->set(false);
    static_cast<ChoiceSetting*>(r.findSetting("fpsDisplay", "position"))->set(3);
    static_cast<ColorSetting*>(r.findSetting("fpsDisplay", "textColor"))->set(Color::rgb(0x112233));
    hud = fps->hud(now);
    CHECK(hud && hud->scale == 4.0f && !hud->background && hud->corner == HudCorner::BottomRight);
    CHECK(hud->color == Color::rgb(0x112233));

    r.find("fpsDisplay")->setEnabled(false);
    CHECK(!fps->hud(now).has_value());
    r.find("fpsDisplay")->setEnabled(true);
    CHECK(fps->hud(now).has_value());
    CHECK(!fps->hud(now + 10'000 * kMs).has_value());  // stale

    fps->sampler().setSource(SampleSource::None);
    CHECK(!fps->hud(now).has_value());
    CHECK(FpsDisplay::formatText(-3, false) == "0 FPS");
    CHECK(FpsDisplay::formatText(144, false) == "144 FPS");

    ModuleRegistry empty;
    CHECK(FpsDisplay::attach(empty) == nullptr);
}

MOTCHI_TEST_MAIN()
