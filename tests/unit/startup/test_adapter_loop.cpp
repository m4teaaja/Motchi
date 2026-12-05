// Copyright (c) 2026 The Motchi authors. MIT License.
#include <algorithm>
#include <array>
#include <cstdint>
#include <span>
#include <vector>

#include "motchi/startup/launch/standalone_adapter.h"
#include "../model/motchi_test.h"

using namespace motchi::startup;
using namespace motchi::startup::launch;

namespace motchi::startup::launch {
struct StandaloneAdapterTestAccess {
    static inline uint64_t syntheticNowMs = 0;

    struct Pipe {
        std::vector<uint8_t> input;
        size_t cursor = 0;
        size_t chunk = 8;
        unsigned polls = 0;
        std::vector<uint8_t> output;
        StandaloneAdapter* adapter = nullptr;
        std::shared_ptr<Cancellation> cancellation;
        uint32_t controllerGeneration = 7;  // Fresh-pipe wire generation is 1 after retry.
        bool helperExited = true;
        bool runtimeAlive = false;
        bool cleanup = true;
        unsigned terminateCalls = 0;
        unsigned helperWaitCalls = 0;
        uint32_t lastHelperWaitMs = UINT32_MAX;
        bool stagingPinHeld = false;
        bool failedOutcomeWhilePinned = false;
        bool failWrites = false;
        bool partialCancelWrite = false;
        bool outcomeCrossesDeadline = false;
        bool outcomeOnPoll = false;
        bool outcomeQueued = false;
        bool holdRead = false;
    };

    static void requestCancel(Cancellation& cancel, uint32_t generation) noexcept {
        const uint64_t hostDeadline = GetTickCount64() + 60'000;
        cancel.deadlineMs_.store(hostDeadline);
        cancel.lifecycle_.store(Cancellation::Lifecycle(
            generation, Cancellation::Decision::Retiring, 2'001, true));
        cancel.pipeV2StrictAck_.store(true);
    }
    static void requestExpired(Cancellation& cancel, uint32_t generation) noexcept {
        cancel.deadlineMs_.store(GetTickCount64() + 1'000);
        cancel.lifecycle_.store(Cancellation::Lifecycle(
            generation, Cancellation::Decision::Retiring, 2'001, true));
        cancel.pipeV2StrictAck_.store(true);
    }
    static uint64_t syntheticClock() noexcept { return syntheticNowMs; }
    static void requestShortCleanup(Cancellation& cancel, uint32_t generation) noexcept {
        syntheticNowMs = GetTickCount64();
        cancel.setClock(syntheticClock);
        cancel.deadlineMs_.store(syntheticNowMs + 2'100);
        cancel.lifecycle_.store(Cancellation::Lifecycle(
            generation, Cancellation::Decision::Retiring, 2'001, true));
        cancel.pipeV2StrictAck_.store(true);
    }

    static bool read(void* context, std::span<uint8_t> out, size_t& count) noexcept {
        auto& p = *static_cast<Pipe*>(context);
        count = std::min({out.size(), p.chunk, p.input.size() - p.cursor});
        if (!count) return p.holdRead;
        std::copy_n(p.input.begin() + static_cast<std::ptrdiff_t>(p.cursor), count, out.begin());
        p.cursor += count;
        return true;
    }
    static bool write(void* context, std::span<const uint8_t> bytes) noexcept {
        auto& p = *static_cast<Pipe*>(context);
        if (bytes.size() >= MOTCHI_SP_V2_HEADER_SIZE &&
            bytes[MOTCHI_SP_V2_OFFSET_TYPE] == static_cast<uint8_t>(MOTCHI_SP_V2_LAUNCH_OUTCOME) &&
            bytes[MOTCHI_SP_V2_OFFSET_TYPE + 1] == 0 && p.stagingPinHeld)
            p.failedOutcomeWhilePinned = true;
        if (p.partialCancelWrite && bytes.size() >= MOTCHI_SP_V2_HEADER_SIZE &&
            bytes[MOTCHI_SP_V2_OFFSET_TYPE] == static_cast<uint8_t>(MOTCHI_SP_V2_CANCEL)) {
            p.output.insert(p.output.end(), bytes.begin(), bytes.begin() + 7);
            syntheticNowMs = p.cancellation->retirementDeadline(p.controllerGeneration);
            return false;
        }
        p.output.insert(p.output.end(), bytes.begin(), bytes.end());
        if (p.outcomeCrossesDeadline && bytes.size() >= MOTCHI_SP_V2_HEADER_SIZE &&
            bytes[MOTCHI_SP_V2_OFFSET_TYPE] == static_cast<uint8_t>(MOTCHI_SP_V2_LAUNCH_OUTCOME))
            syntheticNowMs += 20;
        return !p.failWrites;
    }
    static bool poll(void* context) noexcept {
        auto& p = *static_cast<Pipe*>(context);
        if (++p.polls == 4) requestCancel(*p.cancellation, p.controllerGeneration);
        return true;
    }
    static bool outcomePoll(void* context) noexcept {
        auto& p = *static_cast<Pipe*>(context);
        if (p.outcomeOnPoll && !p.outcomeQueued) {
            p.outcomeQueued = true;
            (void)p.adapter->enqueueLaunchOutcome(p.controllerGeneration, MOTCHI_SP_V2_OUTCOME_FAILED);
        }
        return p.adapter && p.adapter->pumpReadOwner();
    }
    static bool deadlinePoll(void*) noexcept {
        syntheticNowMs += 30;
        return true;
    }
    static bool helperRunning(void*) noexcept { return false; }
    static bool helperWait(void* context, uint32_t timeoutMs, uint32_t& code) noexcept {
        auto& p = *static_cast<Pipe*>(context);
        ++p.helperWaitCalls;
        p.lastHelperWaitMs = timeoutMs;
        code = 0;
        return p.helperExited;
    }
    static bool helperTerminate(void* context) noexcept {
        ++static_cast<Pipe*>(context)->terminateCalls;
        return false;
    }
    static void helperProcessTerminate(void* context) noexcept {
        ++static_cast<Pipe*>(context)->terminateCalls;
    }
    static bool runtimeRunning(void* context) noexcept { return static_cast<Pipe*>(context)->runtimeAlive; }
    static bool runtimeCleanup(void* context) noexcept { return static_cast<Pipe*>(context)->cleanup; }
    static bool runtimeWait(void* context, uint32_t, uint32_t&) noexcept {
        return !static_cast<Pipe*>(context)->runtimeAlive;
    }
    static bool runtimeTerminate(void* context, uint32_t) noexcept {
        ++static_cast<Pipe*>(context)->terminateCalls;
        return !static_cast<Pipe*>(context)->runtimeAlive;
    }
    static void stagingPinReleased(void* context) noexcept {
        static_cast<Pipe*>(context)->stagingPinHeld = false;
    }

    static void bind(StandaloneAdapter& adapter, uint64_t pairId, Pipe& pipe,
                     std::shared_ptr<Cancellation> cancellation) {
        adapter.reader_ = std::make_unique<PipeV2Reader>(pairId);
        auto& reader = *adapter.reader_;
        adapter.cancellation_ = cancellation;
        pipe.controllerGeneration = 7;
        adapter.activeControllerGeneration_ = pipe.controllerGeneration;
        adapter.pairReceipt_ = reader.receipt();
        adapter.helperCleanupProof_.begin(pipe.controllerGeneration);
        adapter.helper_.reader_ = &reader;
        adapter.helper_.cancellation_ = cancellation.get();
        adapter.helper_.generation_ = pipe.controllerGeneration;
        adapter.helper_.wireGeneration_ = 1;
        CHECK(pipe.controllerGeneration != 1);
        adapter.helper_.deadline_ = GetTickCount64() + 60'000;
        adapter.helper_.testRead_ = read;
        adapter.helper_.testWrite_ = write;
        adapter.helper_.testIoContext_ = &pipe;
        adapter.helper_.setBeforeCancelWrite([](void* context) noexcept {
            return context ? static_cast<StandaloneAdapter*>(context)->beforeCancelWrite() :
                             HelperProcess::CancelGate::Abort;
        }, &adapter);
        adapter.events_ = std::make_shared<StartupEventQueue>();
        (void)adapter.events_->attach(GetDesktopWindow());
        adapter.processTestHooks_ = {&pipe, helperRunning, helperWait, helperTerminate,
            runtimeRunning, runtimeCleanup, runtimeWait, runtimeTerminate};
        adapter.stagingPinReleasedTestHook_ = stagingPinReleased;
        adapter.stagingPinReleasedTestContext_ = &pipe;
        pipe.adapter = &adapter;
        pipe.cancellation = std::move(cancellation);
    }
    static PipeV2Reader& reader(StandaloneAdapter& adapter) noexcept { return *adapter.reader_; }
    static void hello(StandaloneAdapter& adapter) noexcept {
        (void)adapter.reader_->read(&HelperProcess::readCallback, &adapter.helper_);
    }
    static void startCancelPoll(StandaloneAdapter& adapter, Pipe& pipe) noexcept {
        adapter.helper_.readPoll_ = poll;
        adapter.helper_.readPollContext_ = &pipe;
    }
    static void startOutcomePoll(StandaloneAdapter& adapter, Pipe& pipe) noexcept {
        adapter.helper_.readPoll_ = outcomePoll;
        adapter.helper_.readPollContext_ = &pipe;
    }
    static void startDeadlinePoll(StandaloneAdapter& adapter) noexcept {
        adapter.helper_.readPoll_ = deadlinePoll;
        adapter.helper_.readPollContext_ = nullptr;
    }
    static void request(Pipe& pipe) noexcept { requestCancel(*pipe.cancellation, pipe.controllerGeneration); }
    static void expire(Pipe& pipe) noexcept { requestExpired(*pipe.cancellation, pipe.controllerGeneration); }
    static void shortCleanup(Pipe& pipe) noexcept { requestShortCleanup(*pipe.cancellation, pipe.controllerGeneration); }
    static uint64_t syntheticNow() noexcept { return syntheticNowMs; }
    static uint64_t cleanupDeadline(const Pipe& pipe) noexcept {
        return pipe.cancellation->retirementDeadline(pipe.controllerGeneration);
    }
    static void advanceToCleanupDeadline(const Pipe& pipe) noexcept {
        syntheticNowMs = cleanupDeadline(pipe);
    }
    static void shortenHostReadDeadline(StandaloneAdapter& adapter, uint64_t milliseconds) noexcept {
        adapter.helper_.deadline_ = GetTickCount64() + milliseconds;
    }
    static bool beginAuth(StandaloneAdapter& adapter) noexcept {
        const std::array<uint8_t, MOTCHI_SP_V2_PAYLOAD_DEVICE_AUTH> request{
            MOTCHI_STARTUP_V2_REQUEST_INTERACTIVE, 0, 0, 0};
        return adapter.reader_->beginOperationFrame(MOTCHI_SP_V2_DEVICE_AUTH, adapter.activeControllerGeneration_, request,
            &HelperProcess::writePayloadCallback, &adapter.helper_);
    }
    static void readFrames(StandaloneAdapter& adapter) noexcept {
        adapter.readFrames(adapter.activeControllerGeneration_, MOTCHI_SP_V2_DEVICE_AUTH);
    }
    static bool helperRetired(const StandaloneAdapter& adapter) noexcept {
        return adapter.helperCleanupProof_.helperRetired();
    }
    static bool cancelSent(const StandaloneAdapter& adapter) noexcept { return adapter.helper_.cancelSent(); }
    static bool cleanupMayBeActive(const StandaloneAdapter& adapter) noexcept {
        return adapter.helper_.cleanupMayBeActive();
    }
    static void crossOutcomeDeadline(StandaloneAdapter& adapter, Pipe& pipe) noexcept {
        requestShortCleanup(*pipe.cancellation, pipe.controllerGeneration);
        adapter.helper_.deadline_ = syntheticNowMs + 10;
        pipe.outcomeCrossesDeadline = true;
    }
    static bool shutdownSent(const StandaloneAdapter& adapter) noexcept { return adapter.shutdownSent_; }
    static bool settledError(const StandaloneAdapter& adapter) noexcept { return adapter.settledErrorSeen_; }
    static uint16_t frameType(const StandaloneAdapter& adapter) noexcept { return adapter.reader_->type(); }
    static bool correlated(const StandaloneAdapter& adapter) noexcept { return adapter.reader_->correlatedCancel(); }
    static HelperProcess::CancelGate gate(StandaloneAdapter& adapter) noexcept { return adapter.beforeCancelWrite(); }
    static void serviceCancel(StandaloneAdapter& adapter) noexcept {
        adapter.serviceCancellation(adapter.activeControllerGeneration_);
    }
    static uint32_t controllerGeneration(const StandaloneAdapter& adapter) noexcept {
        return adapter.activeControllerGeneration_;
    }
    static uint64_t helperCleanupDeadline(const StandaloneAdapter& adapter) noexcept {
        return adapter.helper_.cleanupDeadline();
    }
    static bool writeCancel(StandaloneAdapter& adapter) noexcept {
        return adapter.helper_.writeNonce(MOTCHI_SP_V2_CANCEL, 1, HandoffNonce{});
    }
    static bool protectedError(const StandaloneAdapter& adapter) noexcept { return adapter.protectedErrorAwaitingCancel_; }
    static void setRuntime(Pipe& pipe, bool running, bool clean) noexcept { pipe.runtimeAlive = running; pipe.cleanup = clean; }
    static unsigned terminateCalls(const Pipe& pipe) noexcept { return pipe.terminateCalls; }
    static uint32_t lastHelperWaitMs(const Pipe& pipe) noexcept { return pipe.lastHelperWaitMs; }
    static unsigned helperWaitCalls(const Pipe& pipe) noexcept { return pipe.helperWaitCalls; }
    static void markConsumed(StandaloneAdapter& adapter) noexcept { adapter.reader_->consumed_ = true; }
    // A helper whose cleanup may be active, with no real process behind it.
    static void quarantineActiveHelper(StandaloneAdapter& adapter) noexcept {
        adapter.helper_.cancelSent_ = true;
        (void)adapter.helper_.terminate();
    }
    static bool realHelperRunning(const StandaloneAdapter& adapter) noexcept { return adapter.helper_.running(); }
    static void prepareFailedShutdown(StandaloneAdapter& adapter, Pipe& pipe) noexcept {
        adapter.helper_.cancelSent_ = true;
        adapter.helper_.testTerminate_ = helperProcessTerminate;
        adapter.helper_.testIoContext_ = &pipe;
    }
    static bool writeFailedShutdown(StandaloneAdapter& adapter) noexcept {
        const std::array<uint8_t, 4> payload{};
        return HelperProcess::writePayloadCallback(&adapter.helper_, MOTCHI_SP_V2_SHUTDOWN, 0, payload);
    }
    static void terminateActiveHelper(StandaloneAdapter& adapter) noexcept {
        (void)adapter.helper_.terminate();
    }
    static void finishPair(StandaloneAdapter& adapter, uint32_t generation) noexcept {
        adapter.finishPair(generation, true);
    }
    static bool sendCancelThenShutdown(StandaloneAdapter& adapter) noexcept {
        const HandoffNonce nonce{};
        if (!adapter.helper_.writeNonce(MOTCHI_SP_V2_CANCEL, 1, nonce)) return false;
        const std::array<uint8_t, 4> payload{};
        return adapter.helper_.writePayload(MOTCHI_SP_V2_SHUTDOWN, 1, payload);
    }
    static void setHelperTerminateHook(StandaloneAdapter& adapter) noexcept {
        adapter.helper_.testTerminate_ = helperProcessTerminate;
    }
    static bool stopHelper(StandaloneAdapter& adapter, uint32_t generation, uint32_t& code) noexcept {
        return adapter.stopHelperBounded(generation, code);
    }
    static bool quarantined(const StandaloneAdapter& adapter) noexcept { return adapter.helper_.quarantined_; }
    static bool outputHas(const Pipe& pipe, uint16_t wanted) noexcept {
        for (size_t offset = 0; offset + MOTCHI_SP_V2_HEADER_SIZE <= pipe.output.size();) {
            const auto* p = pipe.output.data() + offset;
            const uint16_t type = static_cast<uint16_t>(p[MOTCHI_SP_V2_OFFSET_TYPE]) |
                static_cast<uint16_t>(p[MOTCHI_SP_V2_OFFSET_TYPE + 1] << 8);
            const uint32_t length = static_cast<uint32_t>(p[MOTCHI_SP_V2_OFFSET_PAYLOAD_LENGTH]) |
                (static_cast<uint32_t>(p[MOTCHI_SP_V2_OFFSET_PAYLOAD_LENGTH + 1]) << 8) |
                (static_cast<uint32_t>(p[MOTCHI_SP_V2_OFFSET_PAYLOAD_LENGTH + 2]) << 16) |
                (static_cast<uint32_t>(p[MOTCHI_SP_V2_OFFSET_PAYLOAD_LENGTH + 3]) << 24);
            if (type == wanted) return true;
            offset += MOTCHI_SP_V2_HEADER_SIZE + length;
        }
        return false;
    }
};
}  // namespace motchi::startup::launch

namespace {
std::vector<uint8_t> frame(uint16_t type, uint32_t sequence, uint32_t generation,
                           std::span<const uint8_t> payload = {}) {
    std::vector<uint8_t> bytes(MOTCHI_SP_V2_HEADER_SIZE + payload.size());
    bytes[0] = 'M'; bytes[1] = 'T'; bytes[2] = 'S'; bytes[3] = 'P';
    bytes[4] = MOTCHI_SP_V2_MAJOR; bytes[5] = MOTCHI_SP_V2_MINOR;
    const auto put = [&](size_t at, size_t width, uint32_t value) {
        for (size_t i = 0; i < width; ++i) bytes[at + i] = static_cast<uint8_t>(value >> (i * 8));
    };
    put(MOTCHI_SP_V2_OFFSET_TYPE, 2, type);
    put(MOTCHI_SP_V2_OFFSET_SEQUENCE, 4, sequence);
    put(MOTCHI_SP_V2_OFFSET_GENERATION, 4, generation);
    put(MOTCHI_SP_V2_OFFSET_PAYLOAD_LENGTH, 4, static_cast<uint32_t>(payload.size()));
    std::copy(payload.begin(), payload.end(), bytes.begin() + MOTCHI_SP_V2_HEADER_SIZE);
    return bytes;
}
}

TEST_CASE("adapter drains CANCELLED queued behind DEVICE_ENTITLEMENTS") {
    auto cancellation = std::make_shared<Cancellation>();
    auto events = std::make_shared<StartupEventQueue>();
    StandaloneAdapter adapter(events, L"unused-test-path");
    StandaloneAdapterTestAccess::Pipe pipe;
    StandaloneAdapterTestAccess::bind(adapter, 77, pipe, cancellation);
    std::array<uint8_t, 8> hello{};
    pipe.input = frame(MOTCHI_SP_V2_HELLO_ACK, 1, 0, hello);
    StandaloneAdapterTestAccess::hello(adapter);
    CHECK(StandaloneAdapterTestAccess::beginAuth(adapter));
    pipe.input.clear();
    pipe.cursor = 0;

    constexpr std::array<uint8_t, 3> grants{MOTCHI_STARTUP_V2_RESULT_BROWSER_FLOW_COMPLETED, 1,
                                             MOTCHI_STARTUP_V2_CHANNEL_STABLE};
    auto entitlements = frame(MOTCHI_SP_V2_DEVICE_ENTITLEMENTS, 2, 1, grants);
    auto ack = frame(MOTCHI_SP_V2_CANCELLED, 3, 1);
    pipe.input.insert(pipe.input.end(), entitlements.begin(), entitlements.end());
    pipe.input.insert(pipe.input.end(), ack.begin(), ack.end());
    pipe.cursor = 0;
    StandaloneAdapterTestAccess::startCancelPoll(adapter, pipe);

    StandaloneAdapterTestAccess::readFrames(adapter);
    CHECK(pipe.polls >= 4);
    CHECK(StandaloneAdapterTestAccess::cancelSent(adapter));
    CHECK(StandaloneAdapterTestAccess::frameType(adapter) == MOTCHI_SP_V2_CANCELLED);
    CHECK(StandaloneAdapterTestAccess::correlated(adapter));
    CHECK(pipe.cursor == pipe.input.size());
    CHECK(StandaloneAdapterTestAccess::helperRetired(adapter));
    CHECK(cancellation->helperRetiredBefore(7, cancellation->retirementDeadline(7)));
}

TEST_CASE("CANCEL writes wire generation while reading controller retirement deadline") {
    auto cancellation = std::make_shared<Cancellation>();
    auto events = std::make_shared<StartupEventQueue>();
    StandaloneAdapter adapter(events, L"unused-test-path");
    StandaloneAdapterTestAccess::Pipe pipe;
    StandaloneAdapterTestAccess::bind(adapter, 76, pipe, cancellation);
    CHECK(pipe.controllerGeneration != 1);
    StandaloneAdapterTestAccess::request(pipe);
    CHECK(StandaloneAdapterTestAccess::writeCancel(adapter));
    CHECK(StandaloneAdapterTestAccess::outputHas(pipe, MOTCHI_SP_V2_CANCEL));
    CHECK(StandaloneAdapterTestAccess::helperCleanupDeadline(adapter) ==
          cancellation->retirementDeadline(pipe.controllerGeneration));
}

TEST_CASE("cancel gate waits for runtime image pins once, not settings cleanup") {
    auto cancellation = std::make_shared<Cancellation>();
    auto events = std::make_shared<StartupEventQueue>();
    StandaloneAdapter adapter(events, L"unused-test-path");
    StandaloneAdapterTestAccess::Pipe pipe;
    StandaloneAdapterTestAccess::bind(adapter, 78, pipe, cancellation);
    StandaloneAdapterTestAccess::request(pipe);
    StandaloneAdapterTestAccess::setRuntime(pipe, true, false);
    CHECK(StandaloneAdapterTestAccess::gate(adapter) == HelperProcess::CancelGate::Wait);
    CHECK(StandaloneAdapterTestAccess::terminateCalls(pipe) == 1);
    StandaloneAdapterTestAccess::setRuntime(pipe, false, false);
    CHECK(StandaloneAdapterTestAccess::gate(adapter) == HelperProcess::CancelGate::Write);
    CHECK(StandaloneAdapterTestAccess::terminateCalls(pipe) == 1);
}

TEST_CASE("protected 302 remains cancellable until matching ACK") {
    auto cancellation = std::make_shared<Cancellation>();
    auto events = std::make_shared<StartupEventQueue>();
    StandaloneAdapter adapter(events, L"unused-test-path");
    StandaloneAdapterTestAccess::Pipe pipe;
    StandaloneAdapterTestAccess::bind(adapter, 79, pipe, cancellation);
    std::array<uint8_t, 8> hello{};
    pipe.input = frame(MOTCHI_SP_V2_HELLO_ACK, 1, 0, hello);
    StandaloneAdapterTestAccess::hello(adapter);
    pipe.input.clear(); pipe.cursor = 0;
    CHECK(StandaloneAdapterTestAccess::beginAuth(adapter));
    pipe.input.clear(); pipe.cursor = 0;
    std::array<uint8_t, MOTCHI_SP_V2_PAYLOAD_ERROR> error{};
    error[0] = static_cast<uint8_t>(MOTCHI_STARTUP_V2_ERR_SESSION_EXPIRED);
    error[1] = static_cast<uint8_t>(MOTCHI_STARTUP_V2_ERR_SESSION_EXPIRED >> 8);
    error[2] = 1;
    error[3] = MOTCHI_STARTUP_V2_STATE_AUTHENTICATING;
    pipe.input = frame(MOTCHI_SP_V2_ERROR, 2, 1, error);
    StandaloneAdapterTestAccess::readFrames(adapter);
    CHECK(StandaloneAdapterTestAccess::protectedError(adapter));
    CHECK(!StandaloneAdapterTestAccess::helperRetired(adapter));
    auto ack = frame(MOTCHI_SP_V2_CANCELLED, 3, 1);
    pipe.input.insert(pipe.input.end(), ack.begin(), ack.end());
    StandaloneAdapterTestAccess::request(pipe);
    StandaloneAdapterTestAccess::serviceCancel(adapter);
    CHECK(StandaloneAdapterTestAccess::helperRetired(adapter));
    CHECK(cancellation->helperRetiredBefore(7, cancellation->retirementDeadline(7)));
}

TEST_CASE("failed launch outcome settles by clean shutdown when helper already cleared generation") {
    auto cancellation = std::make_shared<Cancellation>();
    auto events = std::make_shared<StartupEventQueue>();
    StandaloneAdapter adapter(events, L"unused-test-path");
    StandaloneAdapterTestAccess::Pipe pipe;
    StandaloneAdapterTestAccess::bind(adapter, 80, pipe, cancellation);
    std::array<uint8_t, 8> hello{};
    pipe.input = frame(MOTCHI_SP_V2_HELLO_ACK, 1, 0, hello);
    StandaloneAdapterTestAccess::hello(adapter);
    pipe.input.clear(); pipe.cursor = 0;
    CHECK(StandaloneAdapterTestAccess::beginAuth(adapter));
    StandaloneAdapterTestAccess::markConsumed(adapter);
    pipe.input.clear(); pipe.cursor = 0;
    CHECK(adapter.enqueueLaunchOutcome(StandaloneAdapterTestAccess::controllerGeneration(adapter), MOTCHI_SP_V2_OUTCOME_FAILED));
    StandaloneAdapterTestAccess::request(pipe);
    StandaloneAdapterTestAccess::serviceCancel(adapter);
    CHECK(StandaloneAdapterTestAccess::helperRetired(adapter));
    CHECK(cancellation->helperRetiredBefore(7, cancellation->retirementDeadline(7)));
}

TEST_CASE("helper exit before CANCELLED does not prove helper retirement") {
    auto cancellation = std::make_shared<Cancellation>();
    auto events = std::make_shared<StartupEventQueue>();
    StandaloneAdapter adapter(events, L"unused-test-path");
    StandaloneAdapterTestAccess::Pipe pipe;
    StandaloneAdapterTestAccess::bind(adapter, 81, pipe, cancellation);
    std::array<uint8_t, 8> hello{};
    pipe.input = frame(MOTCHI_SP_V2_HELLO_ACK, 1, 0, hello);
    StandaloneAdapterTestAccess::hello(adapter);
    CHECK(StandaloneAdapterTestAccess::beginAuth(adapter));
    pipe.input.clear(); pipe.cursor = 0;
    StandaloneAdapterTestAccess::request(pipe);
    StandaloneAdapterTestAccess::serviceCancel(adapter);
    CHECK(StandaloneAdapterTestAccess::cancelSent(adapter));
    CHECK(!StandaloneAdapterTestAccess::helperRetired(adapter));
    CHECK(!cancellation->helperRetired(7));
}

TEST_CASE("unreleased runtime image pins abort without helper proof at cleanup deadline") {
    auto cancellation = std::make_shared<Cancellation>();
    auto events = std::make_shared<StartupEventQueue>();
    StandaloneAdapter adapter(events, L"unused-test-path");
    StandaloneAdapterTestAccess::Pipe pipe;
    StandaloneAdapterTestAccess::bind(adapter, 82, pipe, cancellation);
    std::array<uint8_t, 8> hello{};
    pipe.input = frame(MOTCHI_SP_V2_HELLO_ACK, 1, 0, hello);
    StandaloneAdapterTestAccess::hello(adapter);
    CHECK(StandaloneAdapterTestAccess::beginAuth(adapter));
    pipe.input.clear(); pipe.cursor = 0;
    StandaloneAdapterTestAccess::setRuntime(pipe, true, false);
    StandaloneAdapterTestAccess::expire(pipe);
    StandaloneAdapterTestAccess::serviceCancel(adapter);
    CHECK(StandaloneAdapterTestAccess::terminateCalls(pipe) == 1);
    CHECK(!StandaloneAdapterTestAccess::helperRetired(adapter));
    CHECK(!cancellation->helperRetired(7));
}

TEST_CASE("failed launch settlement leaves the read and shuts down without CANCEL") {
    auto cancellation = std::make_shared<Cancellation>();
    auto events = std::make_shared<StartupEventQueue>();
    StandaloneAdapter adapter(events, L"unused-test-path");
    StandaloneAdapterTestAccess::Pipe pipe;
    StandaloneAdapterTestAccess::bind(adapter, 83, pipe, cancellation);
    std::array<uint8_t, 8> hello{};
    pipe.input = frame(MOTCHI_SP_V2_HELLO_ACK, 1, 0, hello);
    StandaloneAdapterTestAccess::hello(adapter);
    pipe.input.clear(); pipe.cursor = 0;
    CHECK(StandaloneAdapterTestAccess::beginAuth(adapter));
    StandaloneAdapterTestAccess::markConsumed(adapter);
    pipe.stagingPinHeld = true;
    StandaloneAdapterTestAccess::request(pipe);
    pipe.outcomeOnPoll = true;
    StandaloneAdapterTestAccess::startOutcomePoll(adapter, pipe);
    StandaloneAdapterTestAccess::readFrames(adapter);
    CHECK(!StandaloneAdapterTestAccess::cancelSent(adapter));
    CHECK(StandaloneAdapterTestAccess::outputHas(pipe, MOTCHI_SP_V2_SHUTDOWN));
    CHECK(!pipe.failedOutcomeWhilePinned);
    CHECK(!pipe.stagingPinHeld);
    CHECK(StandaloneAdapterTestAccess::helperRetired(adapter));
    CHECK(cancellation->helperRetiredBefore(7, cancellation->retirementDeadline(7)));
}

TEST_CASE("failed launch outcome waits for an active runtime image owner") {
    auto cancellation = std::make_shared<Cancellation>();
    auto events = std::make_shared<StartupEventQueue>();
    StandaloneAdapter adapter(events, L"unused-test-path");
    StandaloneAdapterTestAccess::Pipe pipe;
    StandaloneAdapterTestAccess::bind(adapter, 91, pipe, cancellation);
    StandaloneAdapterTestAccess::setRuntime(pipe, true, false);
    CHECK(!adapter.enqueueLaunchOutcome(StandaloneAdapterTestAccess::controllerGeneration(adapter), MOTCHI_SP_V2_OUTCOME_FAILED));
    CHECK(StandaloneAdapterTestAccess::terminateCalls(pipe) == 1);
    CHECK(!StandaloneAdapterTestAccess::outputHas(pipe, MOTCHI_SP_V2_LAUNCH_OUTCOME));
}

TEST_CASE("failed launch outcome crossing host cutoff retains cleanup custody") {
    auto cancellation = std::make_shared<Cancellation>();
    auto events = std::make_shared<StartupEventQueue>();
    StandaloneAdapter adapter(events, L"unused-test-path");
    StandaloneAdapterTestAccess::Pipe pipe;
    StandaloneAdapterTestAccess::bind(adapter, 95, pipe, cancellation);
    CHECK(pipe.controllerGeneration != 1);
    std::array<uint8_t, 8> hello{};
    pipe.input = frame(MOTCHI_SP_V2_HELLO_ACK, 1, 0, hello);
    StandaloneAdapterTestAccess::hello(adapter);
    pipe.input.clear(); pipe.cursor = 0;
    CHECK(StandaloneAdapterTestAccess::beginAuth(adapter));
    StandaloneAdapterTestAccess::markConsumed(adapter);
    StandaloneAdapterTestAccess::crossOutcomeDeadline(adapter, pipe);
    CHECK(!adapter.enqueueLaunchOutcome(StandaloneAdapterTestAccess::controllerGeneration(adapter),
                                        MOTCHI_SP_V2_OUTCOME_FAILED));
    CHECK(StandaloneAdapterTestAccess::outputHas(pipe, MOTCHI_SP_V2_LAUNCH_OUTCOME));
    CHECK(StandaloneAdapterTestAccess::cleanupMayBeActive(adapter));
    CHECK(StandaloneAdapterTestAccess::terminateCalls(pipe) == 0);
    CHECK(!StandaloneAdapterTestAccess::settledError(adapter));
    CHECK(!StandaloneAdapterTestAccess::helperRetired(adapter));
    // The late write latches the passed host cutoff: no later wait gets a fresh window.
    pipe.helperExited = false;
    StandaloneAdapterTestAccess::finishPair(adapter, pipe.controllerGeneration);
    uint32_t exitCode = UINT32_MAX;
    CHECK(!StandaloneAdapterTestAccess::stopHelper(adapter, 0, exitCode));
    CHECK(StandaloneAdapterTestAccess::lastHelperWaitMs(pipe) == 0);
}

TEST_CASE("ordinary ERROR racing an already written CANCEL settles by clean shutdown") {
    auto cancellation = std::make_shared<Cancellation>();
    auto events = std::make_shared<StartupEventQueue>();
    StandaloneAdapter adapter(events, L"unused-test-path");
    StandaloneAdapterTestAccess::Pipe pipe;
    StandaloneAdapterTestAccess::bind(adapter, 84, pipe, cancellation);
    std::array<uint8_t, 8> hello{};
    pipe.input = frame(MOTCHI_SP_V2_HELLO_ACK, 1, 0, hello);
    StandaloneAdapterTestAccess::hello(adapter);
    pipe.input.clear(); pipe.cursor = 0;
    CHECK(StandaloneAdapterTestAccess::beginAuth(adapter));
    std::array<uint8_t, MOTCHI_SP_V2_PAYLOAD_ERROR> error{};
    error[0] = static_cast<uint8_t>(MOTCHI_STARTUP_V2_ERR_AUTHENTICATION_FAILED);
    error[1] = static_cast<uint8_t>(MOTCHI_STARTUP_V2_ERR_AUTHENTICATION_FAILED >> 8);
    error[2] = 1;
    error[3] = MOTCHI_STARTUP_V2_STATE_AUTHENTICATING;
    pipe.input = frame(MOTCHI_SP_V2_ERROR, 2, 1, error);
    StandaloneAdapterTestAccess::readFrames(adapter);
    StandaloneAdapterTestAccess::request(pipe);
    StandaloneAdapterTestAccess::serviceCancel(adapter);
    CHECK(StandaloneAdapterTestAccess::outputHas(pipe, MOTCHI_SP_V2_CANCEL));
    CHECK(StandaloneAdapterTestAccess::cancelSent(adapter));
    CHECK(StandaloneAdapterTestAccess::outputHas(pipe, MOTCHI_SP_V2_SHUTDOWN));
    CHECK(StandaloneAdapterTestAccess::helperRetired(adapter));
    CHECK(cancellation->helperRetiredBefore(7, cancellation->retirementDeadline(7)));
}

TEST_CASE("ordinary ERROR uses cancellable cleanup when its settlement is ambiguous") {
    auto cancellation = std::make_shared<Cancellation>();
    auto events = std::make_shared<StartupEventQueue>();
    StandaloneAdapter adapter(events, L"unused-test-path");
    StandaloneAdapterTestAccess::Pipe pipe;
    StandaloneAdapterTestAccess::bind(adapter, 85, pipe, cancellation);
    std::array<uint8_t, 8> hello{};
    pipe.input = frame(MOTCHI_SP_V2_HELLO_ACK, 1, 0, hello);
    StandaloneAdapterTestAccess::hello(adapter);
    pipe.input.clear(); pipe.cursor = 0;
    CHECK(StandaloneAdapterTestAccess::beginAuth(adapter));
    std::array<uint8_t, MOTCHI_SP_V2_PAYLOAD_ERROR> error{};
    error[0] = static_cast<uint8_t>(MOTCHI_STARTUP_V2_ERR_AUTHENTICATION_FAILED);
    error[1] = static_cast<uint8_t>(MOTCHI_STARTUP_V2_ERR_AUTHENTICATION_FAILED >> 8);
    error[2] = 1;
    error[3] = MOTCHI_STARTUP_V2_STATE_AUTHENTICATING;
    auto failed = frame(MOTCHI_SP_V2_ERROR, 2, 1, error);
    auto ack = frame(MOTCHI_SP_V2_CANCELLED, 3, 1);
    pipe.input.insert(pipe.input.end(), failed.begin(), failed.end());
    pipe.input.insert(pipe.input.end(), ack.begin(), ack.end());
    StandaloneAdapterTestAccess::startCancelPoll(adapter, pipe);
    StandaloneAdapterTestAccess::readFrames(adapter);
    CHECK(StandaloneAdapterTestAccess::cancelSent(adapter));
    CHECK(StandaloneAdapterTestAccess::correlated(adapter));
    CHECK(StandaloneAdapterTestAccess::helperRetired(adapter));
    CHECK(cancellation->helperRetiredBefore(7, cancellation->retirementDeadline(7)));
}

TEST_CASE("cancellation-stage 803 never proves helper cleanup") {
    auto cancellation = std::make_shared<Cancellation>();
    auto events = std::make_shared<StartupEventQueue>();
    StandaloneAdapter adapter(events, L"unused-test-path");
    StandaloneAdapterTestAccess::Pipe pipe;
    StandaloneAdapterTestAccess::bind(adapter, 87, pipe, cancellation);
    std::array<uint8_t, 8> hello{};
    pipe.input = frame(MOTCHI_SP_V2_HELLO_ACK, 1, 0, hello);
    StandaloneAdapterTestAccess::hello(adapter);
    pipe.input.clear(); pipe.cursor = 0;
    CHECK(StandaloneAdapterTestAccess::beginAuth(adapter));
    std::array<uint8_t, MOTCHI_SP_V2_PAYLOAD_ERROR> error{};
    error[0] = static_cast<uint8_t>(MOTCHI_STARTUP_V2_ERR_STAGING_FAILED);
    error[1] = static_cast<uint8_t>(MOTCHI_STARTUP_V2_ERR_STAGING_FAILED >> 8);
    error[2] = 1;
    error[3] = MOTCHI_STARTUP_V2_STATE_CANCELLING;
    pipe.input = frame(MOTCHI_SP_V2_ERROR, 2, 1, error);
    StandaloneAdapterTestAccess::startCancelPoll(adapter, pipe);
    StandaloneAdapterTestAccess::readFrames(adapter);
    CHECK(StandaloneAdapterTestAccess::cancelSent(adapter));
    CHECK(!StandaloneAdapterTestAccess::helperRetired(adapter));
    CHECK(!cancellation->helperRetired(7));
}

TEST_CASE("runtime exit observed at cleanup deadline aborts late CANCEL") {
    auto cancellation = std::make_shared<Cancellation>();
    auto events = std::make_shared<StartupEventQueue>();
    StandaloneAdapter adapter(events, L"unused-test-path");
    StandaloneAdapterTestAccess::Pipe pipe;
    StandaloneAdapterTestAccess::bind(adapter, 86, pipe, cancellation);
    StandaloneAdapterTestAccess::request(pipe);
    StandaloneAdapterTestAccess::setRuntime(pipe, false, true);
    StandaloneAdapterTestAccess::expire(pipe);
    CHECK(StandaloneAdapterTestAccess::gate(adapter) == HelperProcess::CancelGate::Abort);
}

TEST_CASE("resumed helper read stops at the latched cleanup deadline") {
    auto cancellation = std::make_shared<Cancellation>();
    auto events = std::make_shared<StartupEventQueue>();
    StandaloneAdapter adapter(events, L"unused-test-path");
    StandaloneAdapterTestAccess::Pipe pipe;
    pipe.holdRead = true;
    StandaloneAdapterTestAccess::bind(adapter, 88, pipe, cancellation);
    std::array<uint8_t, 8> hello{};
    pipe.input = frame(MOTCHI_SP_V2_HELLO_ACK, 1, 0, hello);
    StandaloneAdapterTestAccess::hello(adapter);
    pipe.input.clear(); pipe.cursor = 0;
    CHECK(StandaloneAdapterTestAccess::beginAuth(adapter));
    StandaloneAdapterTestAccess::shortCleanup(pipe);
    const uint64_t cleanupDeadline = StandaloneAdapterTestAccess::cleanupDeadline(pipe);
    StandaloneAdapterTestAccess::shortenHostReadDeadline(adapter, 1'500);
    StandaloneAdapterTestAccess::startDeadlinePoll(adapter);
    StandaloneAdapterTestAccess::readFrames(adapter);
    CHECK(StandaloneAdapterTestAccess::cancelSent(adapter));
    CHECK(StandaloneAdapterTestAccess::syntheticNow() >= cleanupDeadline);
    CHECK(StandaloneAdapterTestAccess::syntheticNow() <= cleanupDeadline + 30);
    CHECK(StandaloneAdapterTestAccess::syntheticNow() < cancellation->hostDeadlineMs());
    CHECK(!StandaloneAdapterTestAccess::helperRetired(adapter));
    CHECK(!cancellation->helperRetired(7));
}

TEST_CASE("ERROR then SHUTDOWN does not add a wait beyond the latched cleanup deadline") {
    auto cancellation = std::make_shared<Cancellation>();
    auto events = std::make_shared<StartupEventQueue>();
    StandaloneAdapter adapter(events, L"unused-test-path");
    StandaloneAdapterTestAccess::Pipe pipe;
    pipe.holdRead = true;
    pipe.helperExited = false;
    StandaloneAdapterTestAccess::bind(adapter, 89, pipe, cancellation);
    std::array<uint8_t, 8> hello{};
    pipe.input = frame(MOTCHI_SP_V2_HELLO_ACK, 1, 0, hello);
    StandaloneAdapterTestAccess::hello(adapter);
    pipe.input.clear(); pipe.cursor = 0;
    CHECK(StandaloneAdapterTestAccess::beginAuth(adapter));
    std::array<uint8_t, MOTCHI_SP_V2_PAYLOAD_ERROR> error{};
    error[0] = static_cast<uint8_t>(MOTCHI_STARTUP_V2_ERR_AUTHENTICATION_FAILED);
    error[1] = static_cast<uint8_t>(MOTCHI_STARTUP_V2_ERR_AUTHENTICATION_FAILED >> 8);
    error[2] = 1;
    error[3] = MOTCHI_STARTUP_V2_STATE_AUTHENTICATING;
    pipe.input = frame(MOTCHI_SP_V2_ERROR, 2, 1, error);
    StandaloneAdapterTestAccess::readFrames(adapter);
    CHECK(StandaloneAdapterTestAccess::settledError(adapter));
    StandaloneAdapterTestAccess::shortCleanup(pipe);
    const uint64_t cleanupDeadline = StandaloneAdapterTestAccess::cleanupDeadline(pipe);
    StandaloneAdapterTestAccess::startDeadlinePoll(adapter);
    StandaloneAdapterTestAccess::serviceCancel(adapter);
    CHECK(StandaloneAdapterTestAccess::outputHas(pipe, MOTCHI_SP_V2_CANCEL));
    CHECK(StandaloneAdapterTestAccess::cancelSent(adapter));
    CHECK(StandaloneAdapterTestAccess::settledError(adapter));
    CHECK(StandaloneAdapterTestAccess::shutdownSent(adapter));
    CHECK(StandaloneAdapterTestAccess::outputHas(pipe, MOTCHI_SP_V2_SHUTDOWN));
    CHECK(StandaloneAdapterTestAccess::helperWaitCalls(pipe) == 1);
    CHECK(StandaloneAdapterTestAccess::lastHelperWaitMs(pipe) == 0);
    CHECK(StandaloneAdapterTestAccess::syntheticNow() >= cleanupDeadline);
    CHECK(!StandaloneAdapterTestAccess::helperRetired(adapter));
}

TEST_CASE("failed SHUTDOWN write does not terminate a helper with active cleanup") {
    auto cancellation = std::make_shared<Cancellation>();
    auto events = std::make_shared<StartupEventQueue>();
    StandaloneAdapter adapter(events, L"unused-test-path");
    StandaloneAdapterTestAccess::Pipe pipe;
    StandaloneAdapterTestAccess::bind(adapter, 90, pipe, cancellation);
    StandaloneAdapterTestAccess::prepareFailedShutdown(adapter, pipe);
    pipe.failWrites = true;
    CHECK(!StandaloneAdapterTestAccess::writeFailedShutdown(adapter));
    CHECK(pipe.terminateCalls == 0);
    StandaloneAdapterTestAccess::terminateActiveHelper(adapter);
    CHECK(pipe.terminateCalls == 0);
}

TEST_CASE("final adapter stop bounds and quarantines a helper with active cleanup") {
    auto cancellation = std::make_shared<Cancellation>();
    auto events = std::make_shared<StartupEventQueue>();
    StandaloneAdapter adapter(events, L"unused-test-path");
    StandaloneAdapterTestAccess::Pipe pipe;
    pipe.helperExited = false;
    StandaloneAdapterTestAccess::bind(adapter, 92, pipe, cancellation);
    StandaloneAdapterTestAccess::expire(pipe);
    StandaloneAdapterTestAccess::prepareFailedShutdown(adapter, pipe);
    uint32_t exitCode = UINT32_MAX;
    CHECK(!StandaloneAdapterTestAccess::stopHelper(adapter, 7, exitCode));
    CHECK(StandaloneAdapterTestAccess::lastHelperWaitMs(pipe) <= 1'000);
    CHECK(pipe.terminateCalls == 0);
    CHECK(StandaloneAdapterTestAccess::quarantined(adapter));
    const unsigned waitsBeforeRepeat = StandaloneAdapterTestAccess::helperWaitCalls(pipe);
    CHECK(!StandaloneAdapterTestAccess::stopHelper(adapter, 0, exitCode));
    CHECK(StandaloneAdapterTestAccess::helperWaitCalls(pipe) == waitsBeforeRepeat);
}

TEST_CASE("a quarantined helper never counts as exited") {
    auto events = std::make_shared<StartupEventQueue>();
    StandaloneAdapter adapter(events, L"unused-test-path");
    StandaloneAdapterTestAccess::quarantineActiveHelper(adapter);
    // Retirement polling reads running(); false would be taken as proof of exit.
    CHECK(StandaloneAdapterTestAccess::realHelperRunning(adapter));
}

TEST_CASE("cleanup deadline remains latched after pair teardown") {
    auto cancellation = std::make_shared<Cancellation>();
    auto events = std::make_shared<StartupEventQueue>();
    StandaloneAdapter adapter(events, L"unused-test-path");
    StandaloneAdapterTestAccess::Pipe pipe;
    pipe.helperExited = false;
    StandaloneAdapterTestAccess::bind(adapter, 93, pipe, cancellation);
    StandaloneAdapterTestAccess::shortCleanup(pipe);
    CHECK(StandaloneAdapterTestAccess::sendCancelThenShutdown(adapter));
    const uint64_t deadline = StandaloneAdapterTestAccess::cleanupDeadline(pipe);
    StandaloneAdapterTestAccess::advanceToCleanupDeadline(pipe);
    CHECK(StandaloneAdapterTestAccess::syntheticNow() == deadline);
    StandaloneAdapterTestAccess::finishPair(adapter, 7);
    uint32_t exitCode = UINT32_MAX;
    CHECK(!StandaloneAdapterTestAccess::stopHelper(adapter, 0, exitCode));
    CHECK(StandaloneAdapterTestAccess::lastHelperWaitMs(pipe) == 0);
}

TEST_CASE("partially delivered CANCEL crossing deadline cannot terminate helper") {
    auto cancellation = std::make_shared<Cancellation>();
    auto events = std::make_shared<StartupEventQueue>();
    StandaloneAdapter adapter(events, L"unused-test-path");
    StandaloneAdapterTestAccess::Pipe pipe;
    StandaloneAdapterTestAccess::bind(adapter, 94, pipe, cancellation);
    std::array<uint8_t, 8> hello{};
    pipe.input = frame(MOTCHI_SP_V2_HELLO_ACK, 1, 0, hello);
    StandaloneAdapterTestAccess::hello(adapter);
    pipe.input.clear(); pipe.cursor = 0;
    CHECK(StandaloneAdapterTestAccess::beginAuth(adapter));
    StandaloneAdapterTestAccess::shortCleanup(pipe);
    pipe.partialCancelWrite = true;
    StandaloneAdapterTestAccess::setHelperTerminateHook(adapter);
    StandaloneAdapterTestAccess::serviceCancel(adapter);
    CHECK(pipe.output.size() >= 7);
    CHECK(!StandaloneAdapterTestAccess::cancelSent(adapter));
    CHECK(StandaloneAdapterTestAccess::terminateCalls(pipe) == 0);
}

MOTCHI_TEST_MAIN()
