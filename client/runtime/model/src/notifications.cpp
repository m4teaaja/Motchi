// Provenance: reference A native/src/app/notifications.cpp (SHA-256 c85eaa564ee47597dba11e8769414dbc789c95a3c929695c65a04988a1d99af3),
// adapted: include paths; code-point-safe truncation and sanitising (A cut bytes and could split a UTF-8
// sequence); the replace-newest path is bounded like the append path; finite-time guard.
// Copyright (c) 2026 The Motchi authors. MIT License; see NOTICE-A.md in this library.
#include "motchi/model/notifications.h"

#include <algorithm>
#include <cmath>

#include "motchi/core/utf8.h"

namespace motchi::app {
namespace {

std::string sanitize(std::string_view in, size_t maxBytes) {
    std::string out;
    out.reserve(std::min(in.size(), maxBytes));
    size_t i = 0;
    while (i < in.size()) {
        uint32_t cp = utf::next(in, i);
        if (cp < 0x20 || cp == 0x7F) cp = ' ';
        std::string piece;
        utf::appendUtf8(piece, cp);
        if (out.size() + piece.size() > maxBytes) break;
        out += piece;
    }
    return out;
}

}  // namespace

void NotificationCenter::push(std::string_view title, std::string_view message, double now, double duration) {
    if (!std::isfinite(now)) return;
    if (!std::isfinite(duration)) duration = 2.5;
    duration = std::clamp(duration, kMinDuration, kMaxDuration);
    std::string t = sanitize(title, kMaxTitleBytes);
    std::string m = sanitize(message, kMaxMessageBytes);
    // Same title twice in a row (e.g. rapid toggling) replaces the newest card instead of stacking.
    if (!items_.empty() && items_.back().title == t && now - items_.back().start < items_.back().duration) {
        items_.back().message = std::move(m);
        items_.back().start = now - kEnterSeconds;  // stay fully visible, restart progress
        items_.back().duration = duration + kEnterSeconds;
        return;
    }
    if (items_.size() >= kMaxVisible) items_.pop_front();
    Notification n;
    n.title = std::move(t);
    n.message = std::move(m);
    n.start = now;
    n.duration = duration;
    n.id = nextId_++;
    items_.push_back(std::move(n));
}

bool NotificationCenter::update(double now) {
    if (!std::isfinite(now)) return !items_.empty();
    while (!items_.empty() && now >= items_.front().start + items_.front().duration + kExitSeconds) items_.pop_front();
    // Out-of-order expiry (a replaced card may outlive older ones).
    std::erase_if(items_, [&](const Notification& n) { return now >= n.start + n.duration + kExitSeconds; });
    return !items_.empty();
}

}  // namespace motchi::app
