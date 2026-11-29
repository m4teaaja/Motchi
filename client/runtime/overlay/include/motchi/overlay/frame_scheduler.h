// Provenance: reference A native/src/overlay/frame_scheduler.h (SHA-256 e58490b7498f745523448fd414d5bc1a3e6c0826cfaa7210062b887fe4cb243d),
// copied; namespace and comments unchanged. Render thread only.
// Copyright (c) 2026 The Motchi authors. MIT License; see NOTICE-A.md in this library.
#pragma once
#include <algorithm>

namespace motchi::overlay {

// Decides when the overlay renders. A request stays pending until a frame has actually been
// presented: a request that arrives before the frame-rate limit allows another frame is
// deferred to the next allowed time instead of being dropped, and a frame that could not be
// presented (GPU busy, surface recreated) keeps the request alive.
class FrameScheduler {
public:
    static constexpr double kSlack = 0.0005;  // render up to 0.5 ms early rather than sleep again

    void setInterval(double seconds) { interval_ = std::max(seconds, 1.0 / 1000.0); }
    [[nodiscard]] double interval() const { return interval_; }

    void request() { pending_ = true; }
    [[nodiscard]] bool pending() const { return pending_; }
    // True when a pending frame may be rendered at `now`.
    [[nodiscard]] bool due(double now) const { return pending_ && now + kSlack >= nextAt_; }
    // A frame was presented at `now`.
    void presented(double now) {
        pending_ = false;
        nextAt_ = now + interval_;
    }
    // The frame could not be presented; try again no earlier than `at`.
    void retryAt(double at) { nextAt_ = std::max(nextAt_, at); }
    // When the thread must wake for the pending frame (0 = nothing pending).
    [[nodiscard]] double wakeAt() const { return pending_ ? nextAt_ : 0.0; }
    void reset() {
        pending_ = false;
        nextAt_ = 0;
    }

private:
    double interval_ = 1.0 / 144.0;
    double nextAt_ = 0;
    bool pending_ = false;
};

}  // namespace motchi::overlay
