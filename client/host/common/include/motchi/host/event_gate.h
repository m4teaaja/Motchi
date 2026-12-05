// Copyright (c) 2026 The Motchi authors. MIT License.
#pragma once

#include <cstdint>
#include <string_view>
#include <utility>

#include "motchi/host/session.h"

namespace motchi::host {

struct SurfaceFacts {
    uint64_t window = 0;
    uint32_t clientWidth = 0;
    uint32_t clientHeight = 0;
    uint32_t framebufferWidth = 0;
    uint32_t framebufferHeight = 0;
    uint32_t dpiX = 0;
    uint32_t dpiY = 0;
    bool focused = false;
    bool visible = false;
    bool minimized = false;
};

enum class SurfaceResult : uint8_t {
    Published,
    Unchanged,
    Deferred,
    Rejected,
    RestartRequired,
};

// The only entry for a game host into the Session of one approved window.
// Busy means an open blocking scope or a Session call made by this gate.
//
// - input and cancel always reach Session.
// - While busy, only the newest surface fact is kept. A fact that shows lost
//   focus, lost visibility or minimization calls Session::cancel() at once.
//   A 0x0 framebuffer is unknown, not lost.
// - surface(), pump() and the end of a blocking scope settle an idle gate: execute
//   a latched close, or else deliver the newest surface once, then pump. A latched
//   close has priority and also runs when the outermost gate call returns. Facts that
//   arrive during a delivery or another Session call wait for a posted wake;
//   wakeDispatch() is never run synchronously.
// - Frames are dropped while busy, while a close is latched or while a surface
//   is pending.
// - Teardown is permitted only when the lifetime has started, Session reports
//   stopped and no gate or Session call is on the stack.
// Retained input pairing belongs to Session and follows CE-10, also after close.
class FrameGate {
public:
    class BlockingScope {
    public:
        ~BlockingScope() noexcept;
        BlockingScope(const BlockingScope&) = delete;
        BlockingScope& operator=(const BlockingScope&) = delete;
        BlockingScope(BlockingScope&& other) noexcept : gate_(std::exchange(other.gate_, nullptr)) {}
        BlockingScope& operator=(BlockingScope&&) = delete;

    private:
        friend class FrameGate;
        explicit BlockingScope(FrameGate& gate) noexcept;
        FrameGate* gate_;
    };

    FrameGate(const motchi_rt_api_v1& api, WindowPort& window, uint64_t approvedWindow) noexcept;
    ~FrameGate() = default;
    FrameGate(const FrameGate&) = delete;
    FrameGate& operator=(const FrameGate&) = delete;
    FrameGate(FrameGate&&) = delete;
    FrameGate& operator=(FrameGate&&) = delete;

    [[nodiscard]] BlockingScope blockingScope() noexcept { return BlockingScope(*this); }
    motchi_rt_status start(std::string_view root, uint32_t readyTimeoutMs) noexcept;
    SurfaceResult surface(const SurfaceFacts& facts) noexcept;
    bool frame(uint64_t nowNs, uint64_t syntheticIntervalNs = 0) noexcept;
    uint8_t input(motchi_rt_input_event event) noexcept;
    void cancel() noexcept;
    void close() noexcept;
    void pump() noexcept;

    [[nodiscard]] motchi_rt_status result() const noexcept { return session_.result(); }
    [[nodiscard]] uint32_t state() const noexcept { return session_.state(); }
    [[nodiscard]] uint64_t runtimeGeneration() const noexcept { return session_.runtimeGeneration(); }
    [[nodiscard]] SurfaceResult surfaceResult() const noexcept { return surfaceResult_; }
    [[nodiscard]] motchi_rt_status surfaceStatus() const noexcept { return surfaceStatus_; }
    [[nodiscard]] uint64_t droppedFrames() const noexcept { return droppedFrames_; }
    [[nodiscard]] bool teardownPermitted() const noexcept;
    [[nodiscard]] bool unloadPermitted() const noexcept { return teardownPermitted(); }

private:
    class CallScope {
    public:
        explicit CallScope(FrameGate& gate) noexcept;
        ~CallScope() noexcept;
        CallScope(const CallScope&) = delete;
        CallScope& operator=(const CallScope&) = delete;
    private:
        FrameGate& gate_;
    };
    class SessionScope {
    public:
        explicit SessionScope(FrameGate& gate) noexcept;
        ~SessionScope() noexcept;
        SessionScope(const SessionScope&) = delete;
        SessionScope& operator=(const SessionScope&) = delete;
    private:
        FrameGate& gate_;
    };

    friend class BlockingScope;
    void leftOutermostCall() noexcept;
    void postWake() noexcept;
    void runLatchedClose() noexcept;
    SurfaceResult settle() noexcept;
    void deliver(const SurfaceFacts& facts) noexcept;
    [[nodiscard]] bool busy() const noexcept { return blockingDepth_ != 0 || sessionCallDepth_ != 0; }
    [[nodiscard]] bool validate(const SurfaceFacts& facts, motchi_rt_surface_info& out) const noexcept;

    WindowPort& window_;
    const uint64_t approvedWindow_;
    Session session_;
    SurfaceFacts pendingSurface_{};
    motchi_rt_surface_info publishedSurface_{};
    SurfaceResult surfaceResult_ = SurfaceResult::Rejected;
    motchi_rt_status surfaceStatus_ = MOTCHI_RT_OK;
    uint64_t publishedRuntimeGeneration_ = 0;
    uint64_t droppedFrames_ = 0;
    uint32_t blockingDepth_ = 0;
    uint32_t sessionCallDepth_ = 0;
    uint32_t callDepth_ = 0;
    bool settling_ = false;
    bool wakePosted_ = false;
    bool wakeOwed_ = false;
    bool havePendingSurface_ = false;
    bool havePublishedSurface_ = false;
    bool closeLatched_ = false;
    bool lifetimeStarted_ = false;
};

}  // namespace motchi::host
