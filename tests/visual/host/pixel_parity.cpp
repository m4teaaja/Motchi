// Copyright (c) 2026 The Motchi authors. MIT License.
#include <cstdio>
#include <cstdlib>
#include <string_view>

#include "motchi/model/frame_sample.h"
#include "motchi/ui/animation.h"
#include "pixel_parity.h"

namespace {
using namespace motchi::host::visual;
void require(bool okay, const char* detail) {
    if (okay) return;
    std::fprintf(stderr, "FAIL %s\n", detail);
    std::exit(1);
}

Image replay(uint64_t delay, bool checkOldRace) {
    motchi::app::FpsSampler fps;
    fps.setSource(motchi::app::SampleSource::Synthetic);
    motchi::ui::Animator animator;
    motchi::ui::Invalidation invalidation;
    motchi::ui::Anim open;
    animator.setSpeed(kCaptureAnimationSpeed);
    open.bind(animator, invalidation, false, 17.0f);
    uint64_t now = 10'000'000'000ull + delay;
    constexpr uint64_t interval = 16'666'667;
    for (uint64_t i = 1; i <= 15; ++i) {
        if (i == 5 && checkOldRace) require(!fps.read(now).visible, "the old read count can precede HUD publication");
        const motchi::app::FrameSample sample{MOTCHI_RT_SAMPLE_HAS_INTERVAL | MOTCHI_RT_SAMPLE_SYNTHETIC,
                                              i, 0, interval};
        const auto verdict = fps.offer(sample, now);
        require(verdict == (i == 15 ? motchi::app::SampleVerdict::Published :
                                      motchi::app::SampleVerdict::Coalesced), "unexpected HUD priming status");
    }
    const auto reading = fps.read(now);
    require(reading.visible && reading.synthetic && reading.fps == 60, "fixed HUD reading");
    const auto start = static_cast<double>(now) / 1e9;
    animator.advanceTo(start);
    open.setTarget(1);
    animator.advanceTo(start + 0.02);
    require(open.value() == 1 && animator.active() == 0, "the reduced-motion profile reaches the open endpoint");

    const Image state{static_cast<uint32_t>(reading.fps), static_cast<uint32_t>(open.value())};
    SettledCapture gate(state.size());
    const auto step = SettledCapture::kIntervalNs;
    require(!gate.offer({state, 10, 15, Scene::HudOnly, now}), "HUD-only frame must not settle");
    require(!gate.offer({state, 11, 15, Scene::OpenWithHud, now}), "first observation");
    for (unsigned n = 0; n != 5; ++n)
        require(!gate.offer({state, 12 + n, 15, Scene::OpenWithHud, now + step - 1}),
                "fast reads do not settle even when DWM advances");
    require(gate.observations() == 1 && !gate.due(now + step - 1), "spacing controls the observation count");
    require(!gate.offer({{state[0], 0}, 20, 15, Scene::OpenWithHud, now + step}),
            "changed image must reset the run");
    require(!gate.offer({state, 21, 15, Scene::OpenWithHud, now + 2 * step}), "only one identical observation");
    require(!gate.offer({state, 22, 15, Scene::OpenWithHud, now + 3 * step}), "only two identical observations");
    auto capture = gate.offer({state, 23, 15, Scene::OpenWithHud, now + 4 * step});
    require(capture.has_value() && capture->compositionFrame == 23, "third spaced identical observation accepted");
    return capture->pixels;
}

void diagnostics() {
    const Image original(12, 0);
    Image changed = original;
    changed[2] = 1;
    changed[9] = 2;
    const auto diff = compare(original, changed, 4);
    require(diff.count == 2 && diff.first == 2, "all differing pixels and first index");
    require(diff.left == 1 && diff.right == 2 && diff.top == 0 && diff.bottom == 2, "inclusive difference bounds");
    require(compare(original, original, 4).count == 0, "exact equality");
    SettledCapture gate(4);
    const auto step = SettledCapture::kIntervalNs;
    require(!gate.offer({original, 1, 15, Scene::OpenWithHud, step}), "first image establishes a baseline");
    require(!gate.offer({changed, 1, 15, Scene::OpenWithHud, 2 * step}), "difference restarts the streak");
    require(gate.identical() == 1 && gate.lastPair() && gate.lastPair()->count == 2 &&
        gate.lastPair()->first == 2, "latest comparison is available for timeout diagnostics");
    require(!gate.offer({changed, 1, 15, Scene::OpenWithHud, 3 * step}), "second image in new streak");
    require(gate.lastPair() && gate.lastPair()->count == 0 && gate.lastMismatch() &&
        gate.lastMismatch()->bottom == 2, "last mismatch remains visible after a matching pair");
    gate.interrupt();
    require(gate.identical() == 0 && gate.observations() == 3, "capture interruption keeps diagnostic counters");
}

void stalledCounter() {
    // Exercise both a frozen displayed-frame ID and unavailable timing telemetry.
    const Image pixels{1, 2, 3, 4};
    const auto step = SettledCapture::kIntervalNs;
    for (const uint64_t displayed : {uint64_t{37}, uint64_t{0}}) {
        SettledCapture gate(2);
        require(!gate.offer({pixels, displayed, 15, Scene::OpenWithHud, step}), "first idle observation");
        require(!gate.offer({pixels, displayed, 15, Scene::OpenWithHud, 2 * step}), "second idle observation");
        auto result = gate.offer({pixels, displayed, 15, Scene::OpenWithHud, 3 * step});
        require(result && result->pixels == pixels && gate.identical() == 3, "idle screen must settle");
    }
}
}  // namespace

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    const std::string_view name(argv[1]);
    if (name == "settle") {
        require(replay(5'000'000, true) == replay(8'000'000'000ull, false), "restart scene state changed with timing");
    } else if (name == "diagnostics") {
        diagnostics();
    } else if (name == "stalled-counter") {
        stalledCounter();
    } else {
        return 2;
    }
    std::printf("PASS %s\n", argv[1]);
    return 0;
}
