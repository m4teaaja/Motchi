// Provenance: reference A native/src/app/persistence.cpp (SHA-256 1720e93255be7d3ebf76d585ec3c9b4bcd02041f2f58930287c62f539c4e5237),
// adapted: see persistence.h. Copyright (c) 2026 The Motchi authors. MIT License; see NOTICE-A.md in this library.
#include "motchi/config/persistence.h"

#include <chrono>
#include <new>
#include <system_error>

#ifdef _WIN32
#include "motchi/platform/win32.h"
#endif

namespace motchi::app {

// ---------------------------------------------------------------- Mailbox

bool Mailbox::post(Fn fn) {
    Fn wake;
    {
        std::lock_guard lock(mutex_);
        if (closed_.load(std::memory_order_relaxed) || items_.size() >= kMaxPending) {
            dropped_.fetch_add(1, std::memory_order_relaxed);
            return false;
        }
        items_.push_back(std::move(fn));
        if (wake_) {
            wake = wake_;
            ++wakesInFlight_;
        }
    }
    if (wake) {
        try {
            wake();
        } catch (...) {
            // A throwing wake callback must not wedge close().
        }
        std::lock_guard lock(mutex_);
        if (--wakesInFlight_ == 0) inFlightDone_.notify_all();
    }
    return true;
}

size_t Mailbox::drain() {
    std::deque<Fn> local;
    {
        std::lock_guard lock(mutex_);
        local.swap(items_);
    }
    size_t ran = 0;
    for (Fn& f : local) {
        if (closed_.load(std::memory_order_acquire)) break;  // closed from inside an item: the rest is dropped
        f();
        ++ran;
    }
    return ran;
}

void Mailbox::close() {
    std::unique_lock lock(mutex_);
    closed_.store(true, std::memory_order_release);
    items_.clear();
    wake_ = nullptr;
    inFlightDone_.wait(lock, [this] { return wakesInFlight_ == 0; });
}

// ---------------------------------------------------------------- PersistenceWorker

std::shared_ptr<PersistenceWorker> PersistenceWorker::start() {
    std::shared_ptr<PersistenceWorker> w(new (std::nothrow) PersistenceWorker());
    if (!w) return nullptr;
    try {
        PersistenceWorker* raw = w.get();
        w->thread_ = std::jthread([raw](std::stop_token st) { raw->run(st); });
    } catch (const std::system_error&) {
        return nullptr;
    }
    return w;
}

PersistenceWorker::~PersistenceWorker() {
    {
        std::lock_guard lock(mutex_);
        closed_ = true;
    }
    thread_.request_stop();
    // thread_ is the last member: it is joined (after the remaining accepted jobs ran) before the others die.
}

bool PersistenceWorker::submit(Job job) {
    {
        std::lock_guard lock(mutex_);
        if (closed_ || !job || jobs_.size() >= kMaxQueued) {
            rejected_.fetch_add(1, std::memory_order_relaxed);
            return false;
        }
        jobs_.push_back(std::move(job));
    }
    work_.notify_one();
    return true;
}

bool PersistenceWorker::accepting() const {
    std::lock_guard lock(mutex_);
    return !closed_ && !exited_;
}

bool PersistenceWorker::flush(uint32_t timeoutMs) {
    std::unique_lock lock(mutex_);
    return idle_.wait_for(lock, std::chrono::milliseconds(timeoutMs), [this] { return jobs_.empty() && !busy_; });
}

bool PersistenceWorker::stop(uint32_t timeoutMs) {
    return stopWithOutcome(timeoutMs) == StopOutcome::Stopped;
}

PersistenceWorker::StopOutcome PersistenceWorker::stopWithOutcome(uint32_t timeoutMs) {
    std::lock_guard stopOwner(stopMutex_);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    bool drained = false;
    {
        std::unique_lock lock(mutex_);
        closed_ = true;  // admission closed before anything else: no job can arrive behind the drain
        drained = idle_.wait_until(lock, deadline, [this] { return jobs_.empty() && !busy_; });
    }
    if (!drained) {
        cancellationRequested_.store(true, std::memory_order_release);
#ifdef _WIN32
        // This only asks Windows to cancel pending synchronous I/O issued by this thread. It cannot safely
        // cancel arbitrary waits or guarantee that a filesystem/driver completes promptly.
        if (thread_.joinable()) (void)CancelSynchronousIo(thread_.native_handle());
#endif
    }
    thread_.request_stop();
    bool exited = false;
    {
        std::unique_lock lock(mutex_);
        exited = idle_.wait_until(lock, deadline, [this] { return exited_; });
    }
    if (exited && thread_.joinable() && thread_.get_id() != std::this_thread::get_id()) thread_.join();
    return drained && exited ? StopOutcome::Stopped : StopOutcome::TimedOut;
}

void PersistenceWorker::run(std::stop_token stop) {
    for (;;) {
        Job job;
        {
            std::unique_lock lock(mutex_);
            work_.wait(lock, stop, [this] { return !jobs_.empty(); });
            if (jobs_.empty()) break;  // stop requested and everything accepted has run
            job = std::move(jobs_.front());
            jobs_.pop_front();
            busy_ = true;
        }
        try {
            job();
        } catch (...) {
            // A failing job must not take the worker down; its owner already reports failures through results.
        }
        executed_.fetch_add(1, std::memory_order_relaxed);
        {
            std::lock_guard lock(mutex_);
            busy_ = false;
        }
        idle_.notify_all();
    }
    {
        std::lock_guard lock(mutex_);
        exited_ = true;
    }
    idle_.notify_all();
}

}  // namespace motchi::app
