// Provenance: reference A native/src/app/notifications.h (SHA-256 2f532fe474e0297424da32eb1a6316d0508ae777dd46498d661850388e58f261),
// adapted: include path, documented byte limits, finite-time guard. Public names are unchanged.
// Copyright (c) 2026 The Motchi authors. MIT License; see NOTICE-A.md in this library.
#pragma once
#include <cstdint>
#include <deque>
#include <string>
#include <string_view>

namespace motchi::app {

struct Notification {
    std::string title;
    std::string message;
    double start = 0;
    double duration = 2.5;
    uint32_t id = 0;
};

// Bounded queue of toast notifications. Presentation lives in the overlay's HUD layer. Single owner thread.
class NotificationCenter {
public:
    static constexpr size_t kMaxVisible = 5;
    static constexpr size_t kMaxTitleBytes = 63;
    static constexpr size_t kMaxMessageBytes = 127;
    static constexpr double kMinDuration = 0.5;
    static constexpr double kMaxDuration = 15.0;
    static constexpr double kEnterSeconds = 0.22;
    static constexpr double kExitSeconds = 0.22;

    // Text is sanitised: invalid UTF-8 becomes U+FFFD, control characters become spaces, and each field is
    // cut at a code point boundary within its byte limit. Non-finite times and durations are ignored.
    void push(std::string_view title, std::string_view message, double now, double duration);
    // Drops notifications whose exit animation has finished. Returns true if any remain.
    bool update(double now);
    [[nodiscard]] const std::deque<Notification>& items() const { return items_; }
    [[nodiscard]] bool active() const { return !items_.empty(); }
    // True while any card slides in or fades out (needs full-rate frames).
    [[nodiscard]] bool transitioning(double now) const {
        for (const Notification& n : items_) {
            const double t = now - n.start;
            if (t < kEnterSeconds || t > n.duration) return true;
        }
        return false;
    }
    void clear() { items_.clear(); }

private:
    std::deque<Notification> items_;
    uint32_t nextId_ = 1;
};

}  // namespace motchi::app
