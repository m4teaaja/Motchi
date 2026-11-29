// Provenance: reference A native/src/core/event_queue.h (SHA-256 aaa3299a1bdc634e29d4bd877835ca7e7c1dfab9c8e56e5230247b271fc34f5b),
// adapted: include paths and valid() for a failed event creation; queue behavior unchanged.
// Copyright (c) 2026 The Motchi authors. MIT License; see NOTICE-A.md in this library.
#pragma once
// Bounded multi-producer / single-consumer queue. Producers never allocate and never block
// beyond a short SRW critical section; the consumer is woken through an auto-reset event.
//
// The last `Reserve` slots are kept for *critical* items (button/key releases, commands,
// cancellation): ordinary items are rejected once only the reserve is left, so a flood of mouse
// moves or key repeats can never push out the release that ends a drag.
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>

#include "motchi/platform/unique_handle.h"
#include "motchi/platform/win32.h"

namespace motchi::core {

template <class T, size_t N, size_t Reserve = N / 8>
class BoundedQueue {
    static_assert(N > 0 && (N & (N - 1)) == 0, "capacity must be a power of two");
    static_assert(Reserve < N, "the reserve must leave room for ordinary items");

public:
    BoundedQueue() : wake_(CreateEventW(nullptr, FALSE, FALSE, nullptr)) {}

    // False when the wake event could not be created; the owner must not start a consumer then.
    [[nodiscard]] bool valid() const noexcept { return static_cast<bool>(wake_); }

    // `coalesce(last, incoming)` may merge the new item into the newest queued one (returns true).
    // Merging never changes the order of the remaining items.
    template <class Coalesce>
    bool push(const T& item, bool critical, Coalesce&& coalesce) {
        bool pushed = true;
        AcquireSRWLockExclusive(&lock_);
        if (count_ > 0 && coalesce(items_[(head_ + count_ - 1) & (N - 1)], item)) {
            // merged
        } else if (count_ >= (critical ? N : N - Reserve)) {
            pushed = false;
            (critical ? criticalDropped_ : dropped_).fetch_add(1, std::memory_order_relaxed);
        } else {
            items_[(head_ + count_) & (N - 1)] = item;
            ++count_;
        }
        ReleaseSRWLockExclusive(&lock_);
        if (pushed) SetEvent(wake_.get());
        return pushed;
    }
    bool push(const T& item, bool critical = false) {
        return push(item, critical, [](T&, const T&) { return false; });
    }

    size_t drain(T* out, size_t max) {
        AcquireSRWLockExclusive(&lock_);
        const size_t n = count_ < max ? count_ : max;
        for (size_t i = 0; i < n; ++i) out[i] = items_[(head_ + i) & (N - 1)];
        head_ = (head_ + n) & (N - 1);
        count_ -= n;
        ReleaseSRWLockExclusive(&lock_);
        return n;
    }

    void wake() { SetEvent(wake_.get()); }
    [[nodiscard]] HANDLE event() const { return wake_.get(); }
    [[nodiscard]] uint64_t dropped() const { return dropped_.load(std::memory_order_relaxed); }
    [[nodiscard]] uint64_t criticalDropped() const { return criticalDropped_.load(std::memory_order_relaxed); }
    [[nodiscard]] size_t size() const {
        AcquireSRWLockShared(&lock_);
        const size_t n = count_;
        ReleaseSRWLockShared(&lock_);
        return n;
    }

private:
    mutable SRWLOCK lock_ = SRWLOCK_INIT;
    std::array<T, N> items_{};
    size_t head_ = 0;
    size_t count_ = 0;
    std::atomic<uint64_t> dropped_{0};
    std::atomic<uint64_t> criticalDropped_{0};
    UniqueHandle wake_;
};

}  // namespace motchi::core
