// Copyright (c) 2026 The Motchi authors. MIT License.
#include <string>

#include "motchi/startup/launch/process_retirement.h"
#include "motchi/startup/launch/adapter_custody.h"
#include "../model/motchi_test.h"

using namespace motchi::startup::launch;

TEST_CASE("startup process retirement keeps custody until a later successful wait") {
    bool processHandleOwned = true;
    bool jobHandleOwned = true;
    bool helperRetirementRecorded = false;
    bool hostRetirementRecorded = false;
    bool waitSucceeds = false;

    const auto releaseAfterExit = [&] {
        processHandleOwned = false;
        jobHandleOwned = false;
        helperRetirementRecorded = true;
        hostRetirementRecorded = true;
    };

    CHECK(!detail::waitThenRelease([&] { return waitSucceeds; }, releaseAfterExit));
    CHECK(processHandleOwned);
    CHECK(jobHandleOwned);
    CHECK(!helperRetirementRecorded);
    CHECK(!hostRetirementRecorded);

    waitSucceeds = true;
    CHECK(detail::waitThenRelease([&] { return waitSucceeds; }, releaseAfterExit));
    CHECK(!processHandleOwned);
    CHECK(!jobHandleOwned);
    CHECK(helperRetirementRecorded);
    CHECK(hostRetirementRecorded);
}

TEST_CASE("outcome rejection teardown is deferred from the pipe read poll and consumed once") {
    detail::DeferredOutcomeRetirement deferred;
    unsigned finishCalls = 0;
    bool insideReadPoll = true;

    deferred.request(7);
    CHECK(finishCalls == 0);
    insideReadPoll = false;
    if (deferred.take(7)) {
        CHECK(!insideReadPoll);
        ++finishCalls;
    }
    CHECK(!deferred.take(7));
    CHECK(finishCalls == 1);
}

TEST_CASE("outcome rejection ends the helper read poll promptly") {
    detail::DeferredOutcomeRetirement deferred;
    deferred.request(11);
    unsigned readPolls = 0;
    bool readContinues = true;
    while (readContinues && readPolls != 8) {
        ++readPolls;
        readContinues = !deferred.requested(11);
    }
    CHECK(readPolls == 1);
    CHECK(!readContinues);
    CHECK(deferred.take(11));
}

TEST_CASE("adapter termination publishes runtime completion after releasing its process handle") {
    bool runtimeHandleOwned = true;
    bool runtimeFinished = false;
    runtimeHandleOwned = false;
    detail::publishRuntimeFinishedIfTerminated(true, runtimeHandleOwned, [&] { runtimeFinished = true; });
    CHECK(!runtimeHandleOwned);
    CHECK(runtimeFinished);
}

TEST_CASE("retirement proofs survive until the matching cancellation request") {
    detail::PendingRetirementProofs proofs;
    proofs.begin(9, true, true, true);
    unsigned helperProofs = 0;
    unsigned hostProofs = 0;

    CHECK(!proofs.publishWhenRequested(0,
        [&](uint32_t) { ++helperProofs; }, [&](uint32_t) { ++hostProofs; }));
    CHECK(proofs.pending());
    CHECK(proofs.generation() == 9);
    CHECK(proofs.replacementAllowed());

    CHECK(proofs.publishWhenRequested(9,
        [&](uint32_t) { ++helperProofs; }, [&](uint32_t) { ++hostProofs; }));
    CHECK(helperProofs == 1);
    CHECK(hostProofs == 1);
    CHECK(!proofs.pending());
}

TEST_CASE("forced helper exit does not prove outstanding cleanup") {
    detail::HelperCleanupProof cleanup;
    cleanup.begin(17);
    cleanup.processExit(17, true, 1223);
    CHECK(cleanup.processExited());
    CHECK(!cleanup.cleanupProven());
    CHECK(!cleanup.helperRetired());
    detail::PendingRetirementProofs retry;
    retry.begin(17, cleanup.processExited(), true, cleanup.cleanupProven());
    CHECK(!retry.replacementAllowed());

    cleanup.cancelled(17, false, true);
    CHECK(!cleanup.cleanupProven());
    cleanup.cancelled(17, true, false);
    CHECK(!cleanup.cleanupProven());
    cleanup.cancelled(17, true, true);
    CHECK(cleanup.cleanupProven());
    CHECK(cleanup.helperRetired());
    retry.update(17, cleanup.processExited(), true, cleanup.cleanupProven());
    CHECK(retry.replacementAllowed());
}

TEST_CASE("settled ERROR needs SHUTDOWN and an observed clean helper exit") {
    detail::HelperCleanupProof cleanup;
    cleanup.begin(18);
    cleanup.settledError(18);
    CHECK(!cleanup.cleanupProven());
    cleanup.processExit(18, true, 0);
    CHECK(!cleanup.cleanupProven());

    detail::HelperCleanupProof failedShutdown;
    failedShutdown.begin(19);
    failedShutdown.settledError(19);
    failedShutdown.shutdownSent(19);
    failedShutdown.processExit(19, true, 1);
    CHECK(failedShutdown.processExited());
    CHECK(!failedShutdown.cleanupProven());

    detail::HelperCleanupProof cleanShutdown;
    cleanShutdown.begin(20);
    cleanShutdown.settledError(20);
    cleanShutdown.shutdownSent(20);
    cleanShutdown.processExit(20, true, 0);
    CHECK(cleanShutdown.processExited());
    CHECK(cleanShutdown.cleanupProven());
    CHECK(cleanShutdown.helperRetired());
    detail::PendingRetirementProofs retry;
    retry.begin(20, cleanShutdown.processExited(), true, cleanShutdown.cleanupProven());
    CHECK(retry.replacementAllowed());
}

TEST_CASE("clean helper exit after the started handoff remains positive retirement proof") {
    detail::HelperCleanupProof cleanup;
    cleanup.begin(21);
    cleanup.successfulHandoffExit(21, true, 0);
    cleanup.processExit(21, true, 0);
    CHECK(cleanup.processExited());
    CHECK(cleanup.cleanupProven());
    CHECK(cleanup.helperRetired());
}

TEST_CASE("runtime pins gate CANCEL without blocking the write callback") {
    detail::CancelWriteGate gate;
    gate.begin(2'000);
    CHECK(!gate.mayWrite(false, 1'000));
    CHECK(!gate.timedOut());
    CHECK(gate.mayWrite(true, 1'001));
    CHECK(!gate.timedOut());

    gate.begin(2'000);
    CHECK(gate.mayWrite(false, 2'000));
    CHECK(gate.timedOut());
}

TEST_CASE("CANCEL releases the host staging pin before helper cleanup starts") {
    bool pinned = true;
    bool helperCleanupStarted = false;
    const bool sent = detail::releasePinBeforeCancel(
        [&] { pinned = false; },
        [&] { helperCleanupStarted = true; return !pinned; });
    CHECK(sent);
    CHECK(!pinned);
    CHECK(helperCleanupStarted);
}

TEST_CASE("CANCEL write releases runtime custody before writing the frame") {
    bool runtimePinHeld = true;
    bool writeStarted = false;
    const bool sent = detail::beforeCancelWrite(
        [&] { runtimePinHeld = false; return true; },
        [&] { writeStarted = true; return !runtimePinHeld; });
    CHECK(sent);
    CHECK(writeStarted);
    CHECK(!runtimePinHeld);
}

TEST_CASE("stop requested during helper startup stays latched through HELLO") {
    detail::StopRequestLatch stop;
    CHECK(!stop.requested());
    stop.request();
    stop.startAttempt();
    CHECK(stop.requested());
    CHECK(!stop.helloAllowed());
}

TEST_CASE("transient settings cleanup failure retains paths for the next poll") {
    bool cleanupSucceeded = false;
    unsigned attempts = 0;
    std::wstring settingsRoot = L"fixed-settings-root";
    std::wstring pairDirectory = L"owned-pair-directory";
    const auto cleanup = [&] {
        ++attempts;
        return attempts > 1;
    };
    const auto clearPaths = [&] { settingsRoot.clear(); pairDirectory.clear(); };

    CHECK(!detail::retryCleanup(cleanupSucceeded, cleanup, clearPaths));
    CHECK(settingsRoot == L"fixed-settings-root");
    CHECK(pairDirectory == L"owned-pair-directory");
    CHECK(attempts == 1);
    CHECK(detail::retryCleanup(cleanupSucceeded, cleanup, clearPaths));
    CHECK(settingsRoot.empty());
    CHECK(pairDirectory.empty());
    CHECK(attempts == 2);
}

MOTCHI_TEST_MAIN();
