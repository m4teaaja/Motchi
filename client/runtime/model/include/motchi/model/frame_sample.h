// Host frame samples as the model consumes them (Runtime V1 `frame_sample`). Independently authored for the
// product from the contract text and from the observable behaviour of reference B's FPS readout; no source
// from B is used (OD-06).
// Copyright (c) 2026 The Motchi authors. MIT License.
#pragma once
#include <atomic>
#include <cstdint>

#include "motchi/runtime_v1.h"

namespace motchi::app {

// One immutable host timing sample. Mirrors motchi_rt_frame_sample without the ABI framing fields.
struct FrameSample {
    static constexpr uint32_t kHasTimestamp = MOTCHI_RT_SAMPLE_HAS_TIMESTAMP;
    static constexpr uint32_t kHasInterval = MOTCHI_RT_SAMPLE_HAS_INTERVAL;
    static constexpr uint32_t kSynthetic = MOTCHI_RT_SAMPLE_SYNTHETIC;

    uint32_t flags = 0;
    uint64_t frameIndex = 0;   // host frame counter, strictly increasing
    uint64_t timestampNs = 0;  // monotonic time of the host frame (kHasTimestamp)
    uint64_t intervalNs = 0;   // duration of the previous presented host frame (kHasInterval)

    [[nodiscard]] bool synthetic() const { return (flags & kSynthetic) != 0; }
    [[nodiscard]] bool hasTimestamp() const { return (flags & kHasTimestamp) != 0; }
    [[nodiscard]] bool hasInterval() const { return (flags & kHasInterval) != 0; }
};

// What the FPS display accepts. The default is None: no approved host counter, nothing is shown.
//  - Real: a host that negotiated FRAME_SAMPLES for an approved game. SYNTHETIC samples are rejected.
//  - Synthetic: the standalone harness. Only SYNTHETIC samples are accepted, and the readout says so.
enum class SampleSource : uint8_t { None, Real, Synthetic };

enum class SampleVerdict : uint8_t {
    Published,    // accepted; the displayed value was updated
    Coalesced,    // accepted; folded into the current window (bounded update cadence)
    Dropped,      // stale or duplicate (frame index or time did not advance): ignored, success category
    Rejected,     // malformed or from the wrong source: ignored
    Unavailable,  // no approved counter (SampleSource::None)
};

// Converts a contract sample, validating it with the contract's own reference rules (size, flags, interval
// bounds). `lastIndex` is the previous accepted index, so a stale sample reports MOTCHI_RT_DROPPED.
// Returns the contract status; `out` is written only for MOTCHI_RT_OK.
[[nodiscard]] motchi_rt_status frameSampleFromContract(const motchi_rt_frame_sample* in, uint64_t lastIndex,
                                                       FrameSample& out);

struct FpsReading {
    bool visible = false;
    int fps = 0;
    bool synthetic = false;
};

// Turns host frame samples into a displayable FPS value.
//  - offer() is called on the host dispatch thread only (serialised by Runtime V1). It never allocates,
//    blocks or touches the disk, and costs O(1) per sample however many arrive.
//  - read() may be called from any thread (the renderer); it is lock-free and returns the last published
//    value, hidden when the sample source is None, when nothing was published, or when the newest published
//    value is older than kStaleNs by the caller's monotonic clock.
//  - The value is derived only from host frame timing. There is no way to feed it overlay presents.
//  - The displayed value changes at most once per kPublishWindowNs of host time (or kMaxWindowReceiptNs of
//    receipt time for degenerate sample streams), so high-frequency samples are coalesced.
class FpsSampler {
public:
    static constexpr uint64_t kPublishWindowNs = 250'000'000;      // host time per published value
    static constexpr uint64_t kMaxWindowReceiptNs = 1'000'000'000;  // publish anyway after this much receipt time
    static constexpr uint64_t kStaleNs = 2'000'000'000;             // hide when no fresh value
    static constexpr int kMaxFps = 9999;

    void setSource(SampleSource source);  // any thread; changing it clears the readout
    [[nodiscard]] SampleSource source() const { return source_.load(std::memory_order_acquire); }

    // `receivedNs` is the dispatch thread's monotonic clock (motchi::core::Clock::nanoseconds()) at receipt.
    SampleVerdict offer(const FrameSample& sample, uint64_t receivedNs);
    // Validates a contract sample first. A contract-level stale sample is Dropped, a malformed one Rejected.
    SampleVerdict offer(const motchi_rt_frame_sample& sample, uint64_t receivedNs);

    // Dispatch thread. Forgets the readout and the frame counter (new surface generation or new host session).
    void reset();

    [[nodiscard]] FpsReading read(uint64_t nowNs) const;

private:
    void clearWindow();
    void resetDispatchState();

    std::atomic<SampleSource> source_{SampleSource::None};
    // Published reading: bits 0-15 fps, 16 synthetic, 17 valid, 18-63 receipt time in milliseconds.
    std::atomic<uint64_t> published_{0};

    // Dispatch-thread state.
    SampleSource seenSource_ = SampleSource::None;
    bool haveIndex_ = false;
    uint64_t lastIndex_ = 0;
    bool haveTimestamp_ = false;
    uint64_t lastTimestampNs_ = 0;
    uint64_t lastReceivedNs_ = 0;
    uint64_t windowFrames_ = 0;
    uint64_t windowNs_ = 0;
    uint64_t windowStartReceivedNs_ = 0;
};

}  // namespace motchi::app
