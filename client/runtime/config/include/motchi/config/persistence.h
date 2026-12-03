// Provenance: reference A native/src/app/persistence.h (SHA-256 f970fa4b1554b6bde35bbccfcf38ab8fd57d9650b89f670c01ea0e5c2badf3a8),
// adapted: portable std::jthread/mutex implementation instead of SRWLOCK and a module-pinned thread (thread
// pinning is the host/S02 concern, see `core/thread`); bounded queues; submit/post report refusal; stop
// closes admission first; the mailbox guarantees no wake call after close() returns. A's per-slot
// submitLatest is replaced by store-level coalescing (config_store.h) so superseded saves still get a result.
// Class names and the start/submit/flush/stop and post/drain/close shapes are kept.
// Copyright (c) 2026 The Motchi authors. MIT License; see NOTICE-A.md in this library.
#pragma once
// Background persistence: one long-lived worker thread runs file jobs in submission order, and a mailbox
// hands results back to the overlay thread. Nothing here blocks the render path.
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <atomic>

namespace motchi::app {

// Results posted from the worker, executed by the owner thread (drain()). Bounded. After close(), posts are
// refused, queued items are discarded, and the wake callback is never invoked again (close() waits for a wake
// call already in flight, so a job that outlives its owner cannot reach it). The wake callback must not call
// close() or post() itself.
class Mailbox {
public:
    using Fn = std::function<void()>;
    static constexpr size_t kMaxPending = 256;

    explicit Mailbox(Fn wake = nullptr) : wake_(std::move(wake)) {}

    // False when closed or full (the item is dropped, never queued).
    bool post(Fn fn);
    // Runs queued items on the calling (owner) thread; returns how many ran. Items still queued when close()
    // is called from inside an item are discarded rather than run.
    size_t drain();
    void close();
    [[nodiscard]] bool closed() const { return closed_.load(std::memory_order_acquire); }
    [[nodiscard]] uint64_t dropped() const { return dropped_.load(std::memory_order_relaxed); }

private:
    std::mutex mutex_;
    std::condition_variable inFlightDone_;
    std::deque<Fn> items_;
    Fn wake_;
    size_t wakesInFlight_ = 0;
    std::atomic<bool> closed_{false};
    std::atomic<uint64_t> dropped_{0};
};

class PersistenceWorker {
public:
    using Job = std::function<void()>;
    enum class StopOutcome : uint8_t { Stopped, TimedOut };
    static constexpr size_t kMaxQueued = 64;

    // Starts the worker thread; nullptr if no thread could be created (callers then run jobs inline).
    static std::shared_ptr<PersistenceWorker> start();
    // Requests stop and joins. If the worker is stuck in a job the destructor waits for it: an owner whose
    // stop() returned false must keep the worker alive (quarantine, Runtime V1 "never unload while active").
    ~PersistenceWorker();
    PersistenceWorker(const PersistenceWorker&) = delete;
    PersistenceWorker& operator=(const PersistenceWorker&) = delete;

    // FIFO job. False when the queue is full or the worker is stopping or stopped (the job is not queued).
    [[nodiscard]] bool submit(Job job);
    // Waits until everything submitted so far has run. False on timeout.
    bool flush(uint32_t timeoutMs);
    // Closes admission, runs everything already accepted, then ends the thread. True only if all of that
    // finished within the timeout. Idempotent; a later call may wait further for a worker that was late.
    // flush() and stop() must not be called from a job running on this worker (they would wait for themselves).
    bool stop(uint32_t timeoutMs);
    // Same bounded stop with an explicit result. Calls are serialized so native_handle/cancel/join cannot
    // overlap for the same jthread. A caller behind another stop owner also waits for that bounded attempt.
    // On Windows, timeout requests cancellation of pending synchronous I/O (CancelSynchronousIo); it never
    // terminates the thread.
    [[nodiscard]] StopOutcome stopWithOutcome(uint32_t timeoutMs);
    [[nodiscard]] bool cancellationRequested() const { return cancellationRequested_.load(std::memory_order_acquire); }

    [[nodiscard]] bool accepting() const;
    [[nodiscard]] uint64_t executed() const { return executed_.load(std::memory_order_relaxed); }
    [[nodiscard]] uint64_t rejected() const { return rejected_.load(std::memory_order_relaxed); }

private:
    PersistenceWorker() = default;
    void run(std::stop_token stop);

    mutable std::mutex mutex_;
    std::condition_variable_any work_;
    std::condition_variable idle_;
    std::deque<Job> jobs_;
    bool busy_ = false;
    bool closed_ = false;  // admission closed (stop requested)
    bool exited_ = false;
    std::mutex stopMutex_;
    std::atomic<uint64_t> executed_{0}, rejected_{0};
    std::atomic<bool> cancellationRequested_{false};
    std::jthread thread_;
};

}  // namespace motchi::app
