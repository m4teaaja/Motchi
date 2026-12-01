#include <array>
#include <algorithm>
#include <thread>
#include <vector>
#include <condition_variable>
#include <mutex>
#include <chrono>
#include <future>
#include <type_traits>

#include "motchi/startup/controller.h"
#include "../model/motchi_test.h"

using namespace motchi::startup;

static_assert(std::is_trivially_copyable_v<Error>);
static_assert(std::is_trivially_copyable_v<ProviderEvent>);

namespace {
uint64_t now = 0;
std::mutex clockMutex;
std::condition_variable clockCv;
bool pauseClockSample = false;
bool clockSampled = false;
bool releaseClockSample = false;
int pauseClockCallNumber = 0;
int clockCallsSinceReset = 0;
uint64_t fakeClock() noexcept {
    std::unique_lock lock(clockMutex);
    const auto sample = now;
    if (pauseClockSample && (pauseClockCallNumber == 0 || ++clockCallsSinceReset >= pauseClockCallNumber)) {
        pauseClockSample = false;
        clockSampled = true;
        clockCv.notify_all();
        (void)clockCv.wait_for(lock, std::chrono::seconds(2), [] { return releaseClockSample; });
    }
    return sample;
}

struct FakeProvider final : Provider, VerifiedLaunchAdapter {
    size_t launches = 0;
    size_t consumes = 0;
    uint64_t launchDeadline = 0;
    StartupEventQueue* replenish = nullptr;
    bool queuedAck = false;
    bool enqueueVerifiedLaunch(uint32_t generation, const VerifiedHandoff& handoff,
                               uint64_t expiration) noexcept override {
        ++launches;
        launchDeadline = expiration;
        if (replenish) queuedAck = replenish->postRuntimeResult(generation, handoff.nonce, true);
        return true;
    }
    bool enqueueConsumeReady(uint32_t, const VerifiedHandoff&, uint64_t expiration) noexcept override {
        ++consumes;
        launchDeadline = expiration;
        return accept;
    }
    unsigned launchOutcomes = 0;
    unsigned retiredOutcomeTransports = 0;
    uint8_t lastOutcome = 0;
    bool acceptOutcome = true;
    std::mutex outcomeMutex;
    std::condition_variable outcomeCv;
    bool blockOutcomeDelivery = false;
    bool outcomeDeliveryEntered = false;
    bool releaseOutcomeDelivery = false;
    bool enqueueLaunchOutcome(uint32_t, uint8_t outcome) noexcept override {
        ++launchOutcomes;
        lastOutcome = outcome;
        std::unique_lock lock(outcomeMutex);
        if (blockOutcomeDelivery) {
            outcomeDeliveryEntered = true;
            outcomeCv.notify_all();
            (void)outcomeCv.wait_for(lock, std::chrono::seconds(2), [this] { return releaseOutcomeDelivery; });
        }
        return acceptOutcome;
    }
    void retireTransportAfterOutcomeRejection(uint32_t) noexcept override { ++retiredOutcomeTransports; }
    std::array<uint32_t, 8> authGenerations{};
    std::array<uint32_t, 8> selectionGenerations{};
    std::array<uint8_t, 8> selections{};
    size_t authCalls = 0;
    size_t selectionCalls = 0;
    bool accept = true;
    std::mutex submissionMutex;
    std::condition_variable submissionCv;
    bool blockAuthentication = false;
    bool authenticationEntered = false;
    bool releaseAuthentication = false;
    AuthenticationRequestMode authMode = AuthenticationRequestMode::Interactive;
    bool remember = false;

    bool beginAuthentication(uint32_t generation) noexcept override {
        if (authCalls < authGenerations.size()) authGenerations[authCalls++] = generation;
        std::unique_lock lock(submissionMutex);
        if (blockAuthentication) {
            authenticationEntered = true;
            submissionCv.notify_all();
            (void)submissionCv.wait_for(lock, std::chrono::seconds(2), [this] { return releaseAuthentication; });
        }
        return accept;
    }
    bool authenticateDevice(uint32_t generation, AuthenticationRequestMode mode, bool rememberMe) noexcept override {
        authMode = mode;
        remember = rememberMe;
        return beginAuthentication(generation);
    }
    bool selectBuild(uint32_t generation, uint8_t channel) noexcept override {
        if (selectionCalls < selectionGenerations.size()) {
            selectionGenerations[selectionCalls] = generation;
            selections[selectionCalls++] = channel;
        }
        return accept;
    }
};

VerifiedHandoff validHandoff(uint8_t channel, uint8_t nonce = 1) {
    VerifiedHandoff handoff;
    handoff.profile = 1;
    handoff.channel = channel;
    handoff.size = 100;
    handoff.digest[0] = 1;
    handoff.nonce[0] = nonce;
    handoff.receivedMs = now;
    handoff.validForMs = 60'000;
    return handoff;
}

VerifiedHandoff validV2Handoff(uint8_t channel, uint64_t published, uint8_t nonce = 1) {
    auto handoff = validHandoff(channel, nonce);
    handoff.size = 200;
    handoff.digest.fill(0x23);
    handoff.nonce.fill(0x45);
    handoff.nonce[0] = nonce;
    handoff.receivedMs = published;
    handoff.validForMs = 5'000;
    handoff.signedExpiryUnixMs = 1'796'070'000'000ULL;
    handoff.publishedMs = published;
    handoff.pipePairId = published + nonce + 29;
    handoff.signedDeadlineMs = published + 5'000;
    return handoff;
}

EventResult authenticate(StartupController& controller, std::span<const uint8_t> channels,
                         bool deviceSession = false) {
    ProviderEvent event;
    event.kind = EventKind::Authenticated;
    event.generation = controller.generation();
    event.channelCount = static_cast<uint8_t>(channels.size());
    std::copy(channels.begin(), channels.end(), event.channels.begin());
    event.deviceSession = deviceSession;
    return controller.authenticated(event.generation, channels, event.deviceSession);
}

// Implements only the V1 entry points; authenticateDevice keeps its failing default.
struct V1OnlyProvider final : Provider {
    bool beginAuthentication(uint32_t) noexcept override { return true; }
    bool selectBuild(uint32_t, uint8_t) noexcept override { return true; }
};

// A V2 probe whose authenticateDevice fails while beginAuthentication would succeed.
struct DowngradeProbe final : Provider, VerifiedLaunchAdapter {
    bool beginCalled = false;
    bool enqueueVerifiedLaunch(uint32_t, const VerifiedHandoff&, uint64_t) noexcept override { return true; }
    void retireTransportAfterOutcomeRejection(uint32_t) noexcept override {}
    bool beginAuthentication(uint32_t) noexcept override { beginCalled = true; return true; }
    bool authenticateDevice(uint32_t, AuthenticationRequestMode, bool) noexcept override { return false; }
    bool selectBuild(uint32_t, uint8_t) noexcept override { return true; }
};
}  // namespace

TEST_CASE("startup V2: typed device modes keep Remember Me scoped to interactive auth") {
    V1OnlyProvider v1Provider;
    StartupController v1(v1Provider, fakeClock);
    CHECK(v1.begin());
    constexpr std::array<uint8_t, 1> stable{MOTCHI_STARTUP_CHANNEL_STABLE};
    CHECK(v1.deviceAuthenticated(v1.generation(), stable,
        AuthenticationResultMode::BrowserFlowCompleted) == EventResult::Invalid);
    CHECK(!v1.hasAuthenticationRequest());

    FakeProvider provider;
    StartupController invalid(provider, fakeClock, &provider);
    CHECK(!invalid.setAuthenticationRequest(AuthenticationRequestMode::Remembered, true));
    CHECK(invalid.setAuthenticationRequest(AuthenticationRequestMode::Remembered, false));
    CHECK(invalid.begin());
    CHECK(invalid.deviceAuthenticated(invalid.generation(), stable,
        AuthenticationResultMode::BrowserFlowCompleted) == EventResult::Invalid);

    FakeProvider interactiveProvider;
    StartupController interactive(interactiveProvider, fakeClock, &interactiveProvider);
    CHECK(interactive.setAuthenticationRequest(AuthenticationRequestMode::Interactive, true));
    CHECK(interactive.begin());
    CHECK(interactive.rememberRequested());
    CHECK(interactive.authenticated(interactive.generation(), stable, false) == EventResult::Invalid);
    CHECK(interactive.deviceAuthenticated(interactive.generation(), stable,
        AuthenticationResultMode::BrowserFlowCompleted) == EventResult::Applied);
    CHECK(interactive.authenticationResultMode() == AuthenticationResultMode::BrowserFlowCompleted);
    CHECK(!interactive.usedDeviceSession());
}

TEST_CASE("startup V2: provider failure revokes provisional Ready before cleanup") {
    FakeProvider provider;
    StartupController controller(provider, fakeClock, &provider);
    now = 100;
    CHECK(controller.setAuthenticationRequest(AuthenticationRequestMode::Interactive, false));
    CHECK(controller.begin());
    constexpr std::array<uint8_t, 1> stable{MOTCHI_STARTUP_CHANNEL_STABLE};
    CHECK(controller.deviceAuthenticated(controller.generation(), stable,
        AuthenticationResultMode::BrowserFlowCompleted) == EventResult::Applied);
    CHECK(controller.selectBuild(stable[0]));
    const uint32_t generation = controller.generation();
    CHECK(controller.progress(generation, {Stage::VerifyMetadata, 0, 0}) == EventResult::Applied);
    CHECK(controller.progress(generation, {Stage::Download, 1, 1}) == EventResult::Applied);
    CHECK(controller.progress(generation, {Stage::VerifyArtifact, 1, 1}) == EventResult::Applied);
    const auto handoff = validV2Handoff(stable[0], now, 83);
    CHECK(controller.artifactOffered(generation, handoff) == EventResult::Applied);
    CHECK(controller.readyConsumed(generation, handoff.nonce,
        {generation, handoff.nonce, handoff.pipePairId, 17}) == EventResult::Applied);
    CHECK(controller.runtimeResult(generation, handoff.nonce, true) == EventResult::Applied);
    CHECK(controller.outcome() == HostOutcome::Pending);  // Ready remains provisional.
    CHECK(controller.failed(generation,
        {MOTCHI_STARTUP_V2_ERR_SESSION_EXPIRED, true, Stage::None}) == EventResult::Applied);
    CHECK(controller.hostOutcome() == HostOutcome::Pending);
    CHECK(controller.outcome() == HostOutcome::Pending);
    CHECK(controller.outcome() == HostOutcome::Pending);
    CHECK(controller.currentError().code == MOTCHI_STARTUP_V2_ERR_SESSION_EXPIRED);
    CHECK(controller.cancellation()->requestedGeneration() == generation);
    CHECK(provider.launchOutcomes == 0);
}

TEST_CASE("startup V2: late wire cancellation cannot restart settled cleanup") {
    FakeProvider provider;
    StartupController controller(provider, fakeClock, &provider);
    now = 200;
    CHECK(controller.setAuthenticationRequest(AuthenticationRequestMode::Interactive, false));
    CHECK(controller.begin());
    const uint32_t generation = controller.generation();
    CHECK(controller.failed(generation,
        {MOTCHI_STARTUP_V2_ERR_NETWORK_TIMEOUT, true, Stage::None}) == EventResult::Applied);
    CHECK(controller.awaitingCleanup());
    now += kCleanupDeadlineMs;
    (void)controller.poll();
    CHECK(!controller.awaitingCleanup());
    CHECK(controller.currentError().code == MOTCHI_STARTUP_V2_ERR_NETWORK_TIMEOUT);
    CHECK(controller.cleanupError().code == MOTCHI_STARTUP_V2_ERR_STAGING_FAILED);
    CHECK(controller.cancelled(generation, now + 1) == EventResult::Late);
    CHECK(!controller.awaitingCleanup());
    CHECK(!controller.retry());
    controller.cancellation()->recordHelperRetirement(generation, now + 2);
    controller.cancellation()->recordHostRetirement(generation, now + 2);
    CHECK(controller.retry());
}

TEST_CASE("startup V2: stalled outcome delivery follows published host fallback and retirement fence") {
    FakeProvider provider;
    StartupController controller(provider, fakeClock, &provider);
    now = 300;
    CHECK(controller.setAuthenticationRequest(AuthenticationRequestMode::Interactive, false));
    CHECK(controller.begin());
    constexpr std::array<uint8_t, 1> stable{MOTCHI_STARTUP_CHANNEL_STABLE};
    CHECK(controller.deviceAuthenticated(controller.generation(), stable,
        AuthenticationResultMode::BrowserFlowCompleted) == EventResult::Applied);
    CHECK(controller.selectBuild(stable[0]));
    const uint32_t generation = controller.generation();
    CHECK(controller.progress(generation, {Stage::VerifyMetadata, 0, 0}) == EventResult::Applied);
    CHECK(controller.progress(generation, {Stage::Download, 1, 1}) == EventResult::Applied);
    CHECK(controller.progress(generation, {Stage::VerifyArtifact, 1, 1}) == EventResult::Applied);
    const auto handoff = validV2Handoff(stable[0], now, 84);
    CHECK(controller.artifactOffered(generation, handoff) == EventResult::Applied);
    CHECK(controller.readyConsumed(generation, handoff.nonce,
        {generation, handoff.nonce, handoff.pipePairId, 17}) == EventResult::Applied);
    {
        std::lock_guard lock(provider.outcomeMutex);
        provider.blockOutcomeDelivery = true;
    }
    now = 300 + kOverallStartupDeadlineMs;
    HostOutcome hostResult = HostOutcome::Pending;
    std::thread host([&] { hostResult = controller.hostOutcome(); });
    bool deliveryEntered = false;
    {
        std::unique_lock lock(provider.outcomeMutex);
        deliveryEntered = provider.outcomeCv.wait_for(lock, std::chrono::seconds(2), [&] {
            return provider.outcomeDeliveryEntered;
        });
    }
    CHECK(deliveryEntered);
    CHECK(controller.outcome() == HostOutcome::ContinueWithoutMotchi);
    CHECK(controller.cancellation()->requestedGeneration() == generation);
    {
        std::lock_guard lock(provider.outcomeMutex);
        provider.releaseOutcomeDelivery = true;
    }
    provider.outcomeCv.notify_all();
    host.join();
    CHECK(hostResult == HostOutcome::ContinueWithoutMotchi);
    CHECK(provider.lastOutcome == kLaunchOutcomeAbandoned);
}

TEST_CASE("startup: a stalled provider submission does not hold deadline arbitration") {
    FakeProvider provider;
    {
        std::lock_guard lock(provider.submissionMutex);
        provider.blockAuthentication = true;
    }
    StartupController controller(provider, fakeClock, &provider);
    now = 400;
    bool beginResult = true;
    std::thread submission([&] { beginResult = controller.begin(); });
    bool submissionEntered = false;
    {
        std::unique_lock lock(provider.submissionMutex);
        submissionEntered = provider.submissionCv.wait_for(lock, std::chrono::seconds(2), [&] {
            return provider.authenticationEntered;
        });
    }
    CHECK(submissionEntered);
    now = 400 + kOverallStartupDeadlineMs;
    auto arbitration = std::async(std::launch::async, [&] { return controller.hostOutcome(); });
    const bool settledWhileSubmissionBlocked = arbitration.wait_for(std::chrono::milliseconds(200)) ==
        std::future_status::ready;
    CHECK(settledWhileSubmissionBlocked);
    {
        std::lock_guard lock(provider.submissionMutex);
        provider.releaseAuthentication = true;
    }
    provider.submissionCv.notify_all();
    submission.join();
    CHECK(arbitration.get() == HostOutcome::ContinueWithoutMotchi);
    CHECK(!beginResult);
    CHECK(controller.cancellation()->requestedGeneration() == controller.generation());
}

TEST_CASE("startup V2: artifact offer waits asynchronously for host-arbitrated consume ACK") {
    FakeProvider provider;
    StartupController controller(provider, fakeClock, &provider);
    constexpr std::array<uint8_t, 1> stable{MOTCHI_STARTUP_CHANNEL_STABLE};
    now = 100;
    CHECK(controller.setAuthenticationRequest(AuthenticationRequestMode::Interactive, false));
    CHECK(controller.begin());
    CHECK(controller.deviceAuthenticated(controller.generation(), stable,
        AuthenticationResultMode::BrowserFlowCompleted) == EventResult::Applied);
    CHECK(controller.selectBuild(stable[0]));
    const auto generation = controller.generation();
    CHECK(controller.progress(generation, {Stage::VerifyMetadata, 0, 0}) == EventResult::Applied);
    CHECK(controller.progress(generation, {Stage::Download, 100, 100}) == EventResult::Applied);
    CHECK(controller.progress(generation, {Stage::VerifyArtifact, 100, 100}) == EventResult::Applied);
    auto handoff = validV2Handoff(stable[0], now, 21);
    CHECK(controller.artifactOffered(generation, handoff) == EventResult::Applied);
    CHECK(controller.view() == View::ConsumePending);
    CHECK(provider.consumes == 1);
    CHECK(provider.launches == 0);
    CHECK(controller.readyConsumed(generation - 1, handoff.nonce) == EventResult::Late);
    CHECK(controller.readyConsumed(generation, handoff.nonce,
        {generation, handoff.nonce, handoff.pipePairId + 1, 1}) == EventResult::Invalid);
    CHECK(controller.readyConsumed(generation, handoff.nonce,
        {generation, handoff.nonce, handoff.pipePairId, 1}) == EventResult::Applied);
    CHECK(controller.readyConsumed(generation, handoff.nonce) == EventResult::Invalid);
    CHECK(controller.view() == View::Starting);
    CHECK(provider.launches == 1);
    CHECK(controller.runtimeResult(generation, handoff.nonce, true) == EventResult::Applied);
    CHECK(controller.hostOutcome() == HostOutcome::MotchiReady);
}

TEST_CASE("startup V2: consume paused at the host deadline cannot start or publish Ready") {
    FakeProvider provider;
    StartupController controller(provider, fakeClock, &provider);
    constexpr std::array<uint8_t, 1> stable{MOTCHI_STARTUP_CHANNEL_STABLE};
    now = 100;
    CHECK(controller.setAuthenticationRequest(AuthenticationRequestMode::Interactive, false));
    CHECK(controller.begin());
    CHECK(controller.deviceAuthenticated(controller.generation(), stable,
        AuthenticationResultMode::BrowserFlowCompleted) == EventResult::Applied);
    CHECK(controller.selectBuild(stable[0]));
    const auto generation = controller.generation();
    CHECK(controller.progress(generation, {Stage::VerifyMetadata, 0, 0}) == EventResult::Applied);
    CHECK(controller.progress(generation, {Stage::Download, 1, 1}) == EventResult::Applied);
    CHECK(controller.progress(generation, {Stage::VerifyArtifact, 1, 1}) == EventResult::Applied);
    auto handoff = validV2Handoff(stable[0], now, 22);
    CHECK(controller.artifactOffered(generation, handoff) == EventResult::Applied);
    now = 100 + kOverallStartupDeadlineMs;
    CHECK(controller.hostOutcome() == HostOutcome::ContinueWithoutMotchi);
    CHECK(controller.readyConsumed(generation, handoff.nonce) == EventResult::Late);
    CHECK(provider.launches == 0);  // A post-fence consume ACK never enqueues verified launch.
    (void)controller.poll();
    CHECK(controller.outcome() == HostOutcome::ContinueWithoutMotchi);
    CHECK(provider.launches == 0);
}

TEST_CASE("startup V2: host fallback closes launch admission against a consume ACK in flight") {
    FakeProvider provider;
    StartupController controller(provider, fakeClock, &provider);
    now = 100;
    CHECK(controller.setAuthenticationRequest(AuthenticationRequestMode::Interactive, false));
    CHECK(controller.begin());
    constexpr std::array<uint8_t, 1> stable{MOTCHI_STARTUP_CHANNEL_STABLE};
    CHECK(controller.deviceAuthenticated(controller.generation(), stable,
        AuthenticationResultMode::BrowserFlowCompleted) == EventResult::Applied);
    CHECK(controller.selectBuild(stable[0]));
    const uint32_t generation = controller.generation();
    CHECK(controller.progress(generation, {Stage::VerifyMetadata, 0, 0}) == EventResult::Applied);
    CHECK(controller.progress(generation, {Stage::Download, 1, 1}) == EventResult::Applied);
    CHECK(controller.progress(generation, {Stage::VerifyArtifact, 1, 1}) == EventResult::Applied);
    const auto handoff = validV2Handoff(stable[0], now, 85);
    CHECK(controller.artifactOffered(generation, handoff) == EventResult::Applied);
    {
        std::lock_guard lock(clockMutex);
        pauseClockSample = true;
        pauseClockCallNumber = 3;  // After ACK preflight, immediately before atomic launch admission.
        clockCallsSinceReset = 0;
        clockSampled = false;
        releaseClockSample = false;
    }
    EventResult ackResult = EventResult::Applied;
    std::thread ack([&] {
        ackResult = controller.readyConsumed(generation, handoff.nonce,
            {generation, handoff.nonce, handoff.pipePairId, 17});
    });
    bool ackAtAdmission = false;
    {
        std::unique_lock lock(clockMutex);
        ackAtAdmission = clockCv.wait_for(lock, std::chrono::seconds(2), [] { return clockSampled; });
    }
    CHECK(ackAtAdmission);
    now = 100 + kOverallStartupDeadlineMs;
    CHECK(controller.hostOutcome() == HostOutcome::ContinueWithoutMotchi);
    {
        std::lock_guard lock(clockMutex);
        releaseClockSample = true;
        pauseClockCallNumber = 0;
    }
    clockCv.notify_all();
    ack.join();
    CHECK(ackResult == EventResult::Late);
    CHECK(provider.launches == 0);
}

TEST_CASE("startup V2: matching cancellation ACK is single-use and stale/future ACKs are fenced") {
    FakeProvider provider;
    StartupController controller(provider, fakeClock, &provider);
    now = 100;
    CHECK(controller.begin());
    const auto staleGeneration = controller.generation();
    CHECK(controller.failed(staleGeneration,
        {MOTCHI_STARTUP_ERR_AUTHENTICATION_FAILED, true, Stage::None}) == EventResult::Applied);
    CHECK(controller.retry());
    const auto cancelledGeneration = controller.generation();
    CHECK(controller.exit());
    (void)controller.poll();
    CHECK(controller.cancelled(staleGeneration) == EventResult::Late);
    CHECK(controller.cancelled(cancelledGeneration + 1) == EventResult::Invalid);
    CHECK(controller.cancelled(cancelledGeneration) == EventResult::Applied);
    CHECK(controller.cancelled(cancelledGeneration) == EventResult::Late);
    CHECK(!controller.awaitingCleanup());  // The timely V1 helper ACK settles this legacy cleanup.
}

TEST_CASE("startup V2: cancellation ACK at the cleanup boundary cannot complete cleanup") {
    FakeProvider provider;
    StartupController controller(provider, fakeClock, &provider);
    now = 0;
    CHECK(controller.setAuthenticationRequest(AuthenticationRequestMode::Interactive, false));
    CHECK(controller.begin());
    const auto generation = controller.generation();
    CHECK(controller.exit());
    (void)controller.poll();
    CHECK(!controller.cancellation()->acknowledge(generation));
    now = kCleanupDeadlineMs;
    CHECK(controller.cancelled(generation) == EventResult::Late);
    CHECK(!controller.retry());
    CHECK(controller.hostOutcome() == HostOutcome::AbortMinecraftStartup);
}

TEST_CASE("startup V2: future consume ACK faults the active connection") {
    HWND window = CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, 1, 1,
                                  nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    CHECK(window != nullptr);
    StartupEventQueue events;
    CHECK(events.attach(window));
    FakeProvider provider;
    StartupController controller(provider, fakeClock, &provider);
    controller.bindEventQueue(&events);
    constexpr std::array<uint8_t, 1> stable{MOTCHI_STARTUP_CHANNEL_STABLE};
    now = 75;
    CHECK(controller.setAuthenticationRequest(AuthenticationRequestMode::Interactive, false));
    CHECK(controller.begin());
    CHECK(controller.deviceAuthenticated(controller.generation(), stable,
        AuthenticationResultMode::BrowserFlowCompleted) == EventResult::Applied);
    CHECK(controller.selectBuild(stable[0]));
    const auto generation = controller.generation();
    CHECK(controller.progress(generation, {Stage::VerifyMetadata, 0, 0}) == EventResult::Applied);
    CHECK(controller.progress(generation, {Stage::Download, 1, 1}) == EventResult::Applied);
    CHECK(controller.progress(generation, {Stage::VerifyArtifact, 1, 1}) == EventResult::Applied);
    const auto handoff = validV2Handoff(stable[0], now, 24);
    CHECK(controller.artifactOffered(generation, handoff) == EventResult::Applied);
    ProviderEvent future;
    future.kind = EventKind::ReadyConsumed;
    future.generation = generation + 1;
    future.nonce = handoff.nonce;
    CHECK(events.post(future));
    CHECK(events.drain(controller) == 1);
    CHECK(controller.view() == View::Cancelling);
    CHECK(controller.currentError().code == MOTCHI_STARTUP_V2_ERR_PROTOCOL_VIOLATION);
    CHECK(controller.cancellation()->requestedGeneration() == generation);
    ProviderEvent spoofedReady;
    spoofedReady.kind = EventKind::RuntimeResult;
    spoofedReady.generation = generation;
    spoofedReady.runtimeReady = true;
    CHECK(!events.post(spoofedReady));
    CHECK(events.drain(controller) == 0);
    CHECK(controller.currentError().code == MOTCHI_STARTUP_V2_ERR_PROTOCOL_VIOLATION);
    events.detach();
    DestroyWindow(window);
}

TEST_CASE("startup V2: cancel racing an outstanding consume fences the late consume ACK") {
    FakeProvider provider;
    StartupController controller(provider, fakeClock, &provider);
    constexpr std::array<uint8_t, 1> stable{MOTCHI_STARTUP_CHANNEL_STABLE};
    now = 50;
    CHECK(controller.setAuthenticationRequest(AuthenticationRequestMode::Interactive, false));
    CHECK(controller.begin());
    CHECK(controller.deviceAuthenticated(controller.generation(), stable,
        AuthenticationResultMode::BrowserFlowCompleted) == EventResult::Applied);
    CHECK(controller.selectBuild(stable[0]));
    const auto generation = controller.generation();
    CHECK(controller.progress(generation, {Stage::VerifyMetadata, 0, 0}) == EventResult::Applied);
    CHECK(controller.progress(generation, {Stage::Download, 1, 1}) == EventResult::Applied);
    CHECK(controller.progress(generation, {Stage::VerifyArtifact, 1, 1}) == EventResult::Applied);
    const auto handoff = validV2Handoff(stable[0], now, 23);
    CHECK(controller.artifactOffered(generation, handoff) == EventResult::Applied);
    CHECK(controller.exit());
    (void)controller.poll();
    CHECK(controller.readyConsumed(generation, handoff.nonce) == EventResult::Late);
    CHECK(provider.launches == 0);
    CHECK(controller.cancelled(generation) == EventResult::Applied);
    CHECK(controller.awaitingCleanup());
    controller.cancellation()->recordHostRetirement(generation);
    (void)controller.poll();
    CHECK(!controller.awaitingCleanup());
}

TEST_CASE("startup V2: protected session expiry cleans up then Retry starts fresh auth") {
    FakeProvider provider;
    StartupController controller(provider, fakeClock, &provider);
    constexpr std::array<uint8_t, 1> beta{MOTCHI_STARTUP_CHANNEL_BETA};
    now = 200;
    CHECK(controller.setAuthenticationRequest(AuthenticationRequestMode::Remembered, false));
    CHECK(controller.begin());
    CHECK(controller.deviceAuthenticated(controller.generation(), beta,
        AuthenticationResultMode::ExistingDeviceSession) == EventResult::Applied);
    CHECK(controller.selectBuild(beta[0]));
    const auto expired = controller.generation();
    CHECK(controller.failed(expired, {MOTCHI_STARTUP_V2_ERR_SESSION_EXPIRED, true, Stage::Download}) ==
          EventResult::Applied);
    CHECK(controller.view() == View::Cancelling);
    CHECK(controller.selectedChannel() == 0);
    CHECK(!controller.retry());
    CHECK(controller.cancelled(expired) == EventResult::Applied);
    // A timely helper CANCELLED alone must not clear the cleanup timer while host retirement is
    // outstanding; the view stays Cancelling until both proofs arrive.
    CHECK(controller.view() == View::Cancelling);
    CHECK(!controller.retry());
    controller.cancellation()->recordHostRetirement(expired);
    CHECK(controller.retry());
    CHECK(controller.generation() == expired + 1);
    CHECK(provider.authMode == AuthenticationRequestMode::Remembered);
    CHECK(controller.deviceAuthenticated(controller.generation(), beta,
        AuthenticationResultMode::ExistingDeviceSession) == EventResult::Applied);
    CHECK(controller.view() == View::SelectBuild);
}

TEST_CASE("startup V2: remembered service retry starts a fresh auth challenge and returns to selection") {
    FakeProvider provider;
    StartupController controller(provider, fakeClock, &provider);
    constexpr std::array<uint8_t, 1> stable{MOTCHI_STARTUP_CHANNEL_STABLE};
    now = 300;
    CHECK(controller.setAuthenticationRequest(AuthenticationRequestMode::Remembered, false));
    CHECK(controller.begin());
    CHECK(controller.deviceAuthenticated(controller.generation(), stable,
        AuthenticationResultMode::ExistingDeviceSession) == EventResult::Applied);
    CHECK(controller.selectBuild(stable[0]));
    const auto failed = controller.generation();
    CHECK(controller.failed(failed, {MOTCHI_STARTUP_V2_ERR_SERVICE_UNAVAILABLE, true, Stage::VerifyMetadata}) ==
          EventResult::Applied);
    CHECK(controller.cancelled(failed) == EventResult::Applied);
    controller.cancellation()->recordHostRetirement(failed);
    (void)controller.poll();
    CHECK(controller.retry());
    CHECK(controller.generation() == failed + 1);
    CHECK(provider.authMode == AuthenticationRequestMode::Remembered);
    CHECK(provider.selectionCalls == 1);
    CHECK(controller.deviceAuthenticated(controller.generation(), stable,
        AuthenticationResultMode::ExistingDeviceSession) == EventResult::Applied);
    CHECK(controller.view() == View::SelectBuild);
    CHECK(provider.selectionCalls == 1);
}

TEST_CASE("startup V2: remembered authentication 301 retries as explicit interactive Discord auth") {
    FakeProvider provider;
    StartupController controller(provider, fakeClock, &provider);
    constexpr std::array<uint8_t, 1> stable{MOTCHI_STARTUP_CHANNEL_STABLE};
    now = 400;
    CHECK(controller.setAuthenticationRequest(AuthenticationRequestMode::Remembered, false));
    CHECK(controller.begin());
    CHECK(controller.failed(controller.generation(),
        {MOTCHI_STARTUP_V2_ERR_AUTHENTICATION_FAILED, true, Stage::None}) == EventResult::Applied);
    const uint32_t failed = controller.generation();
    CHECK(controller.cancelled(failed) == EventResult::Applied);
    controller.cancellation()->recordHostRetirement(failed);
    (void)controller.poll();
    CHECK(controller.retry());
    CHECK(provider.authMode == AuthenticationRequestMode::Interactive);
    CHECK(!provider.remember);
    CHECK(controller.deviceAuthenticated(controller.generation(), stable,
        AuthenticationResultMode::BrowserFlowCompleted) == EventResult::Applied);
}

TEST_CASE("startup: first launch starts Discord auth and accepts current authorized roles") {
    FakeProvider provider;
    StartupController controller(provider, fakeClock, &provider);
    now = 1'000;
    CHECK(controller.begin());
    CHECK(controller.view() == View::Authenticating);
    CHECK(controller.jvmWaiting());
    CHECK(provider.authCalls == 1);
    CHECK(provider.authGenerations[0] == controller.generation());
    const std::array<uint8_t, 2> roles{MOTCHI_STARTUP_CHANNEL_STABLE, MOTCHI_STARTUP_CHANNEL_BETA};
    CHECK(authenticate(controller, roles) == EventResult::Applied);
    CHECK(controller.view() == View::SelectBuild);
    CHECK(!controller.usedDeviceSession());
    CHECK(controller.channels().size() == 2);
}

TEST_CASE("startup: device-session fixture displays supplied mode and authorized channel") {
    FakeProvider provider;
    StartupController controller(provider, fakeClock, &provider);
    now = 0;
    CHECK(controller.begin());
    const std::array<uint8_t, 1> stable{MOTCHI_STARTUP_CHANNEL_STABLE};
    CHECK(authenticate(controller, stable, true) == EventResult::Applied);
    CHECK(controller.usedDeviceSession());
    CHECK(controller.view() == View::SelectBuild);
    CHECK(controller.channels().size() == 1);
    CHECK(controller.selectBuild(MOTCHI_STARTUP_CHANNEL_STABLE));
    CHECK(provider.selectionCalls == 1);
}

TEST_CASE("startup: invalid entitlements and UI-selected unauthorized channel fail closed") {
    FakeProvider provider;
    StartupController controller(provider, fakeClock, &provider);
    now = 50;
    CHECK(controller.begin());
    const std::array<uint8_t, 2> unordered{MOTCHI_STARTUP_CHANNEL_BETA, MOTCHI_STARTUP_CHANNEL_STABLE};
    CHECK(authenticate(controller, unordered) == EventResult::Invalid);
    const std::array<uint8_t, 1> allowed{MOTCHI_STARTUP_CHANNEL_BETA};
    CHECK(authenticate(controller, allowed) == EventResult::Applied);
    CHECK(!controller.selectBuild(MOTCHI_STARTUP_CHANNEL_DEV));
    CHECK(provider.selectionCalls == 0);
    CHECK(controller.selectBuild(MOTCHI_STARTUP_CHANNEL_BETA));
    CHECK(provider.selections[0] == MOTCHI_STARTUP_CHANNEL_BETA);
}

TEST_CASE("startup: provisioning requires ordered fresh-download progress and ready is terminal") {
    FakeProvider provider;
    StartupController controller(provider, fakeClock, &provider);
    now = 1;
    CHECK(controller.begin());
    const std::array<uint8_t, 1> allowed{MOTCHI_STARTUP_CHANNEL_DEV};
    CHECK(authenticate(controller, allowed, true) == EventResult::Applied);
    CHECK(controller.selectBuild(MOTCHI_STARTUP_CHANNEL_DEV));
    const uint32_t generation = controller.generation();
    CHECK(controller.progress(generation, {Stage::VerifyMetadata, 0, 0}) == EventResult::Applied);
    CHECK(controller.progress(generation, {Stage::Download, 0, 100}) == EventResult::Applied);
    CHECK(controller.progress(generation, {Stage::Download, 90, 100}) == EventResult::Applied);
    CHECK(controller.progress(generation, {Stage::Download, 80, 100}) == EventResult::Invalid);
    CHECK(controller.progress(generation, {Stage::VerifyArtifact, 100, 100}) == EventResult::Applied);
    const auto handoff = validHandoff(MOTCHI_STARTUP_CHANNEL_DEV);
    CHECK(controller.runtimeResult(generation, handoff.nonce, true) == EventResult::Invalid);
    CHECK(controller.artifactVerified(generation, handoff) == EventResult::Applied);
    CHECK(provider.launches == 1);
    CHECK(controller.runtimeResult(generation, handoff.nonce, true) == EventResult::Applied);
    CHECK(controller.hostOutcome() == HostOutcome::MotchiReady);
    (void)controller.poll();
    CHECK(controller.outcome() == HostOutcome::MotchiReady);
    CHECK(!controller.jvmWaiting());
    CHECK(controller.runtimeResult(generation, handoff.nonce, true) == EventResult::Late);
}

TEST_CASE("startup: Retry restarts the failed authentication with a new generation") {
    FakeProvider provider;
    StartupController controller(provider, fakeClock, &provider);
    now = 100;
    CHECK(controller.begin());
    const uint32_t failedGeneration = controller.generation();
    CHECK(controller.failed(failedGeneration,
        {MOTCHI_STARTUP_ERR_AUTHENTICATION_FAILED, true, Stage::None}) == EventResult::Applied);
    CHECK(controller.view() == View::Error);
    now = 101;
    CHECK(controller.retry());
    CHECK(controller.generation() == failedGeneration + 1);
    CHECK(provider.authCalls == 2);
    CHECK(controller.view() == View::Authenticating);
    CHECK(controller.jvmWaiting());
}

TEST_CASE("startup: Retry restarts the same failed build operation with a fresh generation") {
    FakeProvider provider;
    StartupController controller(provider, fakeClock, &provider);
    now = 0;
    CHECK(controller.begin());
    const std::array<uint8_t, 1> allowed{MOTCHI_STARTUP_CHANNEL_BETA};
    CHECK(authenticate(controller, allowed, true) == EventResult::Applied);
    CHECK(controller.selectBuild(MOTCHI_STARTUP_CHANNEL_BETA));
    const uint32_t failedGeneration = controller.generation();
    CHECK(controller.failed(failedGeneration,
        {MOTCHI_STARTUP_ERR_NETWORK_TIMEOUT, true, Stage::Download}) == EventResult::Applied);
    CHECK(controller.failedOperation() == Operation::Provisioning);
    now = 10;
    CHECK(controller.retry());
    CHECK(controller.generation() == failedGeneration + 1);
    CHECK(provider.selectionCalls == 2);
    CHECK(provider.selections[1] == MOTCHI_STARTUP_CHANNEL_BETA);
}

TEST_CASE("startup: expired provisioning session reauthenticates and refreshes entitlements before retry") {
    HWND window = CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, 1, 1,
                                  nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    CHECK(window != nullptr);
    StartupEventQueue events;
    CHECK(events.attach(window));
    now = 0;
    FakeProvider provider;
    StartupController controller(provider, fakeClock, &provider);
    controller.bindEventQueue(&events);
    CHECK(controller.begin());
    constexpr std::array<uint8_t, 1> beta{MOTCHI_STARTUP_CHANNEL_BETA};
    ProviderEvent event;
    event.kind = EventKind::Authenticated;
    event.generation = controller.generation();
    event.channels[0] = beta[0];
    event.channelCount = 1;
    event.deviceSession = true;
    CHECK(events.post(event));
    CHECK(events.drain(controller) == 1);
    CHECK(controller.selectBuild(beta[0]));
    const auto expiredGeneration = controller.generation();
    event = {};
    event.kind = EventKind::Failed;
    event.generation = expiredGeneration;
    event.error = {MOTCHI_STARTUP_ERR_SESSION_EXPIRED, true, Stage::Download};
    CHECK(events.post(event));
    CHECK(events.drain(controller) == 1);
    CHECK(controller.view() == View::Cancelling);
    CHECK(!controller.usedDeviceSession());
    CHECK(controller.cancellation()->requestedGeneration() == expiredGeneration);
    CHECK(controller.cancellation()->acknowledge(expiredGeneration));
    (void)controller.poll();
    CHECK(controller.view() == View::Error);
    CHECK(controller.retry());
    CHECK(provider.authCalls == 2);
    CHECK(provider.selectionCalls == 1);
    const auto authGeneration = controller.generation();
    events.setGenerationFloor(authGeneration);
    event = {};
    event.kind = EventKind::Authenticated;
    event.generation = authGeneration;
    event.channels[0] = beta[0];
    event.channelCount = 1;
    CHECK(events.post(event));
    CHECK(events.drain(controller) == 1);
    CHECK(provider.selectionCalls == 2);
    CHECK(provider.selections[1] == beta[0]);
    CHECK(controller.view() == View::Progress);
    CHECK(controller.generation() == authGeneration + 1);
    events.detach();
    DestroyWindow(window);
}

TEST_CASE("startup: reauthentication rejects a channel withdrawn during expiry recovery") {
    now = 0;
    FakeProvider provider;
    StartupController controller(provider, fakeClock, &provider);
    CHECK(controller.begin());
    constexpr std::array<uint8_t, 1> beta{MOTCHI_STARTUP_CHANNEL_BETA};
    CHECK(authenticate(controller, beta, true) == EventResult::Applied);
    CHECK(controller.selectBuild(beta[0]));
    const auto expiredGeneration = controller.generation();
    CHECK(controller.failed(expiredGeneration,
        {MOTCHI_STARTUP_ERR_SESSION_EXPIRED, true, Stage::Download}) == EventResult::Applied);
    CHECK(controller.cancellation()->requestedGeneration() == expiredGeneration);
    CHECK(controller.cancellation()->acknowledge(expiredGeneration));
    (void)controller.poll();
    CHECK(controller.retry());
    const auto authenticationGeneration = controller.generation();
    constexpr std::array<uint8_t, 1> stable{MOTCHI_STARTUP_CHANNEL_STABLE};
    CHECK(controller.authenticated(authenticationGeneration, stable, false) == EventResult::Applied);
    CHECK(controller.view() == View::Error);
    CHECK(controller.currentError().code == MOTCHI_STARTUP_ERR_NOT_ENTITLED);
    CHECK(provider.selectionCalls == 1);
}

TEST_CASE("startup: future mailbox event cannot become valid during expiry recovery dispatch") {
    HWND window = CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, 1, 1,
                                  nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    CHECK(window != nullptr);
    StartupEventQueue events;
    CHECK(events.attach(window));
    now = 0;
    FakeProvider provider;
    StartupController controller(provider, fakeClock, &provider);
    controller.bindEventQueue(&events);
    CHECK(controller.begin());
    constexpr std::array<uint8_t, 1> beta{MOTCHI_STARTUP_CHANNEL_BETA};
    ProviderEvent event;
    event.kind = EventKind::Authenticated;
    event.generation = controller.generation();
    event.channels[0] = beta[0];
    event.channelCount = 1;
    CHECK(events.post(event));
    CHECK(events.drain(controller) == 1);
    CHECK(controller.selectBuild(beta[0]));
    const auto expiredGeneration = controller.generation();
    event = {};
    event.kind = EventKind::Failed;
    event.generation = expiredGeneration;
    event.error = {MOTCHI_STARTUP_ERR_SESSION_EXPIRED, true, Stage::Download};
    CHECK(events.post(event));
    CHECK(events.drain(controller) == 1);
    CHECK(controller.cancellation()->acknowledge(expiredGeneration));
    (void)controller.poll();
    CHECK(controller.retry());
    const auto authenticationGeneration = controller.generation();
    events.setGenerationFloor(authenticationGeneration);
    ProviderEvent authenticatedEvent;
    authenticatedEvent.kind = EventKind::Authenticated;
    authenticatedEvent.generation = authenticationGeneration;
    authenticatedEvent.channels[0] = beta[0];
    authenticatedEvent.channelCount = 1;
    ProviderEvent earlyNextGeneration;
    earlyNextGeneration.kind = EventKind::Failed;
    earlyNextGeneration.generation = authenticationGeneration + 1;
    earlyNextGeneration.error = {MOTCHI_STARTUP_ERR_SERVICE_UNAVAILABLE, true, Stage::None};
    CHECK(events.post(authenticatedEvent));
    CHECK(events.post(earlyNextGeneration));
    CHECK(events.drain(controller) == 2);
    CHECK(controller.generation() == authenticationGeneration + 1);
    CHECK(controller.view() == View::Cancelling);
    CHECK(controller.cancellation()->requestedGeneration() == authenticationGeneration + 1);
    CHECK(provider.selectionCalls == 2);
    events.detach();
    DestroyWindow(window);
}

TEST_CASE("startup: frozen V1 typed errors map to the controller seam with their retry policy") {
    struct FrozenError final { uint16_t code; bool retryable; };
    constexpr std::array<FrozenError, 26> errors{{
        {101, false}, {102, false}, {201, false}, {301, true}, {302, true}, {401, false}, {402, false},
        {501, true}, {502, false}, {503, true}, {504, false}, {505, false}, {506, true},
        {601, true}, {602, true}, {603, false}, {701, false}, {702, false}, {703, false}, {704, false},
        {801, true}, {802, true}, {803, true}, {901, true}, {902, false}, {903, true},
    }};
    // Startup V1 also defines 904 (readiness_timeout) and 1001 (internal).
    constexpr std::array<FrozenError, 2> trailing{{{904, true}, {1001, false}}};
    for (const auto item : errors) {
        FakeProvider provider;
        StartupController controller(provider, fakeClock, &provider);
        now = 0;
        CHECK(controller.begin());
        CHECK(controller.failed(controller.generation(), {item.code, item.retryable, Stage::None}) == EventResult::Applied);
        CHECK(controller.currentError().code == item.code);
        CHECK(controller.currentError().retryable == item.retryable);
    }
    for (const auto item : trailing) {
        FakeProvider provider;
        StartupController controller(provider, fakeClock, &provider);
        now = 0;
        CHECK(controller.begin());
        CHECK(controller.failed(controller.generation(), {item.code, item.retryable, Stage::None}) == EventResult::Applied);
    }
}

TEST_CASE("startup: Continue without Motchi and Exit yield distinct host outcomes") {
    FakeProvider continueProvider;
    StartupController continueController(continueProvider, fakeClock, &continueProvider);
    now = 0;
    CHECK(continueController.begin());
    CHECK(continueController.failed(continueController.generation(),
        {MOTCHI_STARTUP_ERR_SERVICE_UNAVAILABLE, true, Stage::None}) == EventResult::Applied);
    CHECK(continueController.continueWithoutMotchi());
    CHECK(continueController.hostOutcome() == HostOutcome::ContinueWithoutMotchi);
    (void)continueController.poll();
    CHECK(continueController.outcome() == HostOutcome::ContinueWithoutMotchi);
    CHECK(!continueController.jvmWaiting());

    FakeProvider exitProvider;
    StartupController exitController(exitProvider, fakeClock, &exitProvider);
    now = 0;
    CHECK(exitController.begin());
    CHECK(exitController.exit());
    CHECK(exitController.hostOutcome() == HostOutcome::AbortMinecraftStartup);
    (void)exitController.poll();
    CHECK(exitController.outcome() == HostOutcome::AbortMinecraftStartup);
    CHECK(exitController.cancellation()->requestedGeneration() == exitController.generation());
    CHECK(!exitController.jvmWaiting());
}

TEST_CASE("startup: an unattended hung provider falls back to Continue without Motchi at the deadline") {
    FakeProvider provider;
    StartupController controller(provider, fakeClock, &provider);
    now = 5'000;
    CHECK(controller.begin());
    const uint32_t generation = controller.generation();
    now = 5'000 + kOverallStartupDeadlineMs - 1;
    CHECK(controller.poll() == EventResult::Applied);
    CHECK(controller.jvmWaiting());
    now = 5'000 + kOverallStartupDeadlineMs;
    // The host scheduler applies the V2 fallback with no UI dispatch.
    CHECK(controller.hostOutcome() == HostOutcome::ContinueWithoutMotchi);
    (void)controller.poll();
    CHECK(controller.outcome() == HostOutcome::ContinueWithoutMotchi);
    CHECK(controller.cancellation()->requestedGeneration() == generation);
    CHECK(controller.authenticated(generation, {}, true) == EventResult::Late);
    CHECK(!controller.continueWithoutMotchi());
}

TEST_CASE("startup: Exit at deadline equality resolves to the host fallback") {
    FakeProvider provider;
    StartupController controller(provider, fakeClock, &provider);
    now = 40;
    CHECK(controller.begin());
    now = 40 + kOverallStartupDeadlineMs;
    CHECK(controller.exit());  // publishes an intent; deadline equality is arbitrated by the host
    CHECK(controller.hostOutcome() == HostOutcome::ContinueWithoutMotchi);
    (void)controller.poll();
    CHECK(controller.outcome() == HostOutcome::ContinueWithoutMotchi);
    CHECK(controller.cancellation()->requestedGeneration() == controller.generation());
}

TEST_CASE("startup: visible error deadline remains bounded across Retry") {
    FakeProvider provider;
    StartupController controller(provider, fakeClock, &provider);
    now = 10;
    CHECK(controller.begin());
    CHECK(controller.failed(controller.generation(),
        {MOTCHI_STARTUP_ERR_NETWORK_UNREACHABLE, true, Stage::None}) == EventResult::Applied);
    now = 100;
    CHECK(controller.remainingMs() == kOverallStartupDeadlineMs - 90);
    now = 100;
    CHECK(controller.retry());
    now = 100;
    CHECK(controller.remainingMs() == kOverallStartupDeadlineMs - 90);
    now = 10 + kOverallStartupDeadlineMs;
    CHECK(controller.hostOutcome() == HostOutcome::ContinueWithoutMotchi);
    (void)controller.poll();
    CHECK(controller.outcome() == HostOutcome::ContinueWithoutMotchi);
}

TEST_CASE("startup: host arbiter re-samples the clock and applies the V2 fallback for a queued Continue") {
    FakeProvider provider;
    StartupController controller(provider, fakeClock, &provider);
    {
        std::lock_guard lock(clockMutex);
        now = 10;
        pauseClockSample = false;
        clockSampled = false;
        releaseClockSample = false;
    }
    CHECK(controller.begin());
    CHECK(controller.failed(controller.generation(),
        {MOTCHI_STARTUP_ERR_SERVICE_UNAVAILABLE, true, Stage::None}) == EventResult::Applied);
    {
        std::lock_guard lock(clockMutex);
        now = 10 + kOverallStartupDeadlineMs - 1;
        pauseClockSample = true;
    }
    HostOutcome arbitrated = HostOutcome::Pending;
    std::thread host([&] { arbitrated = controller.hostOutcome(); });
    bool sampled = false;
    {
        std::unique_lock lock(clockMutex);
        sampled = clockCv.wait_for(lock, std::chrono::seconds(2), [] { return clockSampled; });
    }
    CHECK(sampled);
    CHECK(controller.remainingMs() == 1);  // Explicit Continue won while one millisecond remained.
    CHECK(controller.continueWithoutMotchi());
    {
        std::lock_guard lock(clockMutex);
        now = 10 + kOverallStartupDeadlineMs;
        releaseClockSample = true;
    }
    clockCv.notify_all();
    host.join();
    CHECK(arbitrated == HostOutcome::ContinueWithoutMotchi);
    CHECK(controller.hostOutcome() == HostOutcome::ContinueWithoutMotchi);
    (void)controller.poll();
    CHECK(controller.outcome() == HostOutcome::ContinueWithoutMotchi);
}

TEST_CASE("startup: host arbiter falls back to Continue when Ready is queued across the deadline") {
    FakeProvider provider;
    StartupController controller(provider, fakeClock, &provider);
    {
        std::lock_guard lock(clockMutex);
        now = 0;
        pauseClockSample = false;
        clockSampled = false;
        releaseClockSample = false;
    }
    CHECK(controller.begin());
    constexpr std::array<uint8_t, 1> allowed{MOTCHI_STARTUP_CHANNEL_STABLE};
    CHECK(authenticate(controller, allowed) == EventResult::Applied);
    CHECK(controller.selectBuild(allowed[0]));
    const auto generation = controller.generation();
    CHECK(controller.progress(generation, {Stage::VerifyMetadata, 0, 0}) == EventResult::Applied);
    CHECK(controller.progress(generation, {Stage::Download, 1, 1}) == EventResult::Applied);
    CHECK(controller.progress(generation, {Stage::VerifyArtifact, 1, 1}) == EventResult::Applied);
    const auto handoff = validHandoff(allowed[0]);
    CHECK(controller.artifactVerified(generation, handoff) == EventResult::Applied);
    {
        std::lock_guard lock(clockMutex);
        now = kOverallStartupDeadlineMs - 1;
        pauseClockSample = true;
    }
    HostOutcome arbitrated = HostOutcome::Pending;
    std::thread host([&] { arbitrated = controller.hostOutcome(); });
    bool sampled = false;
    {
        std::unique_lock lock(clockMutex);
        sampled = clockCv.wait_for(lock, std::chrono::seconds(2), [] { return clockSampled; });
    }
    CHECK(sampled);
    CHECK(controller.runtimeResult(generation, handoff.nonce, true) == EventResult::Applied);
    {
        std::lock_guard lock(clockMutex);
        now = kOverallStartupDeadlineMs;
        releaseClockSample = true;
    }
    clockCv.notify_all();
    host.join();
    CHECK(arbitrated == HostOutcome::ContinueWithoutMotchi);
    CHECK(controller.hostOutcome() == HostOutcome::ContinueWithoutMotchi);
    (void)controller.poll();
    CHECK(controller.outcome() == HostOutcome::ContinueWithoutMotchi);
    CHECK(!controller.awaitingCleanup());
    CHECK(controller.cancellation()->requestedGeneration() == generation);
    CHECK(controller.cancellation()->acknowledge(generation));
    (void)controller.poll();
    CHECK(!controller.awaitingCleanup());
    CHECK(controller.view() == View::Terminal);
}

TEST_CASE("startup: provider rejection is surfaced and remains an explicit three-action error state") {
    FakeProvider provider;
    provider.accept = false;
    StartupController controller(provider, fakeClock, &provider);
    now = 0;
    CHECK(!controller.begin());
    CHECK(controller.view() == View::Error);
    CHECK(controller.currentError().code == MOTCHI_STARTUP_ERR_INTERNAL);
    CHECK(controller.continueWithoutMotchi());
    CHECK(controller.hostOutcome() == HostOutcome::ContinueWithoutMotchi);
    (void)controller.poll();
    CHECK(controller.outcome() == HostOutcome::ContinueWithoutMotchi);
}

TEST_CASE("startup: provider mailbox is bounded and accepts concurrent sanitized events") {
    HWND target = CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, 1, 1,
                                  nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    CHECK(target != nullptr);
    StartupEventQueue events;
    CHECK(events.attach(target));
    std::array<uint32_t, 4> accepted{};
    std::array<std::thread, 4> producers;
    for (size_t i = 0; i < producers.size(); ++i) {
        producers[i] = std::thread([&, i] {
            for (uint32_t j = 0; j < 8; ++j) {
                ProviderEvent event;
                event.kind = EventKind::Progress;
                event.generation = 1;
                accepted[i] += events.post(event) ? 1u : 0u;
            }
        });
    }
    for (auto& producer : producers) producer.join();
    uint32_t acceptedTotal = 0;
    for (const uint32_t count : accepted) acceptedTotal += count;
    CHECK(acceptedTotal == 32);
    FakeProvider provider;
    StartupController controller(provider, fakeClock, &provider);
    CHECK(events.drain(controller) == 1);
    events.detach();
    CHECK(!events.post(ProviderEvent{}));
    DestroyWindow(target);
}

TEST_CASE("startup: the host deadline starts at suspension and expires without UI dispatch") {
    now = 100;
    FakeProvider provider;
    StartupController controller(provider, fakeClock);
    CHECK(controller.armHostDeadline() == 100 + kOverallStartupDeadlineMs);
    now += kOverallStartupDeadlineMs - 1;
    CHECK(controller.hostOutcome() == HostOutcome::Pending);
    CHECK(controller.begin());
    ++now;
    CHECK(controller.hostOutcome() == HostOutcome::ContinueWithoutMotchi);
    CHECK(controller.view() == View::Authenticating);
    CHECK(controller.authenticated(controller.generation(), {}, true) == EventResult::Late);
    CHECK(controller.outcome() == HostOutcome::ContinueWithoutMotchi);
    CHECK(controller.cancellation()->requestedGeneration() == controller.generation());
}

TEST_CASE("startup: independent arbiter applies the deadline while UI dispatch is stopped") {
    FakeProvider provider;
    StartupController controller(provider, fakeClock, &provider, true);
    {
        std::lock_guard lock(clockMutex);
        now = 15'000;
    }
    CHECK(controller.begin());
    const uint64_t deadline = 15'000 + kOverallStartupDeadlineMs;
    {
        std::lock_guard lock(clockMutex);
        now = deadline;
    }
    const auto realDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (controller.outcome() == HostOutcome::Pending && std::chrono::steady_clock::now() < realDeadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    CHECK(controller.outcome() == HostOutcome::ContinueWithoutMotchi);
    CHECK(controller.cancellation()->requestedGeneration() == controller.generation());
    CHECK(!controller.jvmWaiting());
}

TEST_CASE("startup: cancellation retires auth, selection, every progress stage, and runtime start") {
    constexpr std::array<uint8_t, 1> allowed{MOTCHI_STARTUP_CHANNEL_STABLE};
    for (unsigned stage = 0; stage <= 5; ++stage) {
        now = 0;
        FakeProvider provider;
        StartupController controller(provider, fakeClock, &provider);
        CHECK(controller.begin());
        if (stage >= 1) CHECK(authenticate(controller, allowed) == EventResult::Applied);
        if (stage >= 2) CHECK(controller.selectBuild(allowed[0]));
        const auto generation = controller.generation();
        if (stage >= 2) CHECK(controller.progress(generation, {Stage::VerifyMetadata, 0, 0}) == EventResult::Applied);
        if (stage >= 3) CHECK(controller.progress(generation, {Stage::Download, 0, 1}) == EventResult::Applied);
        if (stage >= 4) CHECK(controller.progress(generation, {Stage::VerifyArtifact, 1, 1}) == EventResult::Applied);
        const auto handoff = validHandoff(allowed[0]);
        if (stage == 5) CHECK(controller.artifactVerified(generation, handoff) == EventResult::Applied);
        CHECK(controller.exit());
        CHECK(controller.hostOutcome() == HostOutcome::AbortMinecraftStartup);
        CHECK(controller.view() == View::Cancelling);
        CHECK(controller.cancellation()->requestedGeneration() == generation);
        CHECK(controller.artifactVerified(generation, handoff) == EventResult::Late);
        CHECK(controller.runtimeResult(generation, handoff.nonce, true) == EventResult::Late);
        CHECK(!controller.retry());
        CHECK(controller.cancellation()->acknowledge(generation));
        CHECK(!controller.cancellation()->acknowledge(generation));
        (void)controller.poll();
        CHECK(controller.view() == View::Terminal);
    }
}

TEST_CASE("startup: progress bursts preserve stage order and handoff, with one bounded batch per dispatch") {
    HWND window = CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, 1, 1,
                                  nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    CHECK(window != nullptr);
    StartupEventQueue events;
    CHECK(events.attach(window));
    now = 0;
    FakeProvider provider;
    provider.replenish = &events;
    StartupController controller(provider, fakeClock, &provider);
    CHECK(controller.begin());
    constexpr std::array<uint8_t, 1> allowed{MOTCHI_STARTUP_CHANNEL_STABLE};
    CHECK(authenticate(controller, allowed) == EventResult::Applied);
    CHECK(controller.selectBuild(allowed[0]));
    events.setGenerationFloor(controller.generation());
    ProviderEvent event;
    event.generation = controller.generation();
    event.kind = EventKind::Progress;
    event.progress = {Stage::VerifyMetadata, 0, 0};
    CHECK(events.post(event));
    for (uint64_t bytes = 0; bytes <= 32; ++bytes) {
        event.progress = {Stage::Download, bytes, 32};
        CHECK(events.post(event));
    }
    event.progress = {Stage::VerifyArtifact, 32, 32};
    CHECK(events.post(event));
    event.kind = EventKind::ArtifactVerified;
    event.handoff = validHandoff(allowed[0]);
    CHECK(events.post(event));
    CHECK(events.drain(controller) == 4);
    CHECK(provider.queuedAck);
    CHECK(controller.view() == View::Starting);
    CHECK(events.drain(controller) == 1);
    CHECK(controller.hostOutcome() == HostOutcome::MotchiReady);
    (void)controller.poll();
    CHECK(controller.outcome() == HostOutcome::MotchiReady);
    events.detach();
    DestroyWindow(window);
}

TEST_CASE("startup: mailbox surfaces future, malformed, regressed progress, and overflow") {
    HWND window = CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, 1, 1,
                                  nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    CHECK(window != nullptr);
    StartupEventQueue events;
    CHECK(events.attach(window));
    for (unsigned fault = 0; fault < 5; ++fault) {
        now = 0;
        FakeProvider provider;
        StartupController controller(provider, fakeClock, &provider);
        CHECK(controller.begin());
        events.setGenerationFloor(controller.generation());
        ProviderEvent event;
        event.kind = EventKind::Authenticated;
        event.generation = controller.generation();
        event.channels[0] = MOTCHI_STARTUP_CHANNEL_STABLE;
        event.channelCount = 1;
        if (fault == 0) {
            ++event.generation;
            CHECK(events.post(event));
        } else if (fault == 1) {
            event.channelCount = UINT8_MAX;
            CHECK(!events.post(event));
        } else if (fault == 2 || fault == 3) {
            constexpr std::array<uint8_t, 1> allowed{MOTCHI_STARTUP_CHANNEL_STABLE};
            CHECK(authenticate(controller, allowed) == EventResult::Applied);
            CHECK(controller.selectBuild(allowed[0]));
            event.generation = controller.generation();
            event.kind = EventKind::Progress;
            event.progress = {Stage::VerifyMetadata, 4, 10};
            CHECK(events.post(event));
            if (fault == 3) CHECK(events.drain(controller) == 1);
            event.progress.done = 3;
            CHECK(events.post(event));
            if (fault == 3) {
                event.progress.done = 5;
                CHECK(events.post(event));
            }
        } else {
            for (size_t i = 0; i < StartupEventQueue::kCapacity; ++i) CHECK(events.post(event));
            CHECK(!events.post(event));
        }
        (void)events.drain(controller);
        CHECK(controller.currentError().code == MOTCHI_STARTUP_ERR_PROTOCOL_VIOLATION);
        CHECK(controller.view() == View::Cancelling);
        CHECK(!controller.retry());
        CHECK(controller.cancellation()->acknowledge(controller.generation()));
        (void)controller.poll();
        CHECK(controller.view() == View::Error);
        CHECK(controller.retry());
        CHECK(controller.authenticated(controller.generation() - 1, {}, false) == EventResult::Late);
        events.detach();
        CHECK(events.attach(window));
    }
    events.detach();
    DestroyWindow(window);
}

TEST_CASE("startup: mailbox drops stale generations before capacity and preserves current terminal event") {
    HWND window = CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, 1, 1,
                                  nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    CHECK(window != nullptr);
    StartupEventQueue events;
    CHECK(events.attach(window));
    now = 0;
    FakeProvider provider;
    StartupController controller(provider, fakeClock, &provider);
    controller.bindEventQueue(&events);
    CHECK(controller.begin());
    const auto oldGeneration = controller.generation();
    CHECK(controller.failed(oldGeneration,
        {MOTCHI_STARTUP_ERR_AUTHENTICATION_FAILED, true, Stage::None}) == EventResult::Applied);
    ProviderEvent stale;
    stale.kind = EventKind::Authenticated;
    stale.generation = oldGeneration;
    stale.channels[0] = MOTCHI_STARTUP_CHANNEL_STABLE;
    stale.channelCount = 1;
    for (unsigned i = 0; i < StartupEventQueue::kCapacity; ++i) CHECK(events.post(stale));
    events.setGenerationFloor(oldGeneration + 1);
    CHECK(controller.retry());
    const auto currentGeneration = controller.generation();
    for (unsigned i = 0; i < StartupEventQueue::kCapacity; ++i) CHECK(events.post(stale));
    ProviderEvent current;
    current.kind = EventKind::Failed;
    current.generation = currentGeneration;
    current.error = {MOTCHI_STARTUP_ERR_SERVICE_UNAVAILABLE, true, Stage::None};
    CHECK(events.post(current));
    CHECK(events.drain(controller) == 1);
    CHECK(controller.currentError().code == MOTCHI_STARTUP_ERR_SERVICE_UNAVAILABLE);
    CHECK(controller.view() == View::Error);
    CHECK(controller.cancellation()->requestedGeneration() == 0);
    events.detach();
    DestroyWindow(window);
}

TEST_CASE("startup: only a fresh single-use handoff and matching runtime acknowledgement publish readiness") {
    now = 0;
    constexpr std::array<uint8_t, 1> allowed{MOTCHI_STARTUP_CHANNEL_STABLE};
    FakeProvider provider;
    StartupController controller(provider, fakeClock, &provider);
    CHECK(controller.begin());
    CHECK(authenticate(controller, allowed) == EventResult::Applied);
    CHECK(controller.selectBuild(allowed[0]));
    auto stageHandoff = [&] {
        const auto generation = controller.generation();
        CHECK(controller.progress(generation, {Stage::VerifyMetadata, 0, 0}) == EventResult::Applied);
        CHECK(controller.progress(generation, {Stage::Download, 1, 1}) == EventResult::Applied);
        CHECK(controller.progress(generation, {Stage::VerifyArtifact, 1, 1}) == EventResult::Applied);
        return generation;
    };
    const auto first = stageHandoff();
    auto handoff = validHandoff(allowed[0]);
    handoff.validForMs = 1;
    now = 1;
    CHECK(controller.artifactVerified(first, handoff) == EventResult::Invalid);
    handoff = validHandoff(MOTCHI_STARTUP_CHANNEL_DEV);
    CHECK(controller.artifactVerified(first, handoff) == EventResult::Invalid);
    CHECK(provider.launches == 0);
    handoff = validHandoff(allowed[0]);
    CHECK(controller.artifactVerified(first, handoff) == EventResult::Applied);
    CHECK(provider.launchDeadline == 60'001);
    CHECK(controller.artifactVerified(first, handoff) == EventResult::Invalid);
    CHECK(controller.runtimeResult(first, HandoffNonce{2}, true) == EventResult::Invalid);
    CHECK(controller.hostOutcome() == HostOutcome::Pending);
    CHECK(controller.runtimeResult(first, handoff.nonce, false) == EventResult::Applied);
    CHECK(provider.launches == 1);
    CHECK(controller.cancellation()->acknowledge(first));
    (void)controller.poll();
    CHECK(controller.retry());
    CHECK(!controller.retry());
    CHECK(authenticate(controller, allowed) == EventResult::Applied);
    CHECK(controller.selectBuild(allowed[0]));
    const auto second = stageHandoff();
    CHECK(controller.artifactVerified(second, handoff) == EventResult::Invalid);
    handoff = validHandoff(allowed[0], 2);
    CHECK(controller.artifactVerified(second, handoff) == EventResult::Applied);
    CHECK(controller.runtimeResult(first, handoff.nonce, true) == EventResult::Late);
    CHECK(controller.runtimeResult(second, handoff.nonce, true) == EventResult::Applied);
    CHECK(provider.launches == 2);
    CHECK(controller.hostOutcome() == HostOutcome::MotchiReady);
    (void)controller.poll();
    CHECK(controller.outcome() == HostOutcome::MotchiReady);
}

TEST_CASE("startup: cancellation after runtime readiness supersedes Ready in host arbitration") {
    FakeProvider provider;
    StartupController controller(provider, fakeClock, &provider);
    now = 0;
    CHECK(controller.begin());
    constexpr std::array<uint8_t, 1> allowed{MOTCHI_STARTUP_CHANNEL_STABLE};
    CHECK(authenticate(controller, allowed) == EventResult::Applied);
    CHECK(controller.selectBuild(allowed[0]));
    const auto generation = controller.generation();
    CHECK(controller.progress(generation, {Stage::VerifyMetadata, 0, 0}) == EventResult::Applied);
    CHECK(controller.progress(generation, {Stage::Download, 1, 1}) == EventResult::Applied);
    CHECK(controller.progress(generation, {Stage::VerifyArtifact, 1, 1}) == EventResult::Applied);
    const auto handoff = validHandoff(allowed[0]);
    CHECK(controller.artifactVerified(generation, handoff) == EventResult::Applied);
    // Runtime readiness queues Ready; an Exit/destruction that requests cleanup before the host
    // arbitrates must supersede it in the single host-owned transition.
    CHECK(controller.runtimeResult(generation, handoff.nonce, true) == EventResult::Applied);
    CHECK(controller.exit());
    CHECK(controller.hostOutcome() == HostOutcome::AbortMinecraftStartup);
    (void)controller.poll();
    CHECK(controller.outcome() == HostOutcome::AbortMinecraftStartup);
    CHECK(controller.awaitingCleanup());
    CHECK(controller.cancellation()->requestedGeneration() == generation);
    CHECK(controller.cancellation()->acknowledge(generation));
    (void)controller.poll();
    CHECK(!controller.awaitingCleanup());
    CHECK(controller.view() == View::Terminal);
}

TEST_CASE("startup V2: protected-302 timeout preserves its cause and quarantines until retirement") {
    FakeProvider provider;
    StartupController controller(provider, fakeClock, &provider);
    now = 0;
    CHECK(controller.setAuthenticationRequest(AuthenticationRequestMode::Interactive, false));
    CHECK(controller.begin());
    constexpr std::array<uint8_t, 1> beta{MOTCHI_STARTUP_CHANNEL_BETA};
    CHECK(controller.deviceAuthenticated(controller.generation(), beta,
        AuthenticationResultMode::BrowserFlowCompleted) == EventResult::Applied);
    CHECK(controller.selectBuild(beta[0]));
    const auto failed = controller.generation();
    CHECK(controller.failed(failed, {MOTCHI_STARTUP_V2_ERR_SESSION_EXPIRED, true, Stage::Download}) ==
          EventResult::Applied);
    CHECK(controller.view() == View::Cancelling);
    // Both owners report retirement at equality before the next poll; neither proof can
    // retroactively turn an expired cleanup into a successful 302 recovery.
    now = kCleanupDeadlineMs;
    controller.cancellation()->recordHelperRetirement(failed);
    controller.cancellation()->recordHostRetirement(failed);
    (void)controller.poll();
    CHECK(controller.currentError().code == MOTCHI_STARTUP_V2_ERR_SESSION_EXPIRED);
    CHECK(controller.view() == View::Error);
    CHECK(controller.retryAvailable());
    // Continue remains a separate terminal action even after the owners have retired.
    CHECK(controller.continueWithoutMotchi());
    CHECK(controller.hostOutcome() == HostOutcome::ContinueWithoutMotchi);
}

TEST_CASE("startup V2: cancellation-stage 803 cannot replace the original 302 cause") {
    FakeProvider provider;
    StartupController controller(provider, fakeClock, &provider);
    now = 0;
    CHECK(controller.setAuthenticationRequest(AuthenticationRequestMode::Interactive, false));
    CHECK(controller.begin());
    constexpr std::array<uint8_t, 1> beta{MOTCHI_STARTUP_CHANNEL_BETA};
    CHECK(controller.deviceAuthenticated(controller.generation(), beta,
        AuthenticationResultMode::BrowserFlowCompleted) == EventResult::Applied);
    CHECK(controller.selectBuild(beta[0]));
    const auto failed = controller.generation();
    CHECK(controller.failed(failed, {MOTCHI_STARTUP_V2_ERR_SESSION_EXPIRED, true, Stage::Download}) ==
          EventResult::Applied);
    CHECK(controller.view() == View::Cancelling);
    // The helper reports 803 during cancellation instead of a matching CANCELLED.
    CHECK(controller.failed(failed, {MOTCHI_STARTUP_V2_ERR_STAGING_FAILED, true, Stage::None},
                            MOTCHI_STARTUP_V2_STATE_CANCELLING) ==
          EventResult::Applied);
    CHECK(controller.currentError().code == MOTCHI_STARTUP_V2_ERR_SESSION_EXPIRED);
    CHECK(controller.view() == View::Error);
    CHECK(!controller.retryAvailable());
    CHECK(!controller.retry());
}

TEST_CASE("startup V2: cleanup 803 cannot replace an original internal startup failure") {
    FakeProvider provider;
    provider.accept = false;
    StartupController controller(provider, fakeClock, &provider);
    now = 0;
    CHECK(controller.setAuthenticationRequest(AuthenticationRequestMode::Interactive, false));
    CHECK(!controller.begin());
    const uint32_t generation = controller.generation();
    CHECK(controller.currentError().code == MOTCHI_STARTUP_ERR_INTERNAL);
    CHECK(controller.failed(generation, {MOTCHI_STARTUP_V2_ERR_STAGING_FAILED, true, Stage::None},
                            MOTCHI_STARTUP_V2_STATE_CANCELLING) == EventResult::Applied);
    CHECK(controller.currentError().code == MOTCHI_STARTUP_ERR_INTERNAL);
    CHECK(!controller.retryAvailable());
}

TEST_CASE("startup V2: ordinary staging 803 cannot masquerade as cancellation cleanup") {
    FakeProvider provider;
    StartupController controller(provider, fakeClock, &provider);
    now = 0;
    CHECK(controller.setAuthenticationRequest(AuthenticationRequestMode::Interactive, false));
    CHECK(controller.begin());
    constexpr std::array<uint8_t, 1> stable{MOTCHI_STARTUP_CHANNEL_STABLE};
    CHECK(controller.deviceAuthenticated(controller.generation(), stable,
        AuthenticationResultMode::BrowserFlowCompleted) == EventResult::Applied);
    CHECK(controller.selectBuild(stable[0]));
    const auto generation = controller.generation();
    CHECK(controller.failed(generation, {MOTCHI_STARTUP_V2_ERR_SESSION_EXPIRED, true, Stage::Download}) ==
          EventResult::Applied);
    CHECK(controller.failed(generation, {MOTCHI_STARTUP_V2_ERR_STAGING_FAILED, true, Stage::Download},
                            MOTCHI_STARTUP_V2_STATE_DOWNLOAD) == EventResult::Invalid);
    controller.protocolViolation();
    CHECK(controller.view() == View::Cancelling);
    CHECK(controller.currentError().code == MOTCHI_STARTUP_V2_ERR_SESSION_EXPIRED);
    CHECK(controller.awaitingCleanup());
}

TEST_CASE("startup V2: Retry admits after host retirement in either order") {
    // Host retires before the helper ACK.
    FakeProvider hostFirst;
    StartupController controller(hostFirst, fakeClock, &hostFirst);
    now = 0;
    CHECK(controller.setAuthenticationRequest(AuthenticationRequestMode::Interactive, false));
    CHECK(controller.begin());
    constexpr std::array<uint8_t, 1> beta{MOTCHI_STARTUP_CHANNEL_BETA};
    CHECK(controller.deviceAuthenticated(controller.generation(), beta,
        AuthenticationResultMode::BrowserFlowCompleted) == EventResult::Applied);
    CHECK(controller.selectBuild(beta[0]));
    const auto failed = controller.generation();
    CHECK(controller.failed(failed, {MOTCHI_STARTUP_V2_ERR_SESSION_EXPIRED, true, Stage::Download}) ==
          EventResult::Applied);
    controller.cancellation()->recordHostRetirement(failed);
    CHECK(!controller.retry());  // helper has not yet acknowledged
    CHECK(controller.cancelled(failed) == EventResult::Applied);
    CHECK(controller.retry());
    CHECK(controller.generation() == failed + 1);
}

TEST_CASE("startup V2: an expired offer is retired by a late ACK instead of leaving the UI pending") {
    FakeProvider provider;
    StartupController controller(provider, fakeClock, &provider);
    now = 100;
    CHECK(controller.setAuthenticationRequest(AuthenticationRequestMode::Interactive, false));
    CHECK(controller.begin());
    constexpr std::array<uint8_t, 1> stable{MOTCHI_STARTUP_CHANNEL_STABLE};
    CHECK(controller.deviceAuthenticated(controller.generation(), stable,
        AuthenticationResultMode::BrowserFlowCompleted) == EventResult::Applied);
    CHECK(controller.selectBuild(stable[0]));
    const auto generation = controller.generation();
    CHECK(controller.progress(generation, {Stage::VerifyMetadata, 0, 0}) == EventResult::Applied);
    CHECK(controller.progress(generation, {Stage::Download, 1, 1}) == EventResult::Applied);
    CHECK(controller.progress(generation, {Stage::VerifyArtifact, 1, 1}) == EventResult::Applied);
    const auto handoff = validV2Handoff(stable[0], now, 33);
    CHECK(controller.artifactOffered(generation, handoff) == EventResult::Applied);
    CHECK(controller.view() == View::ConsumePending);
    now += 60'000;
    CHECK(controller.readyConsumed(generation, handoff.nonce) == EventResult::Late);
    CHECK(controller.view() != View::ConsumePending);
    CHECK(controller.currentError().code == MOTCHI_STARTUP_V2_ERR_READINESS_TIMEOUT);
    CHECK(controller.awaitingCleanup());
}

TEST_CASE("startup V2: READY_CONSUMED without host custody bars launch and faults the consume") {
    FakeProvider provider;
    StartupController controller(provider, fakeClock, &provider);
    now = 100;
    CHECK(controller.setAuthenticationRequest(AuthenticationRequestMode::Interactive, false));
    CHECK(controller.begin());
    constexpr std::array<uint8_t, 1> stable{MOTCHI_STARTUP_CHANNEL_STABLE};
    CHECK(controller.deviceAuthenticated(controller.generation(), stable,
        AuthenticationResultMode::BrowserFlowCompleted) == EventResult::Applied);
    CHECK(controller.selectBuild(stable[0]));
    const auto generation = controller.generation();
    CHECK(controller.progress(generation, {Stage::VerifyMetadata, 0, 0}) == EventResult::Applied);
    CHECK(controller.progress(generation, {Stage::Download, 1, 1}) == EventResult::Applied);
    CHECK(controller.progress(generation, {Stage::VerifyArtifact, 1, 1}) == EventResult::Applied);
    const auto handoff = validV2Handoff(stable[0], now, 34);
    CHECK(controller.artifactOffered(generation, handoff) == EventResult::Applied);
    CHECK(controller.readyConsumed(generation, handoff.nonce) == EventResult::Invalid);
    CHECK(provider.launches == 0);
    CHECK(controller.view() == View::ConsumePending);
}

TEST_CASE("startup: the started launch outcome is emitted exactly once after host commitment") {
    FakeProvider provider;
    StartupController controller(provider, fakeClock, &provider);
    now = 100;
    CHECK(controller.setAuthenticationRequest(AuthenticationRequestMode::Interactive, false));
    CHECK(controller.begin());
    constexpr std::array<uint8_t, 1> allowed{MOTCHI_STARTUP_CHANNEL_STABLE};
    CHECK(controller.deviceAuthenticated(controller.generation(), allowed,
        AuthenticationResultMode::BrowserFlowCompleted) == EventResult::Applied);
    CHECK(controller.selectBuild(allowed[0]));
    const auto generation = controller.generation();
    CHECK(controller.progress(generation, {Stage::VerifyMetadata, 0, 0}) == EventResult::Applied);
    CHECK(controller.progress(generation, {Stage::Download, 1, 1}) == EventResult::Applied);
    CHECK(controller.progress(generation, {Stage::VerifyArtifact, 1, 1}) == EventResult::Applied);
    const auto handoff = validV2Handoff(allowed[0], now);
    CHECK(controller.artifactOffered(generation, handoff) == EventResult::Applied);
    CHECK(controller.readyConsumed(generation, handoff.nonce,
        {generation, handoff.nonce, handoff.pipePairId, 77}) == EventResult::Applied);
    CHECK(controller.runtimeResult(generation, handoff.nonce, true) == EventResult::Applied);
    CHECK(controller.hostOutcome() == HostOutcome::MotchiReady);
    (void)controller.poll();
    CHECK(provider.launchOutcomes == 1);
    CHECK(provider.lastOutcome == kLaunchOutcomeStarted);
    (void)controller.poll();
    CHECK(provider.launchOutcomes == 1);
}

TEST_CASE("startup V2: rejected started outcome explicitly retires the transport") {
    FakeProvider provider;
    provider.acceptOutcome = false;
    StartupController controller(provider, fakeClock, &provider);
    now = 100;
    CHECK(controller.setAuthenticationRequest(AuthenticationRequestMode::Interactive, false));
    CHECK(controller.begin());
    constexpr std::array<uint8_t, 1> stable{MOTCHI_STARTUP_CHANNEL_STABLE};
    CHECK(controller.deviceAuthenticated(controller.generation(), stable,
        AuthenticationResultMode::BrowserFlowCompleted) == EventResult::Applied);
    CHECK(controller.selectBuild(stable[0]));
    const auto generation = controller.generation();
    CHECK(controller.progress(generation, {Stage::VerifyMetadata, 0, 0}) == EventResult::Applied);
    CHECK(controller.progress(generation, {Stage::Download, 1, 1}) == EventResult::Applied);
    CHECK(controller.progress(generation, {Stage::VerifyArtifact, 1, 1}) == EventResult::Applied);
    const auto handoff = validV2Handoff(stable[0], now);
    CHECK(controller.artifactOffered(generation, handoff) == EventResult::Applied);
    CHECK(controller.readyConsumed(generation, handoff.nonce,
        {generation, handoff.nonce, handoff.pipePairId, 78}) == EventResult::Applied);
    CHECK(controller.runtimeResult(generation, handoff.nonce, true) == EventResult::Applied);
    CHECK(controller.hostOutcome() == HostOutcome::MotchiReady);
    CHECK(provider.launchOutcomes == 1);
    CHECK(provider.retiredOutcomeTransports == 1);
}

TEST_CASE("startup V2: launch outcomes are distinct and single use") {
    constexpr std::array<uint8_t, 1> stable{MOTCHI_STARTUP_CHANNEL_STABLE};

    FakeProvider abandonedProvider;
    StartupController abandoned(abandonedProvider, fakeClock, &abandonedProvider);
    now = 500;
    CHECK(abandoned.setAuthenticationRequest(AuthenticationRequestMode::Interactive, false));
    CHECK(abandoned.begin());
    CHECK(abandoned.deviceAuthenticated(abandoned.generation(), stable,
        AuthenticationResultMode::BrowserFlowCompleted) == EventResult::Applied);
    CHECK(abandoned.selectBuild(stable[0]));
    const uint32_t abandonedGeneration = abandoned.generation();
    CHECK(abandoned.progress(abandonedGeneration, {Stage::VerifyMetadata, 0, 0}) == EventResult::Applied);
    CHECK(abandoned.progress(abandonedGeneration, {Stage::Download, 1, 1}) == EventResult::Applied);
    CHECK(abandoned.progress(abandonedGeneration, {Stage::VerifyArtifact, 1, 1}) == EventResult::Applied);
    const auto abandonedHandoff = validV2Handoff(stable[0], now);
    CHECK(abandoned.artifactOffered(abandonedGeneration, abandonedHandoff) == EventResult::Applied);
    CHECK(abandoned.readyConsumed(abandonedGeneration, abandonedHandoff.nonce,
        {abandonedGeneration, abandonedHandoff.nonce, abandonedHandoff.pipePairId, 91}) == EventResult::Applied);
    now = 500 + kOverallStartupDeadlineMs;
    CHECK(abandoned.hostOutcome() == HostOutcome::ContinueWithoutMotchi);
    CHECK(abandonedProvider.launchOutcomes == 1);
    CHECK(abandonedProvider.lastOutcome == kLaunchOutcomeAbandoned);
    CHECK(abandoned.hostOutcome() == HostOutcome::ContinueWithoutMotchi);
    CHECK(abandonedProvider.launchOutcomes == 1);

    FakeProvider failedProvider;
    StartupController failed(failedProvider, fakeClock, &failedProvider);
    now = 600;
    CHECK(failed.setAuthenticationRequest(AuthenticationRequestMode::Interactive, false));
    CHECK(failed.begin());
    CHECK(failed.deviceAuthenticated(failed.generation(), stable,
        AuthenticationResultMode::BrowserFlowCompleted) == EventResult::Applied);
    CHECK(failed.selectBuild(stable[0]));
    const uint32_t failedGeneration = failed.generation();
    CHECK(failed.progress(failedGeneration, {Stage::VerifyMetadata, 0, 0}) == EventResult::Applied);
    CHECK(failed.progress(failedGeneration, {Stage::Download, 1, 1}) == EventResult::Applied);
    CHECK(failed.progress(failedGeneration, {Stage::VerifyArtifact, 1, 1}) == EventResult::Applied);
    const auto failedHandoff = validV2Handoff(stable[0], now, 2);
    CHECK(failed.artifactOffered(failedGeneration, failedHandoff) == EventResult::Applied);
    CHECK(failed.readyConsumed(failedGeneration, failedHandoff.nonce,
        {failedGeneration, failedHandoff.nonce, failedHandoff.pipePairId, 92}) == EventResult::Applied);
    CHECK(failed.runtimeResult(failedGeneration, failedHandoff.nonce, false) == EventResult::Applied);
    CHECK(failedProvider.launchOutcomes == 1);
    CHECK(failedProvider.lastOutcome == kLaunchOutcomeFailed);
    CHECK(failed.runtimeResult(failedGeneration, failedHandoff.nonce, false) == EventResult::Late);
    CHECK(failedProvider.launchOutcomes == 1);
}

TEST_CASE("startup: a pipe fault after committed Ready cannot retire the accepted runtime") {
    FakeProvider provider;
    StartupController controller(provider, fakeClock, &provider);
    now = 900;
    CHECK(controller.begin());
    constexpr std::array<uint8_t, 1> stable{MOTCHI_STARTUP_CHANNEL_STABLE};
    CHECK(authenticate(controller, stable) == EventResult::Applied);
    CHECK(controller.selectBuild(stable[0]));
    const uint32_t generation = controller.generation();
    CHECK(controller.progress(generation, {Stage::VerifyMetadata, 0, 0}) == EventResult::Applied);
    CHECK(controller.progress(generation, {Stage::Download, 1, 1}) == EventResult::Applied);
    CHECK(controller.progress(generation, {Stage::VerifyArtifact, 1, 1}) == EventResult::Applied);
    const auto handoff = validHandoff(stable[0]);
    CHECK(controller.artifactVerified(generation, handoff) == EventResult::Applied);
    CHECK(controller.runtimeResult(generation, handoff.nonce, true) == EventResult::Applied);
    CHECK(controller.hostOutcome() == HostOutcome::MotchiReady);
    controller.protocolViolation();
    (void)controller.poll();
    CHECK(controller.outcome() == HostOutcome::MotchiReady);
    CHECK(controller.view() == View::Terminal);
    CHECK(controller.cancellation()->requestedGeneration() == 0);
}

TEST_CASE("startup: a V1-only provider starts through its beginAuthentication entry point") {
    V1OnlyProvider provider;
    StartupController controller(provider, fakeClock);
    now = 0;
    CHECK(controller.begin());
    CHECK(controller.view() == View::Authenticating);
}

TEST_CASE("startup: V2 authentication never downgrades to the V1 entry point") {
    DowngradeProbe provider;
    StartupController controller(provider, fakeClock, &provider);
    now = 0;
    CHECK(controller.setAuthenticationRequest(AuthenticationRequestMode::Interactive, false));
    CHECK(!controller.begin());
    CHECK(!provider.beginCalled);
}

TEST_CASE("startup: Exit supersedes provisional Ready before the host fence") {
    FakeProvider provider;
    StartupController controller(provider, fakeClock, &provider);
    now = 0;
    CHECK(controller.begin());
    constexpr std::array<uint8_t, 1> allowed{MOTCHI_STARTUP_CHANNEL_STABLE};
    CHECK(authenticate(controller, allowed) == EventResult::Applied);
    CHECK(controller.selectBuild(allowed[0]));
    const auto generation = controller.generation();
    CHECK(controller.progress(generation, {Stage::VerifyMetadata, 0, 0}) == EventResult::Applied);
    CHECK(controller.progress(generation, {Stage::Download, 1, 1}) == EventResult::Applied);
    CHECK(controller.progress(generation, {Stage::VerifyArtifact, 1, 1}) == EventResult::Applied);
    const auto handoff = validHandoff(allowed[0]);
    CHECK(controller.artifactVerified(generation, handoff) == EventResult::Applied);
    CHECK(controller.runtimeResult(generation, handoff.nonce, true) == EventResult::Applied);
    // Pause the arbiter after it reads the provisional Ready candidate. Exit must be
    // serialized before publication, and the arbiter must observe Abort after resampling.
    {
        std::lock_guard lock(clockMutex);
        now = 1;
        pauseClockSample = true;
        clockSampled = false;
        releaseClockSample = false;
    }
    HostOutcome arbitrated = HostOutcome::Pending;
    std::thread arbiter([&] { arbitrated = controller.hostOutcome(); });
    {
        std::unique_lock lock(clockMutex);
        clockCv.wait_for(lock, std::chrono::seconds(2), [] { return clockSampled; });
    }
    CHECK(controller.exit());
    CHECK(controller.outcome() == HostOutcome::Pending);
    {
        std::lock_guard lock(clockMutex);
        releaseClockSample = true;
    }
    clockCv.notify_all();
    arbiter.join();
    CHECK(arbitrated == HostOutcome::AbortMinecraftStartup);
    (void)controller.poll();
    CHECK(controller.outcome() == HostOutcome::AbortMinecraftStartup);
    CHECK(controller.cancellation()->requestedGeneration() == generation);
}

TEST_CASE("startup V2: a duplicate consume ACK in the readiness batch fences Ready") {
    HWND window = CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, 1, 1,
                                  nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    CHECK(window != nullptr);
    StartupEventQueue events;
    CHECK(events.attach(window));
    FakeProvider provider;
    StartupController controller(provider, fakeClock, &provider);
    now = 100;
    CHECK(controller.setAuthenticationRequest(AuthenticationRequestMode::Interactive, false));
    CHECK(controller.begin());
    constexpr std::array<uint8_t, 1> stable{MOTCHI_STARTUP_CHANNEL_STABLE};
    CHECK(controller.deviceAuthenticated(controller.generation(), stable,
        AuthenticationResultMode::BrowserFlowCompleted) == EventResult::Applied);
    CHECK(controller.selectBuild(stable[0]));
    const auto generation = controller.generation();
    events.setGenerationFloor(generation);
    CHECK(controller.progress(generation, {Stage::VerifyMetadata, 0, 0}) == EventResult::Applied);
    CHECK(controller.progress(generation, {Stage::Download, 1, 1}) == EventResult::Applied);
    CHECK(controller.progress(generation, {Stage::VerifyArtifact, 1, 1}) == EventResult::Applied);
    const auto handoff = validV2Handoff(stable[0], now, 81);
    CHECK(controller.artifactOffered(generation, handoff) == EventResult::Applied);
    ProviderEvent ack;
    ack.kind = EventKind::ReadyConsumed;
    ack.generation = generation;
    ack.nonce = handoff.nonce;
    ack.custody = {generation, handoff.nonce, handoff.pipePairId, 17};
    CHECK(events.post(ack));
    CHECK(events.postRuntimeResult(generation, handoff.nonce, true));
    CHECK(events.post(ack));  // duplicate ACK in the same batch
    CHECK(events.drain(controller) == 3);
    CHECK(controller.hostOutcome() == HostOutcome::Pending);
    (void)controller.poll();
    CHECK(controller.outcome() == HostOutcome::Pending);
    CHECK(controller.view() == View::Cancelling);
    CHECK(controller.currentError().code == MOTCHI_STARTUP_ERR_PROTOCOL_VIOLATION);
    CHECK(controller.cancellation()->requestedGeneration() == generation);
    CHECK(provider.launchOutcomes == 0);
    events.detach();
    DestroyWindow(window);
}

TEST_CASE("startup V2: a later dispatch fault invalidates a paused Ready claim") {
    HWND window = CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, 1, 1,
                                  nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    CHECK(window != nullptr);
    StartupEventQueue events;
    CHECK(events.attach(window));
    FakeProvider provider;
    StartupController controller(provider, fakeClock, &provider);
    now = 100;
    CHECK(controller.setAuthenticationRequest(AuthenticationRequestMode::Interactive, false));
    CHECK(controller.begin());
    constexpr std::array<uint8_t, 1> stable{MOTCHI_STARTUP_CHANNEL_STABLE};
    CHECK(controller.deviceAuthenticated(controller.generation(), stable,
        AuthenticationResultMode::BrowserFlowCompleted) == EventResult::Applied);
    CHECK(controller.selectBuild(stable[0]));
    const auto generation = controller.generation();
    CHECK(controller.progress(generation, {Stage::VerifyMetadata, 0, 0}) == EventResult::Applied);
    CHECK(controller.progress(generation, {Stage::Download, 1, 1}) == EventResult::Applied);
    CHECK(controller.progress(generation, {Stage::VerifyArtifact, 1, 1}) == EventResult::Applied);
    const auto handoff = validV2Handoff(stable[0], now, 82);
    CHECK(controller.artifactOffered(generation, handoff) == EventResult::Applied);
    events.setGenerationFloor(generation);
    ProviderEvent ack;
    ack.kind = EventKind::ReadyConsumed;
    ack.generation = generation;
    ack.nonce = handoff.nonce;
    ack.custody = {generation, handoff.nonce, handoff.pipePairId, 17};
    CHECK(events.post(ack));
    CHECK(events.drain(controller) == 1);
    CHECK(controller.view() == View::Starting);
    CHECK(controller.runtimeResult(generation, handoff.nonce, true) == EventResult::Applied);
    // A future-generation message in a later mailbox dispatch faults while Ready is provisional.
    ProviderEvent future;
    future.kind = EventKind::Progress;
    future.generation = generation + 1;
    future.progress = {Stage::Download, 1, 2};
    CHECK(events.post(future));
    {
        std::lock_guard lock(clockMutex);
        pauseClockSample = true;
        clockSampled = false;
        releaseClockSample = false;
    }
    HostOutcome arbiterOutcome = HostOutcome::Pending;
    std::thread arbiter([&] { arbiterOutcome = controller.hostOutcome(); });
    {
        std::unique_lock lock(clockMutex);
        CHECK(clockCv.wait_for(lock, std::chrono::seconds(2), [] { return clockSampled; }));
    }
    std::mutex dispatchMutex;
    std::condition_variable dispatchCv;
    bool dispatchStarted = false;
    size_t dispatchCount = 0;
    std::thread faultDispatch([&] {
        {
            std::lock_guard lock(dispatchMutex);
            dispatchStarted = true;
        }
        dispatchCv.notify_one();
        dispatchCount = events.drain(controller);
    });
    bool dispatchAcknowledged = false;
    {
        std::unique_lock lock(dispatchMutex);
        dispatchAcknowledged = dispatchCv.wait_for(lock, std::chrono::seconds(2), [&] { return dispatchStarted; });
    }
    CHECK(dispatchAcknowledged);
    {
        std::lock_guard lock(clockMutex);
        releaseClockSample = true;
    }
    clockCv.notify_all();
    arbiter.join();
    faultDispatch.join();
    CHECK(dispatchCount == 1);
    CHECK(arbiterOutcome == HostOutcome::Pending);
    CHECK(controller.hostOutcome() == HostOutcome::Pending);
    CHECK(controller.outcome() == HostOutcome::Pending);
    CHECK(controller.view() == View::Cancelling);
    CHECK(controller.currentError().code == MOTCHI_STARTUP_ERR_PROTOCOL_VIOLATION);
    CHECK(controller.cancellation()->requestedGeneration() == generation);
    CHECK(provider.launchOutcomes == 0);
    events.detach();
    DestroyWindow(window);
}

TEST_CASE("startup V2: retirement proofs keep an immutable exact generation and receipt time") {
    auto cancellation = std::make_shared<Cancellation>();
    cancellation->requestRetirement(7);
    cancellation->recordHostRetirement(7, 9);
    cancellation->recordHostRetirement(6, 1); // stale proof must not replace generation 7
    CHECK(cancellation->hostRetiredBefore(7, 10));
    CHECK(!cancellation->hostRetiredBefore(7, 9));
    cancellation->recordHelperRetirement(7, 11);
    cancellation->recordHelperRetirement(7, 2); // duplicate must not rewrite its timestamp
    CHECK(!cancellation->helperRetiredBefore(7, 11));
    cancellation->requestRetirement(8);
    cancellation->recordHostRetirement(8, 20);
    cancellation->recordHelperRetirement(7, 1); // prior generation is not proof for 8
    CHECK(!cancellation->retiredByHost(7));
    CHECK(!cancellation->hostRetiredBefore(8, 20));
    CHECK(!cancellation->helperRetiredBefore(8, 30));
}

TEST_CASE("startup V2: a late host retirement preserves the original 302 cause and unlocks Retry") {
    FakeProvider provider;
    StartupController controller(provider, fakeClock, &provider);
    now = 0;
    CHECK(controller.setAuthenticationRequest(AuthenticationRequestMode::Remembered, false));
    CHECK(controller.begin());
    constexpr std::array<uint8_t, 1> beta{MOTCHI_STARTUP_CHANNEL_BETA};
    CHECK(controller.deviceAuthenticated(controller.generation(), beta,
        AuthenticationResultMode::ExistingDeviceSession) == EventResult::Applied);
    CHECK(controller.selectBuild(beta[0]));
    const auto failed = controller.generation();
    CHECK(controller.failed(failed, {MOTCHI_STARTUP_V2_ERR_SESSION_EXPIRED, true, Stage::Download}) ==
          EventResult::Applied);
    // A timely helper ACK arrives while the host is still retiring.
    CHECK(controller.cancelled(failed) == EventResult::Applied);
    CHECK(controller.view() == View::Cancelling);
    // The host retires only after the bounded cleanup window has expired.
    now = kCleanupDeadlineMs;
    (void)controller.poll();
    CHECK(controller.currentError().code == MOTCHI_STARTUP_V2_ERR_SESSION_EXPIRED);
    CHECK(!controller.retryAvailable());
    // Late retirement lifts the quarantine (Retry is not permanently disabled) and a fresh
    // authenticated pair is admitted.
    controller.cancellation()->recordHostRetirement(failed);
    CHECK(controller.retryAvailable());
    CHECK(controller.retry());
    CHECK(controller.generation() == failed + 1);
    CHECK(provider.authMode == AuthenticationRequestMode::Remembered);
}

TEST_CASE("startup V2: an early retryable auth failure waits for pair retirement") {
    FakeProvider provider;
    StartupController controller(provider, fakeClock, &provider);
    now = 0;
    CHECK(controller.setAuthenticationRequest(AuthenticationRequestMode::Interactive, false));
    CHECK(controller.begin());
    const uint32_t failed = controller.generation();
    CHECK(controller.failed(failed, {MOTCHI_STARTUP_ERR_NETWORK_UNREACHABLE, true, Stage::None}) ==
          EventResult::Applied);
    CHECK(controller.awaitingCleanup());
    CHECK(!controller.retryAvailable());
    CHECK(!controller.retry());
    CHECK(controller.cancelled(failed) == EventResult::Applied);
    controller.cancellation()->recordHostRetirement(failed);
    (void)controller.poll();
    CHECK(controller.view() == View::Error);
    CHECK(controller.retryAvailable());
    CHECK(controller.retry());
    CHECK(controller.generation() == failed + 1);
}

TEST_CASE("startup V2: helper cancellation before UI polling is adopted for the fenced generation") {
    FakeProvider provider;
    StartupController controller(provider, fakeClock, &provider);
    now = 0;
    CHECK(controller.setAuthenticationRequest(AuthenticationRequestMode::Interactive, false));
    CHECK(controller.begin());
    const uint32_t generation = controller.generation();
    CHECK(controller.exit());
    CHECK(controller.hostOutcome() == HostOutcome::AbortMinecraftStartup);
    // The host can publish CANCEL before the UI thread processes its outcome.
    CHECK(controller.cancelled(generation) == EventResult::Applied);
    CHECK(controller.awaitingCleanup());
    controller.cancellation()->recordHostRetirement(generation);
    (void)controller.poll();
    CHECK(!controller.awaitingCleanup());
    CHECK(controller.view() == View::Terminal);
}

TEST_CASE("startup V2: EOF retirement recorded before the failure remains bound to its attempt") {
    FakeProvider provider;
    StartupController controller(provider, fakeClock, &provider);
    now = 0;
    CHECK(controller.setAuthenticationRequest(AuthenticationRequestMode::Interactive, false));
    CHECK(controller.begin());
    const uint32_t generation = controller.generation();
    // The adapter can observe EOF and full host retirement before the failure frame reaches UI.
    controller.cancellation()->recordHelperRetirement(generation, 1);
    controller.cancellation()->recordHostRetirement(generation, 2);
    CHECK(controller.failed(generation, {MOTCHI_STARTUP_ERR_NETWORK_UNREACHABLE, true, Stage::None}) ==
          EventResult::Applied);
    (void)controller.poll();
    CHECK(controller.view() == View::Error);
    CHECK(!controller.awaitingCleanup());
    CHECK(controller.retry());
    CHECK(controller.generation() == generation + 1);
}

TEST_CASE("startup V2: proven local helper retirement after EOF admits Retry without a wire ACK") {
    FakeProvider provider;
    StartupController controller(provider, fakeClock, &provider);
    now = 0;
    CHECK(controller.setAuthenticationRequest(AuthenticationRequestMode::Interactive, false));
    CHECK(controller.begin());
    constexpr std::array<uint8_t, 1> beta{MOTCHI_STARTUP_CHANNEL_BETA};
    CHECK(controller.deviceAuthenticated(controller.generation(), beta,
        AuthenticationResultMode::BrowserFlowCompleted) == EventResult::Applied);
    CHECK(controller.selectBuild(beta[0]));
    const auto failed = controller.generation();
    CHECK(controller.failed(failed, {MOTCHI_STARTUP_V2_ERR_SESSION_EXPIRED, true, Stage::Download}) ==
          EventResult::Applied);
    // The transport closed (EOF): no wire CANCELLED arrives, but both owners prove local retirement.
    controller.cancellation()->recordHelperRetirement(failed);
    controller.cancellation()->recordHostRetirement(failed);
    (void)controller.poll();
    CHECK(controller.view() == View::Error);
    CHECK(controller.retry());
    CHECK(controller.generation() == failed + 1);
}

TEST_CASE("startup V2: an ordinary consume failure fences work before Retry") {
    FakeProvider provider;
    StartupController controller(provider, fakeClock, &provider);
    now = 100;
    CHECK(controller.setAuthenticationRequest(AuthenticationRequestMode::Interactive, false));
    CHECK(controller.begin());
    constexpr std::array<uint8_t, 1> stable{MOTCHI_STARTUP_CHANNEL_STABLE};
    CHECK(controller.deviceAuthenticated(controller.generation(), stable,
        AuthenticationResultMode::BrowserFlowCompleted) == EventResult::Applied);
    CHECK(controller.selectBuild(stable[0]));
    const auto generation = controller.generation();
    CHECK(controller.progress(generation, {Stage::VerifyMetadata, 0, 0}) == EventResult::Applied);
    CHECK(controller.progress(generation, {Stage::Download, 1, 1}) == EventResult::Applied);
    CHECK(controller.progress(generation, {Stage::VerifyArtifact, 1, 1}) == EventResult::Applied);
    const auto handoff = validV2Handoff(stable[0], now, 82);
    CHECK(controller.artifactOffered(generation, handoff) == EventResult::Applied);
    CHECK(controller.view() == View::ConsumePending);
    // An ordinary service failure during consume must fence and require retirement before Retry.
    CHECK(controller.failed(generation, {MOTCHI_STARTUP_V2_ERR_SERVICE_UNAVAILABLE, true, Stage::None}) ==
          EventResult::Applied);
    CHECK(controller.view() == View::Cancelling);
    CHECK(controller.cancellation()->requestedGeneration() == generation);
    CHECK(!controller.retry());
    controller.cancellation()->recordHelperRetirement(generation);
    controller.cancellation()->recordHostRetirement(generation);
    (void)controller.poll();
    CHECK(controller.retry());
    CHECK(controller.generation() == generation + 1);
}

TEST_CASE("startup: a wrong-mode auth result does not advance the floor past the pending cleanup ACK") {
    HWND window = CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, 1, 1,
                                  nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    CHECK(window != nullptr);
    StartupEventQueue events;
    CHECK(events.attach(window));
    now = 0;
    FakeProvider provider;
    StartupController controller(provider, fakeClock, &provider);
    controller.bindEventQueue(&events);
    CHECK(controller.setAuthenticationRequest(AuthenticationRequestMode::Remembered, false));
    CHECK(controller.begin());
    const auto generation = controller.generation();
    events.setGenerationFloor(generation);
    // A wrong-mode device auth result is rejected and fences cleanup for the generation.
    ProviderEvent wrong;
    wrong.kind = EventKind::DeviceAuthenticated;
    wrong.generation = generation;
    wrong.channels[0] = MOTCHI_STARTUP_CHANNEL_STABLE;
    wrong.channelCount = 1;
    wrong.authenticationMode = AuthenticationResultMode::BrowserFlowCompleted;  // wrong for Remembered
    CHECK(events.post(wrong));
    CHECK(events.drain(controller) == 1);
    CHECK(controller.view() == View::Cancelling);
    // The matching CANCELLED for the fenced generation must still be admitted, not dropped as stale.
    ProviderEvent ack;
    ack.kind = EventKind::Cancelled;
    ack.generation = generation;
    CHECK(events.post(ack));
    CHECK(events.drain(controller) == 1);
    CHECK(controller.cancellation()->helperRetired(generation));
    events.detach();
    DestroyWindow(window);
}

MOTCHI_TEST_MAIN()
