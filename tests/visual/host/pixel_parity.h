// Copyright (c) 2026 The Motchi authors. MIT License.
#pragma once
#include <algorithm>
#include <cstdint>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace motchi::host::visual {

using Image = std::vector<uint32_t>;
inline constexpr float kCaptureAnimationSpeed = 0.0f;  // Stock reduced-motion setting.
enum class Scene { HudOnly, OpenWithHud };

struct Capture {
    Image pixels;
    uint64_t compositionFrame = 0;
    uint64_t sampleIndex = 0;
    Scene scene = Scene::HudOnly;
    uint64_t observedNs = 0;
};

struct Difference {
    size_t count = 0;
    size_t first = 0;
    size_t left = 0, top = 0, right = 0, bottom = 0;  // inclusive
};

// Both inputs are full images of the same, nonzero dimensions.
inline Difference compare(std::span<const uint32_t> a, std::span<const uint32_t> b, size_t width) {
    Difference diff{};
    for (size_t i = 0; i < a.size(); ++i) {
        if (a[i] == b[i]) continue;
        const size_t x = i % width;
        const size_t y = i / width;
        if (diff.count++ == 0) {
            diff.first = i;
            diff.left = diff.right = x;
            diff.top = diff.bottom = y;
        } else {
            diff.left = std::min(diff.left, x);
            diff.right = std::max(diff.right, x);
            diff.bottom = y;
        }
    }
    return diff;
}

// Observe the same settled scene over real elapsed time. Composition frame
// telemetry can be absent or unchanged while the desktop displays that scene.
class SettledCapture {
public:
    static constexpr uint64_t kIntervalNs = 50'000'000;
    static constexpr unsigned kIdenticalRequired = 3;

    explicit SettledCapture(size_t width) : width_(width) {}

    [[nodiscard]] bool due(uint64_t now) const {
        return !previous_ || (now >= previous_->observedNs && now - previous_->observedNs >= kIntervalNs);
    }

    void interrupt() {
        previous_.reset();
        identical_ = 0;
    }

    std::optional<Capture> offer(Capture current) {
        if (current.scene != Scene::OpenWithHud) {
            interrupt();
            return {};
        }
        if (!due(current.observedNs)) return {};
        if (previous_) {
            lastPair_ = compare(previous_->pixels, current.pixels, width_);
            if (lastPair_->count) lastMismatch_ = lastPair_;
            identical_ = lastPair_->count ? 1 : identical_ + 1;
        } else {
            identical_ = 1;
        }
        ++observations_;
        previous_ = std::move(current);
        if (identical_ < kIdenticalRequired) return {};
        return std::exchange(previous_, {});
    }

    [[nodiscard]] unsigned observations() const { return observations_; }
    [[nodiscard]] unsigned identical() const { return identical_; }
    [[nodiscard]] const std::optional<Difference>& lastPair() const { return lastPair_; }
    [[nodiscard]] const std::optional<Difference>& lastMismatch() const { return lastMismatch_; }

private:
    size_t width_;
    std::optional<Capture> previous_;
    std::optional<Difference> lastPair_;
    std::optional<Difference> lastMismatch_;
    unsigned identical_ = 0;
    unsigned observations_ = 0;
};

}  // namespace motchi::host::visual
