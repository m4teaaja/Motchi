#include "pipe_v2_lifecycle.hpp"

#include <cstdlib>
#include <functional>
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
    bool readResult{true};
    std::function<void()> readHook;
    int cleanupCalls{};
    int readCalls{};
    bool cleanupObservedBeforeCancelled{};
    bool cleanup() override {
        ++cleanupCalls;
        cleanupObservedBeforeCancelled = lifecycle->state() == LifecycleState::cancelling;
        return cleanupResult;
    }
    bool readPayload() override { ++readCalls; if (readHook) readHook(); return readResult; }
};
}

int main(int argc, char** argv) {
    const bool runAll = argc == 1;
    const bool counterfactualCleanup = argc == 2 && std::string_view(argv[1]) == "--counterfactual-cleanup";
    const bool counterfactualExpiry = argc == 2 && std::string_view(argv[1]) == "--counterfactual-expiry";
    const bool counterfactualReadGate = argc == 2 && std::string_view(argv[1]) == "--counterfactual-read-gate";
    const bool counterfactualOffer = argc == 2 && std::string_view(argv[1]) == "--counterfactual-offer";
    const bool counterfactualConsume = argc == 2 && std::string_view(argv[1]) == "--counterfactual-consume";
    const bool runCancel = runAll || counterfactualCleanup;
    const bool runExpiredOffer = runAll || counterfactualOffer ||
        (argc == 2 && std::string_view(argv[1]) == "--expired-offer");
    const bool runExpiredConsume = runAll || counterfactualConsume || counterfactualExpiry || counterfactualReadGate ||
        (argc == 2 && std::string_view(argv[1]) == "--expired-consume");
    if (!runCancel && !runExpiredOffer && !runExpiredConsume) return 2;
    const char* expectedCounterfactual = counterfactualCleanup
        ? "cleanup did not precede CANCELLED state"
        : counterfactualExpiry ? "consume accepted at expiry equality"
        : counterfactualReadGate ? "payload read occurred after expiry rejection"
        : counterfactualOffer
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
        require(cleanupFailure.state() == LifecycleState::quarantined,
                "expiry cleanup failure was not quarantined");
        require(cleanupFailureBackend.cleanupCalls == 1,
                "expiry cleanup failure did not make exactly one cleanup attempt");
        cleanupFailureBackend.cleanupResult = true;
        require(cleanupFailure.cancel(15) == LifecycleResult::accepted &&
                cleanupFailure.state() == LifecycleState::cancelled &&
                cleanupFailureBackend.cleanupCalls == 2,
                "expiry quarantine could not be retired on cleanup retry");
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

    if (runCancel) {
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
    require(failed.state() == LifecycleState::quarantined, "cleanup failure was not quarantined");
    failedBackend.cleanupResult = true;
    require(failed.cancel(11) == LifecycleResult::accepted, "quarantined cleanup could not be retried");
    require(failed.state() == LifecycleState::cancelled && failedBackend.cleanupCalls == 2,
            "successful quarantine retry did not retire the backend");
    }

    if (runAll) {
    FakeBackend successBackend;
    PipeV2Lifecycle success([&] { return now; }, successBackend);
    successBackend.lifecycle = &success;
    require(success.begin(13) == LifecycleResult::accepted, "consume test begin failed");
    require(success.offer(13, 300) == LifecycleResult::accepted, "consume test offer failed");
    require(success.consume(13) == LifecycleResult::accepted, "valid offer consume failed");
    require(successBackend.readCalls == 1 && success.state() == LifecycleState::consumed,
            "valid offer did not read once and consume");

    FakeBackend reentrantBackend;
    PipeV2Lifecycle reentrant([&] { return now; }, reentrantBackend);
    reentrantBackend.lifecycle = &reentrant;
    require(reentrant.begin(17) == LifecycleResult::accepted, "reentrant test begin failed");
    require(reentrant.offer(17, 300) == LifecycleResult::accepted, "reentrant test offer failed");
    LifecycleResult nestedCancel = LifecycleResult::accepted;
    LifecycleResult nestedConsume = LifecycleResult::accepted;
    reentrantBackend.readHook = [&] {
        nestedCancel = reentrant.cancel(17);
        nestedConsume = reentrant.consume(17);
    };
    require(reentrant.consume(17) == LifecycleResult::accepted, "reserved consume did not complete");
    require(nestedCancel == LifecycleResult::wrong_state,
            "reentrant cancellation was accepted during payload read");
    require(nestedConsume == LifecycleResult::wrong_state,
            "reentrant consume was accepted during payload read");
    require(reentrant.state() == LifecycleState::consumed && reentrantBackend.readCalls == 1 &&
            reentrantBackend.cleanupCalls == 0,
            "reentrant cancellation overwrote or duplicated consume");

    FakeBackend readFailureBackend;
    readFailureBackend.readResult = false;
    PipeV2Lifecycle readFailure([&] { return now; }, readFailureBackend);
    readFailureBackend.lifecycle = &readFailure;
    require(readFailure.begin(19) == LifecycleResult::accepted, "read-failure test begin failed");
    require(readFailure.offer(19, 300) == LifecycleResult::accepted, "read-failure test offer failed");
    require(readFailure.consume(19) == LifecycleResult::backend_failure,
            "payload read failure was not reported");
    require(readFailureBackend.cleanupCalls == 1 && readFailure.state() == LifecycleState::failed,
            "payload read failure did not clean up before terminal failure");

    FakeBackend quarantineBackend;
    quarantineBackend.readResult = false;
    quarantineBackend.cleanupResult = false;
    PipeV2Lifecycle quarantine([&] { return now; }, quarantineBackend);
    quarantineBackend.lifecycle = &quarantine;
    require(quarantine.begin(21) == LifecycleResult::accepted, "quarantine test begin failed");
    require(quarantine.offer(21, 300) == LifecycleResult::accepted, "quarantine test offer failed");
    require(quarantine.consume(21) == LifecycleResult::backend_failure,
            "failed read and cleanup were not reported");
    require(quarantine.state() == LifecycleState::quarantined && quarantineBackend.cleanupCalls == 1,
            "failed cleanup did not remain quarantined");
    quarantineBackend.cleanupResult = true;
    require(quarantine.cancel(21) == LifecycleResult::accepted &&
            quarantine.state() == LifecycleState::cancelled && quarantineBackend.cleanupCalls == 2,
            "quarantined backend could not be safely retired on retry");
    }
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
