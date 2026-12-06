#pragma once

#include <cstdint>
#include <functional>

namespace motchi::provisioner::qa {

enum class LifecycleState { idle, running, offering, offered, consuming, cancelling, quarantined, cancelled, consumed, failed };
enum class LifecycleResult { accepted, wrong_state, wrong_generation, expired, backend_failure };

class PipeV2Backend {
public:
    virtual ~PipeV2Backend() = default;
    virtual bool cleanup() = 0;
    virtual bool readPayload() = 0;
};

class PipeV2Lifecycle final {
public:
    using Clock = std::function<std::int64_t()>;

    PipeV2Lifecycle(Clock clock, PipeV2Backend& backend);
    LifecycleResult begin(std::uint32_t generation);
    LifecycleResult offer(std::uint32_t generation, std::int64_t expiresAtMs);
    LifecycleResult cancel(std::uint32_t generation);
    LifecycleResult consume(std::uint32_t generation);
    LifecycleState state() const noexcept { return state_; }

private:
    Clock clock_;
    PipeV2Backend& backend_;
    LifecycleState state_{LifecycleState::idle};
    std::uint32_t generation_{};
    std::int64_t expiresAtMs_{};
    LifecycleResult expire(LifecycleState retryState);
    LifecycleResult readPayload();
};

} // namespace motchi::provisioner::qa
