// Copyright (c) 2026 The Motchi authors. MIT License.
#pragma once

#include <cstdint>
#include <string_view>

#include "motchi/host/session.h"

namespace motchi::host {

class FrameGate;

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

class SurfaceTracker {
public:
    SurfaceTracker(const SurfaceTracker&) = delete;
    SurfaceTracker& operator=(const SurfaceTracker&) = delete;
    SurfaceTracker(SurfaceTracker&&) = delete;
    SurfaceTracker& operator=(SurfaceTracker&&) = delete;

    SurfaceResult publish(const SurfaceFacts& facts) noexcept;
    [[nodiscard]] SurfaceResult lastResult() const noexcept { return lastResult_; }
    [[nodiscard]] motchi_rt_status lastStatus() const noexcept { return lastStatus_; }
    [[nodiscard]] bool published() const noexcept { return havePublished_; }

private:
    friend class FrameGate;
    SurfaceTracker(Session& session, uint64_t approvedWindow) noexcept
        : session_(session), approvedWindow_(approvedWindow) {}
    void attach(FrameGate* gate) noexcept { gate_ = gate; }
    void reject(motchi_rt_status status, SurfaceResult result) noexcept {
        lastStatus_ = status;
        lastResult_ = result;
    }
    motchi_rt_status validate(const SurfaceFacts& facts, motchi_rt_surface_info& out) const noexcept;
    bool equalPublished(const motchi_rt_surface_info& surface) const noexcept;
    SurfaceResult publishValidated(const SurfaceFacts& facts) noexcept;

    Session& session_;
    const uint64_t approvedWindow_;
    motchi_rt_surface_info published_{};
    uint64_t publishedRuntimeGeneration_ = 0;
    SurfaceResult lastResult_ = SurfaceResult::Rejected;
    motchi_rt_status lastStatus_ = MOTCHI_RT_OK;
    bool havePublished_ = false;
    FrameGate* gate_ = nullptr;
};

class FrameGate {
public:
    class BlockingOperation {
    public:
        explicit BlockingOperation(FrameGate& gate) noexcept : gate_(&gate) { gate_->beginBlocking(); }
        ~BlockingOperation() { if (gate_) gate_->endBlocking(); }
        BlockingOperation(const BlockingOperation&) = delete;
        BlockingOperation& operator=(const BlockingOperation&) = delete;
        BlockingOperation(BlockingOperation&& other) noexcept : gate_(other.gate_) { other.gate_ = nullptr; }
        BlockingOperation& operator=(BlockingOperation&&) = delete;

    private:
        FrameGate* gate_;
    };

    FrameGate(const motchi_rt_api_v1& api, WindowPort& window, uint64_t approvedWindow) noexcept
        : window_(window), session_(api, window), surfaces_(session_, approvedWindow) { surfaces_.attach(this); }
    FrameGate(const FrameGate&) = delete;
    FrameGate& operator=(const FrameGate&) = delete;
    FrameGate(FrameGate&&) = delete;
    FrameGate& operator=(FrameGate&&) = delete;

    [[nodiscard]] BlockingOperation blockingOperation() noexcept { return BlockingOperation(*this); }
    motchi_rt_status start(uint64_t handle, std::string_view root, uint32_t readyTimeoutMs) noexcept;
    void pump() noexcept;
    void close() noexcept;
    bool frame(uint64_t nowNs, uint64_t syntheticIntervalNs = 0) noexcept;
    SurfaceResult surface(const SurfaceFacts& facts) noexcept;
    [[nodiscard]] uint32_t state() const noexcept { return session_.state(); }
    [[nodiscard]] uint64_t droppedFrames() const noexcept { return droppedFrames_; }
    [[nodiscard]] SurfaceTracker& surfaces() noexcept { return surfaces_; }

private:
    friend class TeardownGate;
    void beginBlocking() noexcept { ++blockingDepth_; }
    void endBlocking() noexcept;
    void flushDeferredSurface() noexcept;
    void enterSessionCall() noexcept { ++sessionCallDepth_; }
    void leaveSessionCall() noexcept;

    WindowPort& window_;
    Session session_;
    SurfaceTracker surfaces_;
    SurfaceFacts deferredSurface_{};
    uint64_t droppedFrames_ = 0;
    uint32_t blockingDepth_ = 0;
    uint32_t sessionCallDepth_ = 0;
    uint64_t lifetime_ = 0;
    uint64_t pendingLifetime_ = 0;
    [[nodiscard]] bool callActive() const noexcept { return sessionCallDepth_ != 0; }
    [[nodiscard]] uint64_t lifetime() const noexcept { return lifetime_; }
    bool hasDeferredSurface_ = false;
    bool flushingSurface_ = false;
};

// Session owns runtime destruction and its WindowPort. This gate exposes the
// corresponding permission to any additional host-owned surface or image owner.
class TeardownGate {
public:
    explicit TeardownGate(FrameGate& gate) noexcept : gate_(gate) {}
    void requestStop() noexcept;
    void pump() noexcept;
    [[nodiscard]] bool windowDestroyPermitted() const noexcept;
    [[nodiscard]] bool unloadPermitted() const noexcept;

private:
    FrameGate& gate_;
    bool stopRequested_ = false;
    uint64_t stopLifetime_ = 0;
    uint64_t completedLifetime_ = 0;
};

}  // namespace motchi::host
