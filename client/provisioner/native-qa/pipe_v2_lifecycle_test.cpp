#include "pipe_v2_lifecycle.hpp"

#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <string_view>

using namespace motchi::provisioner::qa;

namespace {
void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

struct FakeBackend final : PipeV2Backend {
    PipeV2Lifecycle* lifecycle{};
    bool cleanupResult{true};
    int cleanupCalls{};
    int readCalls{};
    bool cleanupObservedBeforeCancelled{};
    bool cleanup() override {
        ++cleanupCalls;
        cleanupObservedBeforeCancelled = lifecycle->state() == LifecycleState::cancelling;
        return cleanupResult;
    }
    bool readPayload() override { ++readCalls; return true; }
};
}

int main(int argc, char** argv) {
    const bool runAll = argc == 1;
    const bool counterfactualOffer = argc == 2 && std::string_view(argv[1]) == "--counterfactual-offer";
    const bool counterfactualConsume = argc == 2 && std::string_view(argv[1]) == "--counterfactual-consume";
    const bool runExpiredOffer = runAll || counterfactualOffer ||
        (argc == 2 && std::string_view(argv[1]) == "--expired-offer");
    const bool runExpiredConsume = runAll || counterfactualConsume ||
        (argc == 2 && std::string_view(argv[1]) == "--expired-consume");
    if (!runExpiredOffer && !runExpiredConsume) return 2;
    const char* expectedCounterfactual = counterfactualOffer
        ? "REGRESSION: expired offer allowed a second offer in the same generation"
        : counterfactualConsume ? "REGRESSION: clock rollback revived an expired offer" : nullptr;
    try {
    std::int64_t now = 100;

    if (runExpiredOffer) {
        FakeBackend expiredOfferBackend;
        PipeV2Lifecycle expiredOffer([&] { return now; }, expiredOfferBackend);
        expiredOfferBackend.lifecycle = &expiredOffer;
        require(expiredOffer.begin(5) == LifecycleResult::accepted, "expired-offer test begin failed");
        require(expiredOffer.offer(5, now) == LifecycleResult::expired, "offer expiry equality was accepted");
        require(expiredOffer.offer(5, now + 100) == LifecycleResult::wrong_state,
                "REGRESSION: expired offer allowed a second offer in the same generation");
        require(expiredOffer.state() == LifecycleState::failed,
                "REGRESSION: expired offer did not make its generation terminal");
        require(expiredOfferBackend.cleanupCalls == 1,
                "expired offer did not clean up its backend exactly once");

        FakeBackend cleanupFailureBackend;
        cleanupFailureBackend.cleanupResult = false;
        PipeV2Lifecycle cleanupFailure([&] { return now; }, cleanupFailureBackend);
        cleanupFailureBackend.lifecycle = &cleanupFailure;
        require(cleanupFailure.begin(15) == LifecycleResult::accepted, "expiry cleanup failure begin failed");
        require(cleanupFailure.offer(15, now) == LifecycleResult::backend_failure,
                "expiry cleanup failure was not reported");
        require(cleanupFailure.state() == LifecycleState::failed,
                "expiry cleanup failure did not leave the generation terminal");
        require(cleanupFailureBackend.cleanupCalls == 1,
                "expiry cleanup failure did not make exactly one cleanup attempt");
    }

    if (runExpiredConsume) {
        FakeBackend expiredConsumeBackend;
        PipeV2Lifecycle expiredConsume([&] { return now; }, expiredConsumeBackend);
        expiredConsumeBackend.lifecycle = &expiredConsume;
        require(expiredConsume.begin(6) == LifecycleResult::accepted, "expired-consume test begin failed");
        require(expiredConsume.offer(6, now + 100) == LifecycleResult::accepted,
                "expired-consume test offer failed");
        now += 100;
        require(expiredConsume.consume(6) == LifecycleResult::expired,
                "consume accepted at expiry equality");
        require(expiredConsumeBackend.readCalls == 0, "payload read occurred after expiry rejection");
        now -= 1;
        require(expiredConsume.consume(6) == LifecycleResult::wrong_state,
                "REGRESSION: clock rollback revived an expired offer");
        require(expiredConsume.state() == LifecycleState::failed,
                "REGRESSION: expired consume did not make its generation terminal");
        require(expiredConsumeBackend.readCalls == 0,
                "REGRESSION: clock rollback enabled payload read after expiry");
        require(expiredConsumeBackend.cleanupCalls == 1,
                "expired consume did not clean up its backend exactly once");
    }

    now = 100;
    FakeBackend backend;
    PipeV2Lifecycle lifecycle([&] { return now; }, backend);
    backend.lifecycle = &lifecycle;

    require(lifecycle.begin(7) == LifecycleResult::accepted, "begin rejected valid generation");
    require(lifecycle.offer(8, 200) == LifecycleResult::wrong_generation, "offer accepted wrong generation");
    require(lifecycle.offer(7, now) == LifecycleResult::expired, "offer accepted at expiry boundary");
    require(lifecycle.state() == LifecycleState::failed, "expiry equality did not make generation terminal");
    require(backend.cleanupCalls == 1, "expiry equality did not clean up backend");
    require(backend.readCalls == 0, "payload read occurred after expiry rejection");

    now = 100;
    FakeBackend cancelBackend;
    PipeV2Lifecycle cancelling([&] { return now; }, cancelBackend);
    cancelBackend.lifecycle = &cancelling;
    require(cancelling.begin(9) == LifecycleResult::accepted, "cancel test begin failed");
    require(cancelling.offer(9, 300) == LifecycleResult::accepted, "cancel test offer failed");
    require(cancelling.cancel(9) == LifecycleResult::accepted, "cleanup failed");
    require(cancelBackend.cleanupCalls == 1, "cleanup was not exactly once");
    require(cancelBackend.cleanupObservedBeforeCancelled, "cleanup did not precede CANCELLED state");
    require(cancelling.state() == LifecycleState::cancelled, "cancel did not reach CANCELLED");

    FakeBackend failedBackend;
    failedBackend.cleanupResult = false;
    PipeV2Lifecycle failed([&] { return now; }, failedBackend);
    failedBackend.lifecycle = &failed;
    require(failed.begin(11) == LifecycleResult::accepted, "failure test begin failed");
    require(failed.cancel(11) == LifecycleResult::backend_failure, "cleanup failure was ignored");
    require(failed.state() == LifecycleState::failed, "cleanup failure reached CANCELLED");

    FakeBackend successBackend;
    PipeV2Lifecycle success([&] { return now; }, successBackend);
    successBackend.lifecycle = &success;
    require(success.begin(13) == LifecycleResult::accepted, "consume test begin failed");
    require(success.offer(13, 300) == LifecycleResult::accepted, "consume test offer failed");
    require(success.consume(13) == LifecycleResult::accepted, "valid offer consume failed");
    require(successBackend.readCalls == 1 && success.state() == LifecycleState::consumed,
            "valid offer did not read once and consume");
    if (expectedCounterfactual) {
        std::cerr << "COUNTERFACTUAL_MISSING: targeted regression did not fail as expected\n";
        return 1;
    }
    return 0;
    } catch (const std::exception& error) {
        if (expectedCounterfactual && error.what() == std::string_view(expectedCounterfactual)) {
            std::cout << "COUNTERFACTUAL_CONFIRMED: " << error.what() << '\n';
            return 0;
        }
        std::cerr << error.what() << '\n';
        return 1;
    }
}
