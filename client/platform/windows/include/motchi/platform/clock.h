// Provenance: reference A native/src/core/clock.h (SHA-256 917a983a937565cc1a1b04d0d036868b082411469e3508d734ad4568ec7a68d2),
// adapted: include path, overflow-free nanosecond conversion added.
// Copyright (c) 2026 The Motchi authors. MIT License; see NOTICE-A.md in this library.
#pragma once
#include <cstdint>

#include "motchi/platform/win32.h"

namespace motchi::core {

// Monotonic high-resolution clock (QueryPerformanceCounter). Never use wall-clock time for deadlines.
class Clock {
public:
    static double seconds() noexcept {
        LARGE_INTEGER c;
        QueryPerformanceCounter(&c);
        return static_cast<double>(c.QuadPart) * invFrequency();
    }
    static int64_t ticks() noexcept {
        LARGE_INTEGER c;
        QueryPerformanceCounter(&c);
        return c.QuadPart;
    }
    static double ticksToMs(int64_t t) noexcept { return static_cast<double>(t) * invFrequency() * 1000.0; }

    // Exact integer conversion of a non-negative tick count to nanoseconds without intermediate overflow.
    static uint64_t ticksToNs(int64_t t) noexcept {
        if (t <= 0) return 0;
        const auto f = static_cast<uint64_t>(frequency());
        const auto u = static_cast<uint64_t>(t);
        return (u / f) * 1000000000ull + ((u % f) * 1000000000ull) / f;
    }
    // Monotonic nanoseconds since an arbitrary epoch (Runtime V1 timestamp_ns).
    static uint64_t nanoseconds() noexcept { return ticksToNs(ticks()); }

    static int64_t frequency() noexcept {
        static const int64_t f = [] {
            LARGE_INTEGER q;
            QueryPerformanceFrequency(&q);
            return q.QuadPart;
        }();
        return f;
    }

private:
    static double invFrequency() noexcept {
        static const double inv = 1.0 / static_cast<double>(frequency());
        return inv;
    }
};

}  // namespace motchi::core
