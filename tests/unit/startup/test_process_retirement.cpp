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
    proofs.begin(9, true, true);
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
