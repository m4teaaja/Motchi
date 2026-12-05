// Copyright (c) 2026 The Motchi authors. MIT License.
#include "motchi/startup/launch/process_retirement.h"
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

MOTCHI_TEST_MAIN();
