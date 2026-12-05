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

// Owns the sole Session for one approved host window. All host events enter
// through this object so dispatch, deferred surfaces, close and teardown share
// one lifetime and one busy state.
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
    void leaveCall() noexcept;
    void leaveBlocking() noexcept;
    void service() noexcept;
    void flushSurfaces() noexcept;
    [[nodiscard]] bool busy() const noexcept { return blockingDepth_ != 0 || sessionCallDepth_ != 0; }
    [[nodiscard]] bool validate(const SurfaceFacts& facts, motchi_rt_surface_info& out) const noexcept;
    [[nodiscard]] bool usable(const SurfaceFacts& facts) const noexcept;
    void rememberSurface(const SurfaceFacts& facts) noexcept;
    void clearPending() noexcept;
    void publish(const SurfaceFacts& facts) noexcept;

    WindowPort& window_;
    const uint64_t approvedWindow_;
    Session session_;
    SurfaceFacts pendingSurface_{};
    motchi_rt_surface_info publishedSurface_{};
    SurfaceResult surfaceResult_ = SurfaceResult::Rejected;
    motchi_rt_status surfaceStatus_ = MOTCHI_RT_OK;
    uint64_t publishedRuntimeGeneration_ = 0;
    uint64_t droppedFrames_ = 0;
    uint64_t lifetime_ = 0;
    uint32_t blockingDepth_ = 0;
    uint32_t sessionCallDepth_ = 0;
    uint32_t callDepth_ = 0;
    uint32_t surfaceDeliveriesThisCall_ = 0;
    bool havePendingSurface_ = false;
    bool havePublishedSurface_ = false;
    bool lostFocus_ = false;
    bool lostVisibility_ = false;
    bool lostUsability_ = false;
    bool closeLatched_ = false;
    bool closeExecuted_ = false;
    bool lifetimeStarted_ = false;
};

}  // namespace motchi::host
