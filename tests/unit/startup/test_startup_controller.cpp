#include <array>
#include <algorithm>
#include <thread>
#include <vector>
#include <condition_variable>
#include <mutex>
#include <chrono>
#include <future>
#include <fstream>
#include <type_traits>

#include "motchi/startup/controller.h"
#include "motchi/startup/pipe_v2_reader.h"
#include "../model/motchi_test.h"
#include "pipe_v2_fixture.h"

using namespace motchi::startup;
using namespace startup_test;

static_assert(std::is_trivially_copyable_v<Error>);
static_assert(std::is_trivially_copyable_v<ProviderEvent>);

namespace {
std::atomic<uint64_t> now{0};
std::mutex clockMutex;
std::condition_variable clockCv;
bool pauseClockSample = false;
bool clockSampled = false;
bool releaseClockSample = false;
int pauseClockCallNumber = 0;
int clockCallsSinceReset = 0;
thread_local unsigned* observedClockSamples = nullptr;
thread_local int pauseThisThreadOnSample = 0;
uint64_t fakeClock() noexcept {
    std::unique_lock lock(clockMutex);
    const auto sample = now.load();
    if (observedClockSamples) ++*observedClockSamples;
    const bool pauseThread = pauseThisThreadOnSample > 0 && --pauseThisThreadOnSample == 0;
    if (pauseThread ||
        (pauseClockSample && (pauseClockCallNumber == 0 || ++clockCallsSinceReset >= pauseClockCallNumber))) {
        pauseClockSample = false;
        clockSampled = true;
        clockCv.notify_all();
        (void)clockCv.wait_for(lock, std::chrono::seconds(2), [] { return releaseClockSample; });
    }
    return sample;
}

bool waitUntil(auto predicate, std::chrono::milliseconds timeout = std::chrono::seconds(2)) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    do {
        if (predicate()) return true;
        std::this_thread::yield();
    } while (std::chrono::steady_clock::now() < deadline);
    return false;
}

struct CountingPipe {
    explicit CountingPipe(const char* file) : input(std::string(MOTCHI_STARTUP_FIXTURES "/") + file, std::ios::binary) {}
    std::ifstream input;
    size_t payloadReads = 0;
    bool headerRead = false;

    PipeV2Reader::Result read(PipeV2Reader& reader) {
        headerRead = false;
        return reader.read([](void* context, std::span<uint8_t> bytes) noexcept {
            auto& pipe = *static_cast<CountingPipe*>(context);
            if (pipe.headerRead) ++pipe.payloadReads;
            pipe.headerRead = true;
            return static_cast<bool>(pipe.input.read(reinterpret_cast<char*>(bytes.data()),
                                                     static_cast<std::streamsize>(bytes.size())));
        }, this);
    }
};

struct FakeProvider final : Provider, VerifiedLaunchAdapter {
    size_t launches = 0;
    size_t consumes = 0;
    VerifiedHandoff consumedHandoff{};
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
    std::mutex consumeMutex;
    std::condition_variable consumeCv;
    bool blockConsume = false;
    bool consumeEntered = false;
    bool releaseConsume = false;
    bool enqueueConsumeReady(uint32_t, const VerifiedHandoff& handoff, uint64_t expiration) noexcept override {
        ++consumes;
        consumedHandoff = handoff;
        launchDeadline = expiration;
        std::unique_lock lock(consumeMutex);
        if (blockConsume) {
            consumeEntered = true;
            consumeCv.notify_all();
            (void)consumeCv.wait_for(lock, std::chrono::seconds(2), [this] { return releaseConsume; });
        }
        return accept;
    }
    bool executeVerifiedLaunch(uint32_t generation, const VerifiedHandoff& handoff, uint64_t expiration,
                               const Cancellation&) noexcept override {
        return enqueueVerifiedLaunch(generation, handoff, expiration);
    }
    unsigned launchOutcomes = 0;
    unsigned retiredOutcomeTransports = 0;
    uint8_t lastOutcome = 0;
    bool acceptOutcome = true;
    std::mutex outcomeMutex;
    std::condition_variable outcomeCv;
    bool blockOutcomeDelivery = false;
    bool blockOutcomeRejection = false;
    bool outcomeDeliveryEntered = false;
    bool releaseOutcomeDelivery = false;
    void pauseOutcomeCallback(bool shouldBlock) noexcept {
        std::unique_lock lock(outcomeMutex);
        if (shouldBlock) {
            outcomeDeliveryEntered = true;
            outcomeCv.notify_all();
            (void)outcomeCv.wait_for(lock, std::chrono::seconds(2), [this] { return releaseOutcomeDelivery; });
        }
    }
    bool enqueueLaunchOutcome(uint32_t, uint8_t outcome) noexcept override {
        ++launchOutcomes;
        lastOutcome = outcome;
        pauseOutcomeCallback(blockOutcomeDelivery);
        return acceptOutcome;
    }
    void retireTransportAfterOutcomeRejection(uint32_t) noexcept override {
        ++retiredOutcomeTransports;
        pauseOutcomeCallback(blockOutcomeRejection);
    }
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
    std::optional<AuthenticatedPipePair> suppliedPair;
    AuthenticatedPipePair submittedPair;
    const StartupController* inspectPairOnSubmit = nullptr;
    uint64_t boundPairOnSubmit = 0;
    bool pairPending = false;
    std::optional<AuthenticatedPipePair> authenticatedPair(uint64_t previous) noexcept override {
        if (pairPending) return std::nullopt;
        return suppliedPair.value_or(AuthenticatedPipePair{previous + 1, MOTCHI_SP_V2_MAJOR, 1, 1});
    }
    bool authenticateDevice(uint32_t generation, AuthenticatedPipePair pair, AuthenticationRequestMode mode,
                            bool rememberMe) noexcept override {
        submittedPair = pair;
        if (inspectPairOnSubmit) boundPairOnSubmit = inspectPairOnSubmit->pipePairId();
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

bool dispatchFixtureConsume(VerifiedLaunchAdapter& adapter) {
    StartupEventQueue unused;
    return adapter.dispatchConsumeReady(unused);
}

constexpr std::array<uint8_t, 8> kHelloAck{};
constexpr std::array<uint8_t, 3> kOneGrant{MOTCHI_STARTUP_V2_RESULT_BROWSER_FLOW_COMPLETED, 1,
                                           MOTCHI_STARTUP_V2_CHANNEL_STABLE};

uint32_t provisionPipe(PipeV2Reader& reader, uint32_t firstGeneration, uint8_t stages = 0) {
    CHECK(readFrame(reader, MOTCHI_SP_V2_HELLO_ACK, 1, 0, kHelloAck) == PipeV2Reader::Result::Frame);
    CHECK(reader.beginOperation(firstGeneration) == 1);
    CHECK(readFrame(reader, MOTCHI_SP_V2_DEVICE_ENTITLEMENTS, 2, 1, kOneGrant) == PipeV2Reader::Result::Frame);
    CHECK(reader.beginOperation(firstGeneration + 1) == 2);
    uint32_t sequence = 3;
    for (uint8_t i = 0; i < stages; ++i) {
        std::array<uint8_t, 4> state{static_cast<uint8_t>(MOTCHI_STARTUP_V2_STATE_VERIFY_METADATA + i)};
        CHECK(readFrame(reader, MOTCHI_SP_V2_STATE, sequence++, 2, state) == PipeV2Reader::Result::Frame);
    }
    return sequence;
}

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

VerifiedHandoff validV2Handoff(const StartupController& controller, uint8_t channel, uint64_t published,
                               uint8_t nonce = 1) {
    auto handoff = validHandoff(channel, nonce);
    handoff.size = 200;
    handoff.digest.fill(0x23);
    handoff.nonce.fill(0x45);
    handoff.nonce[0] = nonce;
    handoff.receivedMs = published;
    handoff.validForMs = 5'000;
    handoff.signedExpiryUnixMs = 1'796'070'000'000ULL;
    handoff.publishedMs = published;
    handoff.pipePairId = controller.pipePairId();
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

VerifiedHandoff admitV2Launch(StartupController& controller, VerifiedLaunchAdapter& provider) {
    constexpr uint8_t stable = MOTCHI_STARTUP_CHANNEL_STABLE;
    CHECK(controller.setAuthenticationRequest(AuthenticationRequestMode::Interactive, false));
    CHECK(controller.begin());
    CHECK(controller.deviceAuthenticated(controller.generation(), std::span(&stable, 1),
        AuthenticationResultMode::BrowserFlowCompleted) == EventResult::Applied);
    CHECK(controller.selectBuild(stable));
    const uint32_t generation = controller.generation();
    CHECK(controller.progress(generation, {Stage::VerifyMetadata, 0, 0}) == EventResult::Applied);
    CHECK(controller.progress(generation, {Stage::Download, 1, 1}) == EventResult::Applied);
    CHECK(controller.progress(generation, {Stage::VerifyArtifact, 1, 1}) == EventResult::Applied);
    const auto handoff = validV2Handoff(controller, stable, now);
    CHECK(controller.artifactOffered(generation, handoff) == EventResult::Applied);
    CHECK(dispatchFixtureConsume(provider));
    CHECK(controller.readyConsumed(generation, handoff.nonce,
        {generation, handoff.nonce, handoff.pipePairId, 17}) == EventResult::Applied);
    return handoff;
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
    std::optional<AuthenticatedPipePair> authenticatedPair(uint64_t) noexcept override {
        return AuthenticatedPipePair{1, MOTCHI_SP_V2_MAJOR, 1, 1};
    }
    bool authenticateDevice(uint32_t, AuthenticatedPipePair, AuthenticationRequestMode, bool) noexcept override {
        return false;
    }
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
    const auto handoff = validV2Handoff(controller, stable[0], now, 83);
    CHECK(controller.artifactOffered(generation, handoff) == EventResult::Applied);
    CHECK(dispatchFixtureConsume(provider));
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

TEST_CASE("startup V2: only the first matching runtime result can change startup") {
    for (const bool firstReady : {false, true}) {
        FakeProvider provider;
        StartupController controller(provider, fakeClock, &provider);
        now = 100;
        const auto handoff = admitV2Launch(controller, provider);
        const auto generation = controller.generation();
        CHECK(provider.dispatchVerifiedLaunch());
        CHECK(controller.runtimeResult(generation, {}, !firstReady) == EventResult::Invalid);
        CHECK(controller.runtimeResult(generation, handoff.nonce, firstReady) == EventResult::Applied);
        CHECK(controller.outcome() == HostOutcome::Pending);
        if (firstReady) CHECK(!provider.dispatchLaunchOutcome());
        CHECK(controller.runtimeResult(generation, handoff.nonce, !firstReady) == EventResult::Late);
        CHECK(controller.cancellation()->requestedGeneration() == (firstReady ? 0u : generation));
        CHECK(controller.hostOutcome() == (firstReady ? HostOutcome::MotchiReady : HostOutcome::Pending));
        CHECK(provider.dispatchLaunchOutcome());
        CHECK(provider.lastOutcome == (firstReady ? kLaunchOutcomeStarted : kLaunchOutcomeFailed));
        CHECK(!provider.dispatchLaunchOutcome());
    }
}

TEST_CASE("startup V2: runtime failure fences cleanup before stalled adapter delivery") {
    FakeProvider provider;
    StartupController controller(provider, fakeClock, &provider);
    now = 100;
    const auto handoff = admitV2Launch(controller, provider);
    const auto generation = controller.generation();
    CHECK(provider.dispatchVerifiedLaunch());
    provider.blockOutcomeDelivery = true;
    auto failure = std::async(std::launch::async, [&] {
        return controller.runtimeResult(generation, handoff.nonce, false);
    });
    const bool dispatched = failure.wait_for(std::chrono::milliseconds(400)) == std::future_status::ready;
    CHECK(dispatched);
    CHECK(controller.cancellation()->requestedGeneration() == generation);
    std::thread delivery([&] { (void)provider.dispatchLaunchOutcome(); });
    {
        std::unique_lock lock(provider.outcomeMutex);
        CHECK(provider.outcomeCv.wait_for(lock, std::chrono::seconds(2), [&] {
            return provider.outcomeDeliveryEntered;
        }));
        provider.releaseOutcomeDelivery = true;
    }
    provider.outcomeCv.notify_all();
    delivery.join();
    CHECK(failure.get() == EventResult::Applied);
    CHECK(provider.lastOutcome == kLaunchOutcomeFailed);
    CHECK(controller.awaitingCleanup());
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

TEST_CASE("startup V2: Continue and Exit remain available while Retry awaits a replacement pair") {
    for (const bool continueStartup : {true, false}) {
        FakeProvider provider;
        StartupController controller(provider, fakeClock, &provider);
        now = 400;
        CHECK(controller.setAuthenticationRequest(AuthenticationRequestMode::Interactive, false));
        CHECK(controller.begin());
        const uint32_t generation = controller.generation();
        CHECK(controller.failed(generation,
            {MOTCHI_STARTUP_V2_ERR_NETWORK_TIMEOUT, true, Stage::None}) == EventResult::Applied);
        controller.cancellation()->recordHelperRetirement(generation, now + 1);
        controller.cancellation()->recordHostRetirement(generation, now + 1);
        (void)controller.poll();
        CHECK(controller.view() == View::Error);
        CHECK(controller.retryAvailable());

        provider.pairPending = true; // replacement helper has not exited/handshaken yet
        CHECK(controller.retry());
        CHECK(controller.view() == View::AwaitingPair);
        CHECK(controller.recoveryActionsAvailable());
        CHECK(!controller.retryAvailable()); // the two-owner Retry gate remains closed
        if (continueStartup) CHECK(controller.continueWithoutMotchi());
        else CHECK(controller.exit());
        CHECK(controller.hostOutcome() == (continueStartup ? HostOutcome::ContinueWithoutMotchi :
                                                             HostOutcome::AbortMinecraftStartup));
    }
}

TEST_CASE("startup V2: the adapter reader rejects the mixed-major golden before any payload read") {
    CountingPipe mixed("consumer-mixed-major.bin");
    PipeV2Reader reader(17);
    CHECK(mixed.read(reader) == PipeV2Reader::Result::VersionUnsupported);
    CHECK(mixed.payloadReads == 0);
    CHECK(mixed.input.tellg() == std::streampos(MOTCHI_SP_V2_HEADER_SIZE));
    CHECK(reader.receipt().id == 0);
    CHECK(reader.beginOperation(1) == 0);
    CHECK(mixed.read(reader) == PipeV2Reader::Result::Invalid);
    CHECK(mixed.payloadReads == 0);
}

TEST_CASE("startup V2: invalid provider payload bytes cannot reach the mailbox") {
    HWND window = CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, 1, 1,
                                 nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    StartupEventQueue events;
    CHECK(events.attach(window));
    FakeProvider provider;
    now = 100;
    StartupController controller(provider, fakeClock, &provider);
    CHECK(controller.setAuthenticationRequest(AuthenticationRequestMode::Interactive, false));
    CHECK(controller.begin());
    for (const auto& grants : {std::array<uint8_t, 5>{2, 1, 1, 2, 3}, {2, 3, 1, 1, 3},
                              {2, 3, 2, 1, 3}, {2, 3, 1, 2, 4}, {3, 3, 1, 2, 3}}) {
        PipeV2Reader reader(controller.pipePairId(), fakeClock);
        CHECK(readFrame(reader, MOTCHI_SP_V2_HELLO_ACK, 1, 0, kHelloAck) == PipeV2Reader::Result::Frame);
        CHECK(reader.beginOperation(controller.generation()) == 1);
        CHECK(readFrame(reader, MOTCHI_SP_V2_DEVICE_ENTITLEMENTS, 2, 1, grants) == PipeV2Reader::Result::Invalid);
        CHECK(!reader.post(events));
        CHECK(readFrame(reader, MOTCHI_SP_V2_DEVICE_ENTITLEMENTS, 3, 1, kOneGrant) == PipeV2Reader::Result::Invalid);
    }

    struct InvalidPayload {
        uint16_t type;
        uint8_t stages;
        std::vector<uint8_t> bytes;
    };
    const std::array invalid{
        InvalidPayload{MOTCHI_SP_V2_STATE, 0, {MOTCHI_STARTUP_V2_STATE_VERIFY_METADATA, 1, 0, 0}},
        InvalidPayload{MOTCHI_SP_V2_STATE, 0, {MOTCHI_STARTUP_V2_STATE_STARTING, 0, 0, 0}},
        InvalidPayload{MOTCHI_SP_V2_ERROR, 0, {0x2e, 0x01, 0, MOTCHI_STARTUP_V2_STATE_DOWNLOAD}},
        InvalidPayload{MOTCHI_SP_V2_ERROR, 0, {0x2e, 0x01, 1, MOTCHI_STARTUP_V2_STATE_READY}},
        InvalidPayload{MOTCHI_SP_V2_ERROR, 0, {0x2e, 0x01, 1, MOTCHI_STARTUP_V2_STATE_DOWNLOAD, 1}},
        InvalidPayload{MOTCHI_SP_V2_ERROR, 0, {0xff, 0xff, 0, MOTCHI_STARTUP_V2_STATE_DOWNLOAD}},
        InvalidPayload{MOTCHI_SP_V2_PROGRESS, 1, {MOTCHI_STARTUP_V2_STATE_VERIFY_METADATA, 1}},
        InvalidPayload{MOTCHI_SP_V2_PROGRESS, 1, {MOTCHI_STARTUP_V2_STATE_VERIFY_METADATA, 0, 0, 0, 0, 0, 0, 0,
            2, 0, 0, 0, 0, 0, 0, 0, 1}},
        InvalidPayload{MOTCHI_SP_V2_READY_CONSUMED, 3, {}},
    };
    for (auto payload : invalid) {
        PipeV2Reader reader(controller.pipePairId(), fakeClock);
        const auto seq = provisionPipe(reader, controller.generation(), payload.stages);
        if (payload.type == MOTCHI_SP_V2_ERROR || payload.type == MOTCHI_SP_V2_PROGRESS) payload.bytes.resize(24);
        if (payload.type == MOTCHI_SP_V2_READY_CONSUMED) payload.bytes.resize(16);
        CHECK(readFrame(reader, payload.type, seq, 2, payload.bytes) == PipeV2Reader::Result::Invalid);
        CHECK(!reader.post(events));
    }

    CountingPipe golden("consumer-session.bin");
    constexpr auto offerOffset = 6 * MOTCHI_SP_V2_HEADER_SIZE + MOTCHI_SP_V2_PAYLOAD_HELLO_ACK +
                                 MOTCHI_SP_V2_PAYLOAD_DEVICE_ENTITLEMENTS_MAX + 3 * MOTCHI_SP_V2_PAYLOAD_STATE;
    std::array<uint8_t, MOTCHI_SP_V2_PAYLOAD_ARTIFACT_READY> wireOffer{};
    golden.input.seekg(offerOffset);
    CHECK(static_cast<bool>(golden.input.read(reinterpret_cast<char*>(wireOffer.data()), wireOffer.size())));
    struct ByteChange { size_t offset; uint8_t value; };
    for (const auto [offset, value] : std::array<ByteChange, 6>{{
        {0, 2}, {4, 4}, {5, 1}, {68, 1}, {MOTCHI_SP_V2_OFFER_OFFSET_PUBLISHED_MS, 101},
        {MOTCHI_SP_V2_OFFER_OFFSET_TTL_MS + 2, 1},
    }}) {
        PipeV2Reader reader(controller.pipePairId(), fakeClock);
        const auto seq = provisionPipe(reader, controller.generation(), 3);
        auto corrupted = wireOffer;
        corrupted[offset] = value;
        CHECK(readFrame(reader, MOTCHI_SP_V2_ARTIFACT_READY, seq, 2, corrupted) == PipeV2Reader::Result::Invalid);
        CHECK(!reader.post(events));
    }
    CHECK(events.drain(controller) == 0);
    CHECK(controller.view() == View::Authenticating);
    events.detach();
    DestroyWindow(window);
}

TEST_CASE("startup V2: STATE transitions cannot be skipped, duplicated, or implied by PROGRESS") {
    constexpr std::array<uint8_t, 4> download{MOTCHI_STARTUP_V2_STATE_DOWNLOAD};
    constexpr std::array<uint8_t, 4> metadata{MOTCHI_STARTUP_V2_STATE_VERIFY_METADATA};
    constexpr std::array<uint8_t, 24> progress{MOTCHI_STARTUP_V2_STATE_VERIFY_METADATA};
    PipeV2Reader skipped(17, fakeClock);
    CHECK(readFrame(skipped, MOTCHI_SP_V2_STATE, provisionPipe(skipped, 1), 2, download) == PipeV2Reader::Result::Invalid);
    PipeV2Reader duplicated(18, fakeClock);
    CHECK(readFrame(duplicated, MOTCHI_SP_V2_STATE, provisionPipe(duplicated, 1, 1), 2, metadata) ==
        PipeV2Reader::Result::Invalid);
    PipeV2Reader missing(19, fakeClock);
    CHECK(readFrame(missing, MOTCHI_SP_V2_PROGRESS, provisionPipe(missing, 1), 2, progress) == PipeV2Reader::Result::Invalid);
}

TEST_CASE("startup V2: the pair owner bounds combined traffic per generation including stale frames") {
    FakeProvider provider;
    now = 100;
    StartupController controller(provider, fakeClock, &provider);
    CHECK(controller.setAuthenticationRequest(AuthenticationRequestMode::Interactive, false));
    CHECK(controller.begin());
    CHECK(controller.deviceAuthenticated(controller.generation(), std::span(kOneGrant).last(1),
        AuthenticationResultMode::BrowserFlowCompleted) == EventResult::Applied);
    CHECK(controller.selectBuild(kOneGrant[2]));
    const auto generation = controller.generation();
    CHECK(controller.failed(generation, {MOTCHI_STARTUP_V2_ERR_SESSION_EXPIRED, true, Stage::Download}) ==
        EventResult::Applied);
    constexpr uint32_t budget = MOTCHI_SP_V2_MAX_FRAMES_PER_GENERATION;
    constexpr std::array<uint8_t, 24> progress{MOTCHI_STARTUP_V2_STATE_VERIFY_METADATA};
    constexpr std::array<uint8_t, 24> stale{0x2e, 0x01, 1, MOTCHI_STARTUP_V2_STATE_AUTHENTICATING};
    for (const bool reserveCancel : {false, true}) {
        PipeV2Reader reader(controller.pipePairId(), fakeClock);
        auto seq = provisionPipe(reader, generation - 1, 1);
        // DEVICE_AUTH and its grants used two frames in generation 1. Its stale traffic
        // retains that counter while generation 2 has a fresh SELECT_BUILD + STATE counter.
        for (uint32_t i = 2; i < budget; ++i)
            CHECK(readFrame(reader, MOTCHI_SP_V2_ERROR, seq++, 1, stale) == PipeV2Reader::Result::Stale);
        for (uint32_t i = 2; i < budget - (reserveCancel ? 1u : 0u); ++i)
            CHECK(readFrame(reader, MOTCHI_SP_V2_PROGRESS, seq++, 2, progress) == PipeV2Reader::Result::Frame);
        unsigned writes = 0;
        CHECK(reader.sendOperationFrame(MOTCHI_SP_V2_CANCEL, generation, *controller.cancellation(),
            [](void* context, uint16_t, uint32_t, const HandoffNonce&) noexcept {
                ++*static_cast<unsigned*>(context);
                return true;
            }, &writes) == reserveCancel);
        CHECK(writes == (reserveCancel ? 1u : 0u));
        CHECK(readFrame(reader, MOTCHI_SP_V2_CANCELLED, seq, 2) == PipeV2Reader::Result::Invalid);
    }
    PipeV2Reader staleOverflow(controller.pipePairId(), fakeClock);
    auto seq = provisionPipe(staleOverflow, generation - 1);
    for (uint32_t i = 2; i < budget; ++i)
        CHECK(readFrame(staleOverflow, MOTCHI_SP_V2_ERROR, seq++, 1, stale) == PipeV2Reader::Result::Stale);
    CHECK(readFrame(staleOverflow, MOTCHI_SP_V2_ERROR, seq, 1, stale) == PipeV2Reader::Result::Invalid);
}

TEST_CASE("startup V2: a protected 302 and a pre-CANCEL frame cannot unlock Retry") {
    for (const bool sendCancel : {false, true}) {
        HWND window = CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, 1, 1,
                                     nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        StartupEventQueue events;
        CHECK(events.attach(window));
        now = 100;
        FakeProvider provider;
        StartupController controller(provider, fakeClock, &provider);
        controller.bindEventQueue(&events);
        PipeV2Reader reader(17, fakeClock);
        constexpr std::array<uint8_t, 8> hello{};
        constexpr std::array<uint8_t, 3> grants{MOTCHI_STARTUP_V2_RESULT_BROWSER_FLOW_COMPLETED, 1,
                                                MOTCHI_STARTUP_V2_CHANNEL_STABLE};
        constexpr std::array<uint8_t, 24> expired{0x2e, 0x01, 1, MOTCHI_STARTUP_V2_STATE_DOWNLOAD};
        CHECK(readFrame(reader, MOTCHI_SP_V2_HELLO_ACK, 1, 0, hello) == PipeV2Reader::Result::Frame);
        provider.suppliedPair = reader.receipt();
        CHECK(controller.setAuthenticationRequest(AuthenticationRequestMode::Interactive, false));
        CHECK(controller.begin());
        CHECK(reader.beginOperation(controller.generation()) == 1);
        CHECK(readFrame(reader, MOTCHI_SP_V2_DEVICE_ENTITLEMENTS, 2, 1, grants) == PipeV2Reader::Result::Frame);
        CHECK(reader.post(events));
        CHECK(events.drain(controller) == 1);
        CHECK(controller.selectBuild(grants[2]));
        const auto generation = controller.generation();
        CHECK(reader.beginOperation(generation) == 2);
        CHECK(readFrame(reader, MOTCHI_SP_V2_ERROR, 3, 2, expired) == PipeV2Reader::Result::Frame);
        CHECK(reader.post(events));
        if (sendCancel) {
            CHECK(events.drain(controller) == 1);
            CHECK(reader.sendOperationFrame(MOTCHI_SP_V2_CANCEL, generation, *controller.cancellation(),
                acceptWrite, nullptr));
        }
        CHECK(readFrame(reader, MOTCHI_SP_V2_CANCELLED, 4, 2) == PipeV2Reader::Result::Frame);
        CHECK(reader.post(events));
        CHECK(events.drain(controller) == (sendCancel ? 1u : 2u));
        CHECK(controller.currentError().code == MOTCHI_STARTUP_V2_ERR_SESSION_EXPIRED);
        CHECK(controller.cancellation()->acknowledged(generation) == sendCancel);
        controller.cancellation()->recordHostRetirement(generation);
        now += kCleanupDeadlineMs;
        (void)controller.poll();
        CHECK(controller.retryAvailable() == sendCancel);
        if (!sendCancel) {
            CHECK(!controller.retry());
            CHECK(readFrame(reader, MOTCHI_SP_V2_CANCELLED, 5, 2) == PipeV2Reader::Result::Invalid);
        }
        controller.bindEventQueue(nullptr);
        events.detach();
        DestroyWindow(window);
    }
}

TEST_CASE("startup V2: Retry binds a fresh authenticated pipe before submitting and fences the old reader") {
    HWND window = CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, 1, 1,
                                 nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    CHECK(window != nullptr);
    StartupEventQueue events;
    CHECK(events.attach(window));
    FakeProvider provider;
    StartupController controller(provider, fakeClock, &provider);
    provider.inspectPairOnSubmit = &controller;
    controller.bindEventQueue(&events);
    now = 100;
    CHECK(controller.setAuthenticationRequest(AuthenticationRequestMode::Interactive, false));

    CountingPipe originalStream("consumer-session.bin");
    PipeV2Reader original(17, fakeClock);
    CHECK(originalStream.read(original) == PipeV2Reader::Result::Frame);
    CHECK(originalStream.payloadReads == 1);
    const auto oldReceipt = original.receipt();
    provider.suppliedPair = oldReceipt;
    CHECK(controller.begin());
    const auto oldGeneration = controller.generation();
    CHECK(original.beginOperation(oldGeneration) == 1);
    CHECK(originalStream.read(original) == PipeV2Reader::Result::Frame);
    ProviderEvent entitlements;
    entitlements.kind = EventKind::DeviceAuthenticated;
    entitlements.authenticationMode = AuthenticationResultMode::BrowserFlowCompleted;
    entitlements.channels[0] = MOTCHI_STARTUP_CHANNEL_STABLE;
    entitlements.channelCount = 1;
    CHECK(controller.failed(oldGeneration, {MOTCHI_STARTUP_ERR_NETWORK_TIMEOUT, true, Stage::None}) ==
        EventResult::Applied);
    controller.cancellation()->recordHelperRetirement(oldGeneration);
    controller.cancellation()->recordHostRetirement(oldGeneration);
    CHECK(controller.poll() == EventResult::Applied);
    CHECK(controller.retryAvailable());

    for (const auto invalid : {AuthenticatedPipePair{}, oldReceipt, AuthenticatedPipePair{23, 1, 1, 1},
                              AuthenticatedPipePair{23, 2, 2, 1}, AuthenticatedPipePair{23, 2, 1, 2}}) {
        provider.suppliedPair = invalid;
        CHECK(!controller.retry());
        CHECK(controller.generation() == oldGeneration);
        CHECK(provider.authCalls == 1);
    }

    CountingPipe replacementStream("consumer-session.bin");
    PipeV2Reader replacement(23, fakeClock);
    CHECK(replacement.receipt().id == 0);
    CHECK(replacementStream.read(replacement) == PipeV2Reader::Result::Frame);
    provider.suppliedPair = replacement.receipt();
    CHECK(controller.retry());
    const auto newGeneration = controller.generation();
    CHECK(newGeneration == oldGeneration + 1);
    CHECK(provider.authCalls == 2);
    CHECK(provider.submittedPair.id == 23);
    CHECK(provider.boundPairOnSubmit == 23);
    CHECK(provider.submittedPair.helloSequence == 1);
    CHECK(replacement.beginOperation(newGeneration) == 1);

    CHECK(original.post(events));
    for (const auto kind : {EventKind::DeviceAuthenticated, EventKind::Failed, EventKind::Cancelled}) {
        ProviderEvent stale = entitlements;
        stale.generation = newGeneration;  // A generation match alone confers no authority.
        stale.pipePairId = oldReceipt.id;
        stale.kind = kind;
        for (size_t i = 0; i <= StartupEventQueue::kCapacity; ++i) CHECK(events.post(stale));
    }
    CHECK(events.drain(controller) == 0);
    CHECK(controller.view() == View::Authenticating);
    CHECK(!controller.cancellation()->acknowledged(newGeneration));
    CHECK(replacementStream.read(replacement) == PipeV2Reader::Result::Frame);
    CHECK(replacement.type() == MOTCHI_SP_V2_DEVICE_ENTITLEMENTS);
    CHECK(replacement.post(events));
    CHECK(events.drain(controller) == 1);
    CHECK(controller.view() == View::SelectBuild);
    constexpr std::array<uint8_t, 3> grants{MOTCHI_STARTUP_V2_CHANNEL_STABLE, MOTCHI_STARTUP_V2_CHANNEL_BETA,
                                            MOTCHI_STARTUP_V2_CHANNEL_DEV};
    CHECK(std::ranges::equal(controller.channels(), grants));
    CHECK(controller.selectBuild(MOTCHI_STARTUP_V2_CHANNEL_BETA));
    CHECK(replacement.beginOperation(controller.generation()) == 2);
    for (const auto stage : {Stage::VerifyMetadata, Stage::Download, Stage::VerifyArtifact}) {
        CHECK(replacementStream.read(replacement) == PipeV2Reader::Result::Frame);
        CHECK(replacement.type() == MOTCHI_SP_V2_STATE);
        CHECK(replacement.post(events));
        CHECK(events.drain(controller) == 1);
        CHECK(controller.currentProgress().stage == stage);
    }
    CHECK(replacementStream.read(replacement) == PipeV2Reader::Result::Frame);
    CHECK(replacement.type() == MOTCHI_SP_V2_ARTIFACT_READY);
    CHECK(replacement.post(events));
    CHECK(events.drain(controller) == 1);
    CHECK(controller.view() == View::ConsumePending);
    CHECK(provider.dispatchConsumeReady(events));
    const auto& offer = provider.consumedHandoff;
    HandoffNonce nonce;
    nonce.fill(0x45);
    std::array<uint8_t, 32> digest;
    digest.fill(0x23);
    CHECK(offer.profile == MOTCHI_STARTUP_V2_PROFILE_STANDALONE_DEV);
    CHECK(offer.channel == MOTCHI_STARTUP_V2_CHANNEL_BETA);
    CHECK(offer.size == 200);
    CHECK(offer.digest == digest);
    CHECK(offer.nonce == nonce);
    CHECK(offer.validForMs == 5000);
    CHECK(offer.signedExpiryUnixMs == 1796070000000ULL);
    CHECK(offer.signedDeadlineMs == 5100);
    CHECK(offer.publishedMs == 100);
    CHECK(offer.pipePairId == 23);
    const auto provisioning = controller.generation();
    CHECK(replacement.sendOperationFrame(MOTCHI_SP_V2_CONSUME_READY, provisioning, *controller.cancellation(),
        acceptWrite, nullptr));
    CHECK(replacementStream.read(replacement) == PipeV2Reader::Result::Frame);
    CHECK(replacement.type() == MOTCHI_SP_V2_READY_CONSUMED);
    CHECK(replacement.post(events, {provisioning, nonce, 23, 17}));
    CHECK(!replacement.post(events, {provisioning, nonce, 23, 17}));
    CHECK(events.drain(controller) == 1);
    CHECK(controller.view() == View::Starting);
    CHECK(provider.dispatchVerifiedLaunch(&events));
    CHECK(provider.launches == 1);
    CHECK(events.postRuntimeResult(provisioning, nonce, true));
    CHECK(events.drain(controller) == 1);
    CHECK(controller.outcome() == HostOutcome::MotchiReady);
    CHECK(provider.dispatchLaunchOutcome());
    CHECK(provider.lastOutcome == kLaunchOutcomeStarted);
    CHECK(replacement.sendOperationFrame(MOTCHI_SP_V2_LAUNCH_OUTCOME, provisioning, *controller.cancellation(),
        acceptWrite, nullptr));
    CHECK(replacementStream.input.peek() == std::char_traits<char>::eof());
    controller.bindEventQueue(nullptr);
    events.detach();
    DestroyWindow(window);
}

TEST_CASE("startup V2: stalled delivery or rejection cannot hold the host worker during teardown") {
    for (const bool reject : {false, true}) {
        FakeProvider provider;
        provider.acceptOutcome = !reject;
        provider.blockOutcomeDelivery = !reject;
        provider.blockOutcomeRejection = reject;
        auto controller = std::make_unique<StartupController>(provider, fakeClock, &provider, true);
        now = 300;
        CHECK(controller->setAuthenticationRequest(AuthenticationRequestMode::Interactive, false));
        CHECK(controller->begin());
        constexpr std::array<uint8_t, 1> stable{MOTCHI_STARTUP_CHANNEL_STABLE};
        CHECK(controller->deviceAuthenticated(controller->generation(), stable,
            AuthenticationResultMode::BrowserFlowCompleted) == EventResult::Applied);
        CHECK(controller->selectBuild(stable[0]));
        const uint32_t generation = controller->generation();
        const auto cancellation = controller->cancellation();
        CHECK(controller->progress(generation, {Stage::VerifyMetadata, 0, 0}) == EventResult::Applied);
        CHECK(controller->progress(generation, {Stage::Download, 1, 1}) == EventResult::Applied);
        CHECK(controller->progress(generation, {Stage::VerifyArtifact, 1, 1}) == EventResult::Applied);
        const auto handoff = validV2Handoff(*controller, stable[0], now, 84);
        CHECK(controller->artifactOffered(generation, handoff) == EventResult::Applied);
        CHECK(dispatchFixtureConsume(provider));
        CHECK(controller->readyConsumed(generation, handoff.nonce,
            {generation, handoff.nonce, handoff.pipePairId, 17}) == EventResult::Applied);
        now = 300 + kOverallStartupDeadlineMs;
        CHECK(waitUntil([&] { return controller->outcome() == HostOutcome::ContinueWithoutMotchi; }));
        CHECK(cancellation->requestedGeneration() == generation);
        std::thread delivery([&] { (void)provider.dispatchLaunchOutcome(); });
        {
            std::unique_lock lock(provider.outcomeMutex);
            CHECK(provider.outcomeCv.wait_for(lock, std::chrono::seconds(2), [&] {
                return provider.outcomeDeliveryEntered;
            }));
        }
        auto teardown = std::async(std::launch::async, [&] { controller.reset(); });
        CHECK(teardown.wait_for(std::chrono::milliseconds(400)) == std::future_status::ready);
        {
            std::lock_guard lock(provider.outcomeMutex);
            provider.releaseOutcomeDelivery = true;
        }
        provider.outcomeCv.notify_all();
        delivery.join();
        teardown.get();
        CHECK(provider.lastOutcome == kLaunchOutcomeAbandoned);
        CHECK(provider.retiredOutcomeTransports == (reject ? 1u : 0u));
    }
}

TEST_CASE("startup: shutdown commits the pending Exit on the host worker") {
    FakeProvider provider;
    auto controller = std::make_unique<StartupController>(provider, fakeClock, &provider, true);
    now = 300;
    CHECK(controller->begin());
    const auto generation = controller->generation();
    const auto cancellation = controller->cancellation();
    unsigned callerSamples = 0;
    observedClockSamples = &callerSamples;
    controller.reset();
    observedClockSamples = nullptr;
    CHECK(callerSamples == 1);  // Exit stamps intent here. Only the worker samples for commitment.
    CHECK(cancellation->requestedGeneration() == generation);
    CHECK(cancellation->retirementDeadline(generation) == 300 + kCleanupDeadlineMs);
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
    auto handoff = validV2Handoff(controller, stable[0], now, 21);
    CHECK(controller.artifactOffered(generation, handoff) == EventResult::Applied);
    CHECK(dispatchFixtureConsume(provider));
    CHECK(controller.view() == View::ConsumePending);
    CHECK(provider.consumes == 1);
    CHECK(provider.launches == 0);
    CHECK(controller.readyConsumed(generation - 1, handoff.nonce) == EventResult::Late);
    CHECK(controller.readyConsumed(generation, handoff.nonce,
        {generation, handoff.nonce, handoff.pipePairId + 1, 1}) == EventResult::Invalid);
    CHECK(controller.readyConsumed(generation, handoff.nonce,
        {generation, handoff.nonce, handoff.pipePairId, 1}) == EventResult::Applied);
    CHECK(provider.dispatchVerifiedLaunch());
    CHECK(controller.readyConsumed(generation, handoff.nonce) == EventResult::Invalid);
    CHECK(controller.view() == View::Starting);
    CHECK(provider.launches == 1);
    CHECK(controller.runtimeResult(generation, handoff.nonce, true) == EventResult::Applied);
    CHECK(controller.hostOutcome() == HostOutcome::MotchiReady);
}

TEST_CASE("startup V2: a blocked consume adapter leaves mailbox dispatch responsive") {
    HWND window = CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, 1, 1,
                                 nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    StartupEventQueue events;
    CHECK(events.attach(window));
    FakeProvider provider;
    provider.blockConsume = true;
    now = 100;
    StartupController controller(provider, fakeClock, &provider);
    controller.bindEventQueue(&events);
    constexpr uint8_t stable = MOTCHI_STARTUP_CHANNEL_STABLE;
    CHECK(controller.setAuthenticationRequest(AuthenticationRequestMode::Interactive, false));
    CHECK(controller.begin());
    CHECK(controller.deviceAuthenticated(controller.generation(), std::span(&stable, 1),
        AuthenticationResultMode::BrowserFlowCompleted) == EventResult::Applied);
    CHECK(controller.selectBuild(stable));
    const auto generation = controller.generation();
    CHECK(controller.progress(generation, {Stage::VerifyMetadata}) == EventResult::Applied);
    CHECK(controller.progress(generation, {Stage::Download}) == EventResult::Applied);
    CHECK(controller.progress(generation, {Stage::VerifyArtifact}) == EventResult::Applied);
    ProviderEvent event;
    event.kind = EventKind::ArtifactVerified;
    event.generation = generation;
    event.pipePairId = controller.pipePairId();
    event.handoff = validV2Handoff(controller, stable, now);
    CHECK(events.post(event));

    auto offerDispatch = std::async(std::launch::async, [&] { return events.drain(controller); });
    const bool returned = offerDispatch.wait_for(std::chrono::milliseconds(400)) == std::future_status::ready;
    CHECK(returned);
    std::future<bool> consume;
    if (returned) {
        CHECK(offerDispatch.get() == 1);
        CHECK(controller.view() == View::ConsumePending);
        CHECK(provider.consumes == 0);
        consume = std::async(std::launch::async, [&] { return provider.dispatchConsumeReady(events); });
    }
    {
        std::unique_lock lock(provider.consumeMutex);
        CHECK(provider.consumeCv.wait_for(lock, std::chrono::milliseconds(500), [&] { return provider.consumeEntered; }));
    }
    std::future<size_t> failureDispatch;
    if (returned) {
        event.kind = EventKind::Failed;
        event.error = {MOTCHI_STARTUP_V2_ERR_SESSION_EXPIRED, true, Stage::VerifyArtifact};
        CHECK(events.post(event));
        failureDispatch = std::async(std::launch::async, [&] { return events.drain(controller); });
        const bool dispatched = failureDispatch.wait_for(std::chrono::milliseconds(400)) == std::future_status::ready;
        CHECK(dispatched);
        if (dispatched) {
            CHECK(failureDispatch.get() == 1);
            CHECK(controller.cancellation()->requestedGeneration() == generation);
            CHECK(controller.currentError().code == MOTCHI_STARTUP_V2_ERR_SESSION_EXPIRED);
        }
    }
    {
        std::lock_guard lock(provider.consumeMutex);
        provider.releaseConsume = true;
    }
    provider.consumeCv.notify_all();
    if (offerDispatch.valid()) CHECK(offerDispatch.get() == 1);
    if (failureDispatch.valid()) CHECK(failureDispatch.get() == 1);
    if (consume.valid()) CHECK(consume.get());
    CHECK(provider.consumes == 1);
    CHECK(!provider.dispatchConsumeReady(events));
    CHECK(!provider.dispatchVerifiedLaunch());
    controller.bindEventQueue(nullptr);
    events.detach();
    DestroyWindow(window);
}

TEST_CASE("startup V2: consume worker rejection returns a fenced startup failure to dispatch") {
    HWND window = CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, 1, 1,
                                 nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    StartupEventQueue events;
    CHECK(events.attach(window));
    FakeProvider provider;
    now = 100;
    StartupController controller(provider, fakeClock, &provider);
    controller.bindEventQueue(&events);
    constexpr uint8_t stable = MOTCHI_STARTUP_CHANNEL_STABLE;
    CHECK(controller.setAuthenticationRequest(AuthenticationRequestMode::Interactive, false));
    CHECK(controller.begin());
    CHECK(controller.deviceAuthenticated(controller.generation(), std::span(&stable, 1),
        AuthenticationResultMode::BrowserFlowCompleted) == EventResult::Applied);
    CHECK(controller.selectBuild(stable));
    const auto generation = controller.generation();
    CHECK(controller.progress(generation, {Stage::VerifyMetadata}) == EventResult::Applied);
    CHECK(controller.progress(generation, {Stage::Download}) == EventResult::Applied);
    CHECK(controller.progress(generation, {Stage::VerifyArtifact}) == EventResult::Applied);
    CHECK(controller.artifactOffered(generation, validV2Handoff(controller, stable, now)) == EventResult::Applied);
    provider.accept = false;
    CHECK(provider.dispatchConsumeReady(events));
    CHECK(controller.view() == View::ConsumePending);
    CHECK(events.drain(controller) == 1);
    CHECK(controller.currentError().code == MOTCHI_STARTUP_V2_ERR_START_FAILED);
    CHECK(controller.cancellation()->requestedGeneration() == generation);
    CHECK(controller.awaitingCleanup());
    CHECK(!provider.dispatchVerifiedLaunch());
    controller.bindEventQueue(nullptr);
    events.detach();
    DestroyWindow(window);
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
    auto handoff = validV2Handoff(controller, stable[0], now, 22);
    CHECK(controller.artifactOffered(generation, handoff) == EventResult::Applied);
    CHECK(dispatchFixtureConsume(provider));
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
    const auto handoff = validV2Handoff(controller, stable[0], now, 85);
    CHECK(controller.artifactOffered(generation, handoff) == EventResult::Applied);
    CHECK(dispatchFixtureConsume(provider));
    {
        std::lock_guard lock(clockMutex);
        pauseClockSample = true;
        pauseClockCallNumber = 3;  // After ACK preflight, while sampling its lease before admission.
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
    CHECK(!provider.dispatchVerifiedLaunch());
    CHECK(provider.launches == 0);
}

TEST_CASE("startup V2: host deadline commits while the UI holds the launch admission lock") {
    FakeProvider provider;
    now = 100;
    StartupController controller(provider, fakeClock, &provider, true);
    constexpr uint8_t stable = MOTCHI_STARTUP_CHANNEL_STABLE;
    CHECK(controller.setAuthenticationRequest(AuthenticationRequestMode::Interactive, false));
    CHECK(controller.begin());
    CHECK(controller.deviceAuthenticated(controller.generation(), std::span(&stable, 1),
        AuthenticationResultMode::BrowserFlowCompleted) == EventResult::Applied);
    CHECK(controller.selectBuild(stable));
    const auto generation = controller.generation();
    CHECK(controller.progress(generation, {Stage::VerifyMetadata}) == EventResult::Applied);
    CHECK(controller.progress(generation, {Stage::Download}) == EventResult::Applied);
    CHECK(controller.progress(generation, {Stage::VerifyArtifact}) == EventResult::Applied);
    const auto offer = validV2Handoff(controller, stable, now);
    CHECK(controller.artifactOffered(generation, offer) == EventResult::Applied);
    CHECK(dispatchFixtureConsume(provider));
    {
        std::lock_guard lock(clockMutex);
        clockSampled = false;
        releaseClockSample = false;
    }
    auto admission = std::async(std::launch::async, [&] {
        // The fourth sample occurs inside reserveLaunch, with the adapter queue locked.
        pauseThisThreadOnSample = 4;
        return controller.readyConsumed(generation, offer.nonce, {generation, offer.nonce, offer.pipePairId, 17});
    });
    {
        std::unique_lock lock(clockMutex);
        CHECK(clockCv.wait_for(lock, std::chrono::seconds(2), [] { return clockSampled; }));
    }
    now = 100 + kOverallStartupDeadlineMs;
    CHECK(waitUntil([&] { return controller.hostOutcome() == HostOutcome::ContinueWithoutMotchi; },
        std::chrono::milliseconds(600)));
    CHECK(controller.cancellation()->requestedGeneration() == generation);
    CHECK(controller.cancellation()->retirementDeadline(generation) == now);
    CHECK(admission.wait_for(std::chrono::milliseconds(0)) == std::future_status::timeout);
    {
        std::lock_guard lock(clockMutex);
        releaseClockSample = true;
    }
    clockCv.notify_all();
    CHECK(admission.get() == EventResult::Late);
    CHECK(!provider.dispatchVerifiedLaunch());
    CHECK(!provider.dispatchLaunchOutcome());
}

TEST_CASE("startup V2: fallback sees an admitted consume while a dequeued launch is paused") {
    FakeProvider provider;
    StartupController controller(provider, fakeClock, &provider);
    now = 100;
    (void)admitV2Launch(controller, provider);
    const auto generation = controller.generation();
    {
        std::lock_guard lock(clockMutex);
        pauseClockSample = true;
        clockSampled = false;
        releaseClockSample = false;
    }
    bool dequeued = false;
    std::thread executor([&] { dequeued = provider.dispatchVerifiedLaunch(); });
    {
        std::unique_lock lock(clockMutex);
        CHECK(clockCv.wait_for(lock, std::chrono::seconds(2), [] { return clockSampled; }));
    }
    now = 100 + kOverallStartupDeadlineMs;
    CHECK(controller.hostOutcome() == HostOutcome::ContinueWithoutMotchi);
    CHECK(controller.cancellation()->requestedGeneration() == generation);
    CHECK(provider.dispatchLaunchOutcome());
    CHECK(provider.lastOutcome == kLaunchOutcomeAbandoned);
    {
        std::lock_guard lock(clockMutex);
        releaseClockSample = true;
    }
    clockCv.notify_all();
    executor.join();
    CHECK(dequeued);
    CHECK(provider.launches == 0);
    CHECK(!provider.dispatchVerifiedLaunch());
}

TEST_CASE("startup V2: the launch worker rejects an expired dequeued offer") {
    FakeProvider provider;
    StartupController controller(provider, fakeClock, &provider);
    now = 100;
    (void)admitV2Launch(controller, provider);
    now += 5'000;
    CHECK(provider.dispatchVerifiedLaunch());
    CHECK(provider.launches == 0);
}

TEST_CASE("startup V2: delayed dispatch cannot extend Exit or Continue cleanup") {
    for (const bool abort : {false, true}) {
        FakeProvider provider;
        StartupController controller(provider, fakeClock, &provider);
        now = 100;
        CHECK(controller.setAuthenticationRequest(AuthenticationRequestMode::Interactive, false));
        CHECK(controller.begin());
        const auto generation = controller.generation();
        if (!abort) {
            // A non-entitled result leaves a live authenticated pair but has no prior retirement.
            CHECK(controller.deviceAuthenticated(generation, {}, AuthenticationResultMode::BrowserFlowCompleted) ==
                EventResult::Applied);
            CHECK(controller.view() == View::Error);
        }
        CHECK(abort ? controller.exit() : controller.continueWithoutMotchi());
        now = 130;  // Host publishes after intent, and UI dispatch is still paused.
        CHECK(controller.hostOutcome() == (abort ? HostOutcome::AbortMinecraftStartup :
                                                    HostOutcome::ContinueWithoutMotchi));
        CHECK(controller.cancellation()->requestedGeneration() == generation);
        CHECK(controller.cancellation()->retirementDeadline(generation) == 100 + kCleanupDeadlineMs);
        now = 101 + kCleanupDeadlineMs;
        CHECK(deliverV2Cancelled(controller, fakeClock));
        CHECK(!controller.cancellation()->acknowledged(generation));
        CHECK(!controller.awaitingCleanup());
        CHECK(controller.cleanupError().code == MOTCHI_STARTUP_V2_ERR_STAGING_FAILED);
    }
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
    CHECK(deliverV2Cancelled(controller, fakeClock));
    CHECK(!controller.cancellation()->acknowledged(generation));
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
    const auto handoff = validV2Handoff(controller, stable[0], now, 24);
    CHECK(controller.artifactOffered(generation, handoff) == EventResult::Applied);
    CHECK(dispatchFixtureConsume(provider));
    ProviderEvent future;
    future.kind = EventKind::ReadyConsumed;
    future.generation = generation + 1;
    future.nonce = handoff.nonce;
    future.pipePairId = controller.pipePairId();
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
    const auto handoff = validV2Handoff(controller, stable[0], now, 23);
    CHECK(controller.artifactOffered(generation, handoff) == EventResult::Applied);
    CHECK(dispatchFixtureConsume(provider));
    CHECK(controller.exit());
    (void)controller.poll();
    CHECK(controller.readyConsumed(generation, handoff.nonce) == EventResult::Late);
    CHECK(provider.launches == 0);
    CHECK(deliverV2Cancelled(controller, fakeClock, true));
    CHECK(controller.cancellation()->acknowledged(generation));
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
    CHECK(deliverV2Cancelled(controller, fakeClock, true));
    CHECK(controller.cancellation()->acknowledged(expired));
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
    CHECK(deliverV2Cancelled(controller, fakeClock));
    CHECK(controller.cancellation()->acknowledged(failed));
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
    CHECK(deliverV2Cancelled(controller, fakeClock));
    CHECK(controller.cancellation()->acknowledged(failed));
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
    unsigned samples = 0;
    std::thread host([&] {
        observedClockSamples = &samples;
        arbitrated = controller.hostOutcome();
    });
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
    CHECK(samples == 2);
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

TEST_CASE("startup: host deadline wins when Ready was claimed before a stale arbiter sample") {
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
    CHECK(controller.runtimeResult(generation, handoff.nonce, true) == EventResult::Applied);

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
}

TEST_CASE("startup: readiness follows the host deadline after the offer cutoff") {
    FakeProvider provider;
    StartupController controller(provider, fakeClock, &provider);
    now = 100;
    CHECK(controller.begin());
    constexpr std::array<uint8_t, 1> allowed{MOTCHI_STARTUP_CHANNEL_STABLE};
    CHECK(authenticate(controller, allowed) == EventResult::Applied);
    CHECK(controller.selectBuild(allowed[0]));
    const auto generation = controller.generation();
    CHECK(controller.progress(generation, {Stage::VerifyMetadata, 0, 0}) == EventResult::Applied);
    CHECK(controller.progress(generation, {Stage::Download, 1, 1}) == EventResult::Applied);
    CHECK(controller.progress(generation, {Stage::VerifyArtifact, 1, 1}) == EventResult::Applied);
    const auto handoff = validHandoff(allowed[0]);
    const uint64_t offerExpiry = handoff.receivedMs + handoff.validForMs;
    CHECK(controller.artifactVerified(generation, handoff) == EventResult::Applied);

    now = offerExpiry;
    CHECK(!controller.cancellation()->launchAllowed(generation, offerExpiry));
    CHECK(controller.cancellation()->readinessAllowed(generation));
    now = controller.cancellation()->hostDeadlineMs() - 1;
    CHECK(controller.cancellation()->readinessAllowed(generation));
    now = controller.cancellation()->hostDeadlineMs();
    CHECK(!controller.cancellation()->readinessAllowed(generation));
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
    CHECK(provider.dispatchLaunchOutcome());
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
    CHECK(provider.dispatchLaunchOutcome());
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
    CHECK(provider.dispatchLaunchOutcome());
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
    CHECK(deliverV2Cancelled(controller, fakeClock, true));
    CHECK(controller.cancellation()->acknowledged(failed));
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
    const auto handoff = validV2Handoff(controller, stable[0], now, 33);
    CHECK(controller.artifactOffered(generation, handoff) == EventResult::Applied);
    CHECK(dispatchFixtureConsume(provider));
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
    const auto handoff = validV2Handoff(controller, stable[0], now, 34);
    CHECK(controller.artifactOffered(generation, handoff) == EventResult::Applied);
    CHECK(dispatchFixtureConsume(provider));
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
    const auto handoff = validV2Handoff(controller, allowed[0], now);
    CHECK(controller.artifactOffered(generation, handoff) == EventResult::Applied);
    CHECK(dispatchFixtureConsume(provider));
    CHECK(controller.readyConsumed(generation, handoff.nonce,
        {generation, handoff.nonce, handoff.pipePairId, 77}) == EventResult::Applied);
    CHECK(controller.runtimeResult(generation, handoff.nonce, true) == EventResult::Applied);
    CHECK(controller.hostOutcome() == HostOutcome::MotchiReady);
    (void)controller.poll();
    CHECK(provider.dispatchLaunchOutcome());
    CHECK(provider.launchOutcomes == 1);
    CHECK(provider.lastOutcome == kLaunchOutcomeStarted);
    (void)controller.poll();
    CHECK(!provider.dispatchLaunchOutcome());
    CHECK(provider.launchOutcomes == 1);
}

TEST_CASE("startup: V1 fallback releases the outcome slot for the next controller") {
    FakeProvider provider;
    constexpr uint8_t stable = MOTCHI_STARTUP_CHANNEL_STABLE;
    for (const bool abandon : {true, false}) {
        now = 100;
        StartupController controller(provider, fakeClock, &provider);
        CHECK(controller.begin());
        CHECK(authenticate(controller, std::span(&stable, 1)) == EventResult::Applied);
        CHECK(controller.selectBuild(stable));
        const auto generation = controller.generation();
        CHECK(controller.progress(generation, {Stage::VerifyMetadata}) == EventResult::Applied);
        CHECK(controller.progress(generation, {Stage::Download}) == EventResult::Applied);
        CHECK(controller.progress(generation, {Stage::VerifyArtifact}) == EventResult::Applied);
        const auto handoff = validHandoff(stable);
        CHECK(controller.artifactVerified(generation, handoff) == EventResult::Applied);
        if (abandon) {
            now += kOverallStartupDeadlineMs;
            CHECK(controller.hostOutcome() == HostOutcome::ContinueWithoutMotchi);
            CHECK(provider.launchOutcomes == 0);
        } else {
            CHECK(controller.runtimeResult(generation, handoff.nonce, true) == EventResult::Applied);
            CHECK(controller.hostOutcome() == HostOutcome::MotchiReady);
            CHECK(provider.dispatchLaunchOutcome());
            CHECK(provider.lastOutcome == kLaunchOutcomeStarted);
            CHECK(!provider.dispatchLaunchOutcome());
        }
    }
    CHECK(provider.launches == 2);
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
    const auto handoff = validV2Handoff(controller, stable[0], now);
    CHECK(controller.artifactOffered(generation, handoff) == EventResult::Applied);
    CHECK(dispatchFixtureConsume(provider));
    CHECK(controller.readyConsumed(generation, handoff.nonce,
        {generation, handoff.nonce, handoff.pipePairId, 78}) == EventResult::Applied);
    CHECK(controller.runtimeResult(generation, handoff.nonce, true) == EventResult::Applied);
    CHECK(controller.hostOutcome() == HostOutcome::MotchiReady);
    CHECK(provider.dispatchLaunchOutcome());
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
    const auto abandonedHandoff = validV2Handoff(abandoned, stable[0], now);
    CHECK(abandoned.artifactOffered(abandonedGeneration, abandonedHandoff) == EventResult::Applied);
    CHECK(dispatchFixtureConsume(abandonedProvider));
    CHECK(abandoned.readyConsumed(abandonedGeneration, abandonedHandoff.nonce,
        {abandonedGeneration, abandonedHandoff.nonce, abandonedHandoff.pipePairId, 91}) == EventResult::Applied);
    now = 500 + kOverallStartupDeadlineMs;
    CHECK(abandoned.hostOutcome() == HostOutcome::ContinueWithoutMotchi);
    CHECK(abandonedProvider.dispatchLaunchOutcome());
    CHECK(abandonedProvider.launchOutcomes == 1);
    CHECK(abandonedProvider.lastOutcome == kLaunchOutcomeAbandoned);
    CHECK(abandoned.hostOutcome() == HostOutcome::ContinueWithoutMotchi);
    CHECK(!abandonedProvider.dispatchLaunchOutcome());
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
    const auto failedHandoff = validV2Handoff(failed, stable[0], now, 2);
    CHECK(failed.artifactOffered(failedGeneration, failedHandoff) == EventResult::Applied);
    CHECK(dispatchFixtureConsume(failedProvider));
    CHECK(failed.readyConsumed(failedGeneration, failedHandoff.nonce,
        {failedGeneration, failedHandoff.nonce, failedHandoff.pipePairId, 92}) == EventResult::Applied);
    CHECK(failed.runtimeResult(failedGeneration, failedHandoff.nonce, false) == EventResult::Applied);
    CHECK(failedProvider.dispatchLaunchOutcome());
    CHECK(failedProvider.launchOutcomes == 1);
    CHECK(failedProvider.lastOutcome == kLaunchOutcomeFailed);
    CHECK(failed.runtimeResult(failedGeneration, failedHandoff.nonce, false) == EventResult::Late);
    CHECK(!failedProvider.dispatchLaunchOutcome());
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
        CHECK(clockCv.wait_for(lock, std::chrono::seconds(2), [] { return clockSampled; }));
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
    const auto handoff = validV2Handoff(controller, stable[0], now, 81);
    CHECK(controller.artifactOffered(generation, handoff) == EventResult::Applied);
    CHECK(dispatchFixtureConsume(provider));
    ProviderEvent ack;
    ack.kind = EventKind::ReadyConsumed;
    ack.generation = generation;
    ack.nonce = handoff.nonce;
    ack.pipePairId = controller.pipePairId();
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
    const auto handoff = validV2Handoff(controller, stable[0], now, 82);
    CHECK(controller.artifactOffered(generation, handoff) == EventResult::Applied);
    CHECK(dispatchFixtureConsume(provider));
    events.setGenerationFloor(generation);
    ProviderEvent ack;
    ack.kind = EventKind::ReadyConsumed;
    ack.generation = generation;
    ack.nonce = handoff.nonce;
    ack.pipePairId = controller.pipePairId();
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
    future.pipePairId = controller.pipePairId();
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
    auto faultDispatch = std::async(std::launch::async, [&] { return events.drain(controller); });
    CHECK(faultDispatch.wait_for(std::chrono::milliseconds(400)) == std::future_status::ready);
    CHECK(controller.cancellation()->requestedGeneration() == generation);
    {
        std::lock_guard lock(clockMutex);
        releaseClockSample = true;
    }
    clockCv.notify_all();
    arbiter.join();
    CHECK(faultDispatch.get() == 1);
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
    FakeProvider provider;
    StartupController controller(provider, fakeClock, &provider);
    now = 1;
    CHECK(controller.setAuthenticationRequest(AuthenticationRequestMode::Interactive, false));
    CHECK(controller.begin());
    const Error error{MOTCHI_STARTUP_ERR_NETWORK_TIMEOUT, true, Stage::None};
    CHECK(controller.failed(1, error) == EventResult::Applied);
    auto cancellation = controller.cancellation();
    cancellation->recordHostRetirement(1, 9);
    cancellation->recordHostRetirement(1, 1);
    CHECK(cancellation->hostRetiredBefore(1, 10));
    CHECK(!cancellation->hostRetiredBefore(1, 9));
    cancellation->recordHelperRetirement(1, 11);
    cancellation->recordHelperRetirement(1, 2);
    CHECK(!cancellation->helperRetiredBefore(1, 11));
    now = 11;
    CHECK(controller.retry());
    CHECK(controller.generation() == 2);
    CHECK(controller.failed(2, error) == EventResult::Applied);
    cancellation->recordHostRetirement(2, 20);
    cancellation->recordHelperRetirement(1, 1);
    CHECK(!cancellation->retiredByHost(1));
    CHECK(!cancellation->hostRetiredBefore(2, 20));
    CHECK(!cancellation->helperRetiredBefore(2, 30));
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
    CHECK(deliverV2Cancelled(controller, fakeClock, true));
    CHECK(controller.cancellation()->acknowledged(failed));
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
    CHECK(deliverV2Cancelled(controller, fakeClock));
    CHECK(controller.cancellation()->acknowledged(failed));
    controller.cancellation()->recordHostRetirement(failed);
    (void)controller.poll();
    CHECK(controller.view() == View::Error);
    CHECK(controller.retryAvailable());
    CHECK(controller.retry());
    CHECK(controller.generation() == failed + 1);
}

TEST_CASE("startup V2: Retry waits for an explicitly pending replacement pair") {
    FakeProvider provider;
    StartupController controller(provider, fakeClock, &provider);
    now = 0;
    CHECK(controller.setAuthenticationRequest(AuthenticationRequestMode::Interactive, false));
    CHECK(controller.begin());
    const uint32_t failed = controller.generation();
    CHECK(controller.failed(failed, {MOTCHI_STARTUP_ERR_NETWORK_UNREACHABLE, true, Stage::None}) ==
          EventResult::Applied);
    CHECK(deliverV2Cancelled(controller, fakeClock));
    controller.cancellation()->recordHostRetirement(failed);
    (void)controller.poll();
    CHECK(controller.view() == View::Error);
    CHECK(controller.retryAvailable());

    provider.pairPending = true;
    CHECK(controller.retry());
    CHECK(controller.view() == View::AwaitingPair);
    CHECK(controller.generation() == failed);
    provider.pairPending = false;
    (void)controller.poll();
    CHECK(controller.view() == View::Authenticating);
    CHECK(controller.generation() == failed + 1);
    CHECK(provider.authCalls == 2);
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
    CHECK(deliverV2Cancelled(controller, fakeClock));
    CHECK(controller.cancellation()->acknowledged(generation));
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
    const auto handoff = validV2Handoff(controller, stable[0], now, 82);
    CHECK(controller.artifactOffered(generation, handoff) == EventResult::Applied);
    CHECK(dispatchFixtureConsume(provider));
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
    wrong.pipePairId = controller.pipePairId();
    CHECK(events.post(wrong));
    CHECK(events.drain(controller) == 1);
    CHECK(controller.view() == View::Cancelling);
    // The matching CANCELLED for the fenced generation must still be admitted, not dropped as stale.
    CHECK(postV2Cancelled(controller, events, fakeClock));
    CHECK(events.drain(controller) == 1);
    CHECK(controller.cancellation()->helperRetired(generation));
    events.detach();
    DestroyWindow(window);
}

MOTCHI_TEST_MAIN()
