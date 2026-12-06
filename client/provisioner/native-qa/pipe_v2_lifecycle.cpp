#include "pipe_v2_lifecycle.hpp"

#include <utility>

namespace motchi::provisioner::qa {

PipeV2Lifecycle::PipeV2Lifecycle(Clock clock, PipeV2Backend& backend)
    : clock_(std::move(clock)), backend_(backend) {}

LifecycleResult PipeV2Lifecycle::begin(std::uint32_t generation) {
    if (state_ != LifecycleState::idle || generation == 0) return LifecycleResult::wrong_state;
    generation_ = generation;
    state_ = LifecycleState::running;
    return LifecycleResult::accepted;
}

LifecycleResult PipeV2Lifecycle::expire(LifecycleState retryState) {
    state_ = LifecycleState::cancelling;
    const bool cleaned = backend_.cleanup();
    if (!cleaned) {
        state_ = LifecycleState::quarantined;
        return LifecycleResult::backend_failure;
    }
#if defined(MOTCHI_MUTATE_expiry_terminality)
    state_ = retryState;
#else
    (void)retryState;
    state_ = LifecycleState::failed;
#endif
    return LifecycleResult::expired;
}

LifecycleResult PipeV2Lifecycle::readPayload() {
    if (backend_.readPayload()) return LifecycleResult::accepted;
    state_ = LifecycleState::cancelling;
    const bool cleaned = backend_.cleanup();
    state_ = cleaned ? LifecycleState::failed : LifecycleState::quarantined;
    return LifecycleResult::backend_failure;
}

LifecycleResult PipeV2Lifecycle::offer(std::uint32_t generation, std::int64_t expiresAtMs) {
    if (state_ != LifecycleState::running) return LifecycleResult::wrong_state;
    if (generation != generation_) return LifecycleResult::wrong_generation;
    state_ = LifecycleState::offering;
    if (expiresAtMs <= clock_()) return expire(LifecycleState::running);
    expiresAtMs_ = expiresAtMs;
    state_ = LifecycleState::offered;
    return LifecycleResult::accepted;
}

LifecycleResult PipeV2Lifecycle::cancel(std::uint32_t generation) {
    if (state_ != LifecycleState::running && state_ != LifecycleState::offered &&
        state_ != LifecycleState::quarantined)
        return LifecycleResult::wrong_state;
    if (generation != generation_) return LifecycleResult::wrong_generation;
#if defined(MOTCHI_MUTATE_cleanup)
    state_ = LifecycleState::cancelled;
    (void)backend_.cleanup();
#else
    state_ = LifecycleState::cancelling;
    const bool cleaned = backend_.cleanup();
    if (!cleaned) {
        state_ = LifecycleState::quarantined;
        return LifecycleResult::backend_failure;
    }
    state_ = LifecycleState::cancelled;
#endif
    return LifecycleResult::accepted;
}

LifecycleResult PipeV2Lifecycle::consume(std::uint32_t generation) {
    if (state_ != LifecycleState::offered) return LifecycleResult::wrong_state;
    if (generation != generation_) return LifecycleResult::wrong_generation;
    // Reserve the transition before invoking injected code. Reentrant cancel or
    // consume calls cannot retire or read the same generation concurrently.
    state_ = LifecycleState::consuming;
#if defined(MOTCHI_MUTATE_read_gate)
    if (readPayload() != LifecycleResult::accepted) return LifecycleResult::backend_failure;
#endif
#if !defined(MOTCHI_MUTATE_expiry)
    if (clock_() >= expiresAtMs_) return expire(LifecycleState::offered);
#endif
#if !defined(MOTCHI_MUTATE_read_gate)
    // The offer must still be live before the backend can touch any payload bytes.
    if (readPayload() != LifecycleResult::accepted) return LifecycleResult::backend_failure;
#endif
    state_ = LifecycleState::consumed;
    return LifecycleResult::accepted;
}

} // namespace motchi::provisioner::qa
