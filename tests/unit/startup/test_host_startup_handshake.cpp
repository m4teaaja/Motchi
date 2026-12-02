// Copyright (c) 2026 The Motchi authors. MIT License.
#include <cstddef>
#include <cstring>

#include "motchi/host/startup_handshake.h"
#include "motchi/startup/launch/handshake.h"
#include "../model/motchi_test.h"

using motchi::host::StartupLaunchContext;
using motchi::host::StartupReadyNotice;
using LaunchContext = motchi::startup::launch::StartupLaunchContext;
using LaunchReadyNotice = motchi::startup::launch::StartupReadyNotice;

static_assert(sizeof(StartupLaunchContext) == sizeof(LaunchContext));
static_assert(offsetof(StartupLaunchContext, hostDeadlineMs) == offsetof(LaunchContext, hostDeadlineMs));
static_assert(offsetof(StartupLaunchContext, nonce) == offsetof(LaunchContext, nonce));
static_assert(sizeof(StartupReadyNotice) == sizeof(LaunchReadyNotice));
static_assert(offsetof(StartupReadyNotice, processId) == offsetof(LaunchReadyNotice, processId));
static_assert(offsetof(StartupReadyNotice, status) == offsetof(LaunchReadyNotice, status));

TEST_CASE("standalone host readiness record matches startup launch wire") {
    StartupLaunchContext host{};
    LaunchContext launch{};
    host.hostEpochStartMs = launch.hostEpochStartMs = 0x0102030405060708ull;
    host.hostDeadlineMs = launch.hostDeadlineMs = 0x1112131415161718ull;
    host.pairId = launch.pairId = 0x2122232425262728ull;
    host.generation = launch.generation = 0x31323334u;
    host.profile = launch.profile = 1;
    host.nonce = launch.nonce = {1, 3, 5, 7, 9, 11, 13, 15, 2, 4, 6, 8, 10, 12, 14, 16};
    CHECK(std::memcmp(&host, &launch, sizeof(host)) == 0);

    StartupReadyNotice hostNotice{};
    LaunchReadyNotice launchNotice{};
    hostNotice.hostEpochStartMs = launchNotice.hostEpochStartMs = host.hostEpochStartMs;
    hostNotice.hostDeadlineMs = launchNotice.hostDeadlineMs = host.hostDeadlineMs;
    hostNotice.pairId = launchNotice.pairId = host.pairId;
    hostNotice.generation = launchNotice.generation = host.generation;
    hostNotice.profile = launchNotice.profile = host.profile;
    hostNotice.nonce = launchNotice.nonce = host.nonce;
    hostNotice.processId = launchNotice.processId = 0x41424344u;
    hostNotice.runtimeGeneration = launchNotice.runtimeGeneration = 0x51525354u;
    hostNotice.status = launchNotice.status = 0;
    CHECK(std::memcmp(&hostNotice, &launchNotice, sizeof(hostNotice)) == 0);
}
