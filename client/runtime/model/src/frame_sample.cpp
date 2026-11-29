// Copyright (c) 2026 The Motchi authors. MIT License.
#include "motchi/model/frame_sample.h"

#include <algorithm>
#include <cmath>

#include "motchi/runtime_v1_reference.h"

namespace motchi::app {
namespace {

constexpr uint64_t kFpsMask = 0xFFFFu;
constexpr uint64_t kSyntheticBit = uint64_t{1} << 16;
constexpr uint64_t kValidBit = uint64_t{1} << 17;
constexpr unsigned kTimeShift = 18;
constexpr uint64_t kTimeMask = (uint64_t{1} << (64 - kTimeShift)) - 1;
constexpr uint64_t kNsPerMs = 1'000'000;
constexpr uint64_t kMaxFramesPerSample = uint64_t{1} << 32;  // bounds a hostile index jump

}  // namespace

motchi_rt_status frameSampleFromContract(const motchi_rt_frame_sample* in, uint64_t lastIndex, FrameSample& out) {
    const motchi_rt_status st = motchi_rt_validate_frame_sample(in, lastIndex);
    if (st != MOTCHI_RT_OK) return st;
    out.flags = in->flags;
    out.frameIndex = in->frame_index;
    out.timestampNs = in->timestamp_ns;
    out.intervalNs = in->interval_ns;
    return MOTCHI_RT_OK;
}

void FpsSampler::setSource(SampleSource source) {
    source_.store(source, std::memory_order_release);
    published_.store(0, std::memory_order_release);
}

void FpsSampler::clearWindow() {
    windowFrames_ = 0;
    windowNs_ = 0;
    windowStartReceivedNs_ = 0;
}

void FpsSampler::resetDispatchState() {
    lastIndex_ = 0;
    haveTimestamp_ = false;
    lastTimestampNs_ = 0;
    lastReceivedNs_ = 0;
    clearWindow();
}

void FpsSampler::reset() {
    resetDispatchState();
    published_.store(0, std::memory_order_release);
}

SampleVerdict FpsSampler::offer(const motchi_rt_frame_sample& sample, uint64_t receivedNs) {
    if (source_.load(std::memory_order_acquire) == SampleSource::None) return SampleVerdict::Unavailable;
    FrameSample converted;
    const motchi_rt_status st = frameSampleFromContract(&sample, lastIndex_, converted);
    if (st == MOTCHI_RT_DROPPED) return SampleVerdict::Dropped;
    if (st != MOTCHI_RT_OK) return SampleVerdict::Rejected;
    return offer(converted, receivedNs);
}

SampleVerdict FpsSampler::offer(const FrameSample& s, uint64_t receivedNs) {
    const SampleSource src = source_.load(std::memory_order_acquire);
    if (src != seenSource_) {  // a new source starts a new frame counter
        seenSource_ = src;
        resetDispatchState();
    }
    if (src == SampleSource::None) return SampleVerdict::Unavailable;

    // The same checks as the contract's reference validator, repeated here so the model never trusts its caller.
    constexpr uint32_t kKnown = FrameSample::kHasTimestamp | FrameSample::kHasInterval | FrameSample::kSynthetic;
    if ((s.flags & ~kKnown) != 0) return SampleVerdict::Rejected;
    if (!s.hasTimestamp() && !s.hasInterval()) return SampleVerdict::Rejected;
    if (s.hasInterval() && (s.intervalNs == 0 || s.intervalNs > MOTCHI_RT_MAX_FRAME_INTERVAL_NS))
        return SampleVerdict::Rejected;
    if (s.hasTimestamp() && s.timestampNs == 0) return SampleVerdict::Rejected;
    // A synthetic sample is never a game counter, and a game counter is never labelled synthetic.
    if (s.synthetic() != (src == SampleSource::Synthetic)) return SampleVerdict::Rejected;

    // Stale or duplicate: the frame counter must strictly increase (the first index must be at least 1).
    if (s.frameIndex <= lastIndex_) return SampleVerdict::Dropped;

    uint64_t dtNs = 0;
    uint64_t frames = 1;
    if (s.hasInterval()) {
        dtNs = s.intervalNs;
    } else if (haveTimestamp_) {
        if (s.timestampNs <= lastTimestampNs_) return SampleVerdict::Dropped;  // time did not advance
        dtNs = s.timestampNs - lastTimestampNs_;
        frames = std::min(s.frameIndex - lastIndex_, kMaxFramesPerSample);
    }

    // Commit the ordering state: from here the sample is accepted and later ones must be newer.
    lastIndex_ = s.frameIndex;
    if (s.hasTimestamp() && (!haveTimestamp_ || s.timestampNs > lastTimestampNs_)) lastTimestampNs_ = s.timestampNs;
    if (s.hasTimestamp()) haveTimestamp_ = true;

    // A long silence (receipt gap) or a timestamp gap beyond the contract's maximum frame interval restarts the
    // window, so old and new timing never blend into one value.
    const bool silent = lastReceivedNs_ != 0 && receivedNs > lastReceivedNs_ && receivedNs - lastReceivedNs_ > kStaleNs;
    const bool paused = !s.hasInterval() && dtNs > MOTCHI_RT_MAX_FRAME_INTERVAL_NS;
    if (silent || paused) {
        clearWindow();
        if (!s.hasInterval()) dtNs = 0;
    }
    lastReceivedNs_ = receivedNs;
    if (dtNs == 0) return SampleVerdict::Coalesced;  // first timestamp: nothing to measure yet

    if (windowFrames_ == 0) windowStartReceivedNs_ = receivedNs;
    windowFrames_ += frames;
    windowNs_ += dtNs;
    const bool windowFull = windowNs_ >= kPublishWindowNs;
    const bool receiptElapsed =
        receivedNs >= windowStartReceivedNs_ && receivedNs - windowStartReceivedNs_ >= kMaxWindowReceiptNs;
    if (!windowFull && !receiptElapsed) return SampleVerdict::Coalesced;

    const double fps = static_cast<double>(windowFrames_) * 1e9 / static_cast<double>(windowNs_);
    const int shown = static_cast<int>(std::clamp(std::llround(fps), 0ll, static_cast<long long>(kMaxFps)));
    uint64_t packed = static_cast<uint64_t>(shown) & kFpsMask;
    if (s.synthetic()) packed |= kSyntheticBit;
    packed |= kValidBit;
    packed |= ((receivedNs / kNsPerMs) & kTimeMask) << kTimeShift;
    published_.store(packed, std::memory_order_release);
    clearWindow();
    return SampleVerdict::Published;
}

FpsReading FpsSampler::read(uint64_t nowNs) const {
    FpsReading r;
    const SampleSource src = source_.load(std::memory_order_acquire);
    if (src == SampleSource::None) return r;
    const uint64_t p = published_.load(std::memory_order_acquire);
    if ((p & kValidBit) == 0) return r;
    const bool synthetic = (p & kSyntheticBit) != 0;
    if (synthetic != (src == SampleSource::Synthetic)) return r;  // a reading from before a source change
    const uint64_t receivedNs = ((p >> kTimeShift) & kTimeMask) * kNsPerMs;
    const uint64_t age = nowNs > receivedNs ? nowNs - receivedNs : 0;
    if (age > kStaleNs) return r;
    r.visible = true;
    r.fps = static_cast<int>(p & kFpsMask);
    r.synthetic = synthetic;
    return r;
}

}  // namespace motchi::app
