// Copyright (c) 2026 The Motchi authors. MIT License.
#pragma once

#include <cstdint>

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

class SurfaceTracker {
public:
    SurfaceTracker(Session& session, uint64_t approvedWindow) noexcept
        : session_(session), approvedWindow_(approvedWindow) {}

    SurfaceResult publish(const SurfaceFacts& facts) noexcept;
    [[nodiscard]] SurfaceResult lastResult() const noexcept { return lastResult_; }
    [[nodiscard]] motchi_rt_status lastStatus() const noexcept { return lastStatus_; }
    [[nodiscard]] bool published() const noexcept { return havePublished_; }

private:
    friend class FrameGate;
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

    FrameGate(Session& session, uint64_t approvedWindow) noexcept
        : session_(session), surfaces_(session, approvedWindow) {}

    [[nodiscard]] BlockingOperation blockingOperation() noexcept { return BlockingOperation(*this); }
    bool frame(uint64_t nowNs, uint64_t syntheticIntervalNs = 0) noexcept;
    SurfaceResult surface(const SurfaceFacts& facts) noexcept;
    [[nodiscard]] uint64_t droppedFrames() const noexcept { return droppedFrames_; }
    [[nodiscard]] SurfaceTracker& surfaces() noexcept { return surfaces_; }

private:
    void beginBlocking() noexcept { ++blockingDepth_; }
    void endBlocking() noexcept;
    void leaveDelivery() noexcept;
    void flushDeferredSurface() noexcept;

    Session& session_;
    SurfaceTracker surfaces_;
    SurfaceFacts deferredSurface_{};
    uint64_t droppedFrames_ = 0;
    uint32_t blockingDepth_ = 0;
    bool delivering_ = false;
    bool hasDeferredSurface_ = false;
    bool flushingSurface_ = false;
};

// Session owns runtime destruction and its WindowPort. This gate exposes the
// corresponding permission to any additional host-owned surface or image owner.
class TeardownGate {
public:
    explicit TeardownGate(Session& session) noexcept : session_(session) {}
    void requestStop() noexcept;
    void pump() noexcept { session_.pump(); }
    [[nodiscard]] bool windowDestroyPermitted() const noexcept;
    [[nodiscard]] bool unloadPermitted() const noexcept;

private:
    Session& session_;
    bool stopRequested_ = false;
};

}  // namespace motchi::host
