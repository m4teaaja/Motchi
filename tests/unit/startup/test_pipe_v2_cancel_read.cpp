// Copyright (c) 2026 The Motchi authors. MIT License.
#include <algorithm>
#include <array>
#include <cstdint>
#include <span>
#include <vector>

#include "motchi/startup/controller.h"
#include "motchi/startup/launch/adapter_custody.h"
#include "motchi/startup/launch/helper_process.h"
#include "motchi/startup/pipe_v2_reader.h"
#include "../model/motchi_test.h"

using namespace motchi::startup;

namespace motchi::startup::launch {
struct HelperProcessTestAccess {
    static void bind(HelperProcess& helper, PipeV2Reader& reader, Cancellation& cancellation,
                     HelperProcess::ReadChunk read, HelperProcess::WriteChunk write, void* context) noexcept {
        helper.reader_ = &reader;
        helper.cancellation_ = &cancellation;
        helper.generation_ = 1;
        helper.deadline_ = UINT64_MAX;
        helper.testRead_ = read;
        helper.testWrite_ = write;
        helper.testIoContext_ = context;
    }
};
}  // namespace motchi::startup::launch

namespace {

uint64_t clockNow() noexcept { return 100; }

struct FixtureProvider final : motchi::startup::Provider, motchi::startup::VerifiedLaunchAdapter {
    bool beginAuthentication(uint32_t) noexcept override { return true; }
    std::optional<AuthenticatedPipePair> authenticatedPair(uint64_t previous) noexcept override {
        return AuthenticatedPipePair{previous + 1, MOTCHI_SP_V2_MAJOR, 1, 1};
    }
    bool authenticateDevice(uint32_t, AuthenticatedPipePair, AuthenticationRequestMode, bool) noexcept override {
        return true;
    }
    bool selectBuild(uint32_t, uint8_t) noexcept override { return true; }
    bool enqueueVerifiedLaunch(uint32_t, const VerifiedHandoff&, uint64_t) noexcept override { return true; }
    void retireTransportAfterOutcomeRejection(uint32_t) noexcept override {}
};

struct FakePipe {
    std::vector<uint8_t> input;
    size_t cursor = 0;
    size_t chunk = 8;
    std::vector<uint8_t> output;
    unsigned polls = 0;
    unsigned gatePolls = 0;
    bool exitAccepted = false;
    uint32_t cancelGeneration = 0;
    StartupController* controller = nullptr;
};

bool readChunk(void* context, std::span<uint8_t> output, size_t& count) noexcept {
    auto& pipe = *static_cast<FakePipe*>(context);
    count = std::min({output.size(), pipe.chunk, pipe.input.size() - pipe.cursor});
    if (count == 0) return false;
    std::copy_n(pipe.input.begin() + static_cast<std::ptrdiff_t>(pipe.cursor), count, output.begin());
    pipe.cursor += count;
    return true;
}

bool writeChunk(void* context, std::span<const uint8_t> bytes) noexcept {
    auto& pipe = *static_cast<FakePipe*>(context);
    pipe.output.insert(pipe.output.end(), bytes.begin(), bytes.end());
    return true;
}

bool pollOwner(void* context) noexcept {
    auto& pipe = *static_cast<FakePipe*>(context);
    if (++pipe.polls == 2) {
        pipe.exitAccepted = pipe.controller->exit();
        (void)pipe.controller->hostOutcome();
    }
    pipe.cancelGeneration = pipe.controller->cancellation()->requestedGeneration();
    return true;
}

motchi::startup::launch::HelperProcess::CancelGate pinGate(void* context) noexcept {
    return ++static_cast<FakePipe*>(context)->gatePolls >= 2 ?
        motchi::startup::launch::HelperProcess::CancelGate::Write :
        motchi::startup::launch::HelperProcess::CancelGate::Wait;
}

std::vector<uint8_t> frame(uint16_t type, uint32_t seq, uint32_t generation,
                           std::span<const uint8_t> payload = {}) {
    std::vector<uint8_t> bytes(MOTCHI_SP_V2_HEADER_SIZE + payload.size());
    bytes[0] = 'M'; bytes[1] = 'T'; bytes[2] = 'S'; bytes[3] = 'P';
    bytes[4] = MOTCHI_SP_V2_MAJOR; bytes[5] = MOTCHI_SP_V2_MINOR;
    auto put = [&](size_t offset, size_t width, uint32_t value) {
        for (size_t i = 0; i < width; ++i) bytes[offset + i] = static_cast<uint8_t>(value >> (i * 8));
    };
    put(MOTCHI_SP_V2_OFFSET_TYPE, 2, type);
    put(MOTCHI_SP_V2_OFFSET_SEQUENCE, 4, seq);
    put(MOTCHI_SP_V2_OFFSET_GENERATION, 4, generation);
    put(MOTCHI_SP_V2_OFFSET_PAYLOAD_LENGTH, 4, static_cast<uint32_t>(payload.size()));
    std::copy(payload.begin(), payload.end(), bytes.begin() + MOTCHI_SP_V2_HEADER_SIZE);
    return bytes;
}

std::vector<uint16_t> outputTypes(std::span<const uint8_t> bytes) {
    std::vector<uint16_t> result;
    size_t at = 0;
    while (at + MOTCHI_SP_V2_HEADER_SIZE <= bytes.size()) {
        const uint16_t type = static_cast<uint16_t>(bytes[at + MOTCHI_SP_V2_OFFSET_TYPE] |
            (static_cast<uint16_t>(bytes[at + MOTCHI_SP_V2_OFFSET_TYPE + 1]) << 8));
        uint32_t size = 0;
        for (size_t i = 0; i < 4; ++i)
            size |= static_cast<uint32_t>(bytes[at + MOTCHI_SP_V2_OFFSET_PAYLOAD_LENGTH + i]) << (8 * i);
        if (size > bytes.size() - at - MOTCHI_SP_V2_HEADER_SIZE) break;
        result.push_back(type);
        at += MOTCHI_SP_V2_HEADER_SIZE + size;
    }
    return result;
}

void replaceInput(FakePipe& pipe, std::vector<uint8_t> bytes) {
    pipe.input = std::move(bytes);
    pipe.cursor = 0;
}

}  // namespace

TEST_CASE("startup V2 read callback sends one gated CANCEL without losing a split frame") {
    FixtureProvider provider;
    StartupController controller(provider, clockNow, &provider);
    CHECK(controller.setAuthenticationRequest(AuthenticationRequestMode::Interactive, false));
    CHECK(controller.begin());

    PipeV2Reader reader(controller.pipePairId(), clockNow);
    FakePipe pipe;
    pipe.controller = &controller;
    replaceInput(pipe, frame(MOTCHI_SP_V2_HELLO_ACK, 1, 0, std::array<uint8_t, 8>{}));
    motchi::startup::launch::HelperProcess helper;
    motchi::startup::launch::HelperProcessTestAccess::bind(helper, reader, *controller.cancellation(),
                                                  readChunk, writeChunk, &pipe);
    CHECK(reader.read(&motchi::startup::launch::HelperProcess::readCallback, &helper) == PipeV2Reader::Result::Frame);
    const std::array<uint8_t, MOTCHI_SP_V2_PAYLOAD_DEVICE_AUTH> request{
        MOTCHI_STARTUP_V2_REQUEST_INTERACTIVE, 0, 0, 0};
    CHECK(reader.beginOperationFrame(MOTCHI_SP_V2_DEVICE_AUTH, controller.generation(), request,
        &motchi::startup::launch::HelperProcess::writePayloadCallback, &helper));
    pipe.output.clear();

    constexpr std::array<uint8_t, 3> grants{MOTCHI_STARTUP_V2_RESULT_BROWSER_FLOW_COMPLETED, 1,
                                             MOTCHI_STARTUP_V2_CHANNEL_STABLE};
    replaceInput(pipe, frame(MOTCHI_SP_V2_DEVICE_ENTITLEMENTS, 2, 1, grants));
    helper.setReadPoll(pollOwner, &pipe);
    helper.setBeforeCancelWrite(pinGate, &pipe);
    CHECK(reader.read(&motchi::startup::launch::HelperProcess::readCallback, &helper) == PipeV2Reader::Result::Frame);
    CHECK(reader.type() == MOTCHI_SP_V2_DEVICE_ENTITLEMENTS);
    CHECK(pipe.polls >= 3);
    CHECK(pipe.exitAccepted);
    CHECK(pipe.cancelGeneration == controller.generation());
    CHECK(pipe.gatePolls >= 2);
    CHECK(helper.cancelSent());
    CHECK(motchi::startup::launch::detail::nextHelperControlFrame(false, false, helper.cancelSent()) ==
          motchi::startup::launch::detail::HelperControlFrame::None);
    CHECK(outputTypes(pipe.output) == std::vector<uint16_t>{MOTCHI_SP_V2_CANCEL});

    replaceInput(pipe, frame(MOTCHI_SP_V2_CANCELLED, 3, 1));
    CHECK(reader.read(&motchi::startup::launch::HelperProcess::readCallback, &helper) == PipeV2Reader::Result::Frame);
    CHECK(reader.type() == MOTCHI_SP_V2_CANCELLED);
    CHECK(reader.correlatedCancel());
    CHECK(motchi::startup::launch::detail::nextHelperControlFrame(false, reader.correlatedCancel(),
          helper.cancelSent()) == motchi::startup::launch::detail::HelperControlFrame::Shutdown);
    CHECK(reader.sendShutdownFrame(&motchi::startup::launch::HelperProcess::writePayloadCallback, &helper));
    CHECK(outputTypes(pipe.output) == (std::vector<uint16_t>{MOTCHI_SP_V2_CANCEL, MOTCHI_SP_V2_SHUTDOWN}));
}

TEST_CASE("startup V2 settled ERROR sends SHUTDOWN and clean exit permits Retry") {
    FixtureProvider provider;
    StartupController controller(provider, clockNow, &provider);
    CHECK(controller.setAuthenticationRequest(AuthenticationRequestMode::Interactive, false));
    CHECK(controller.begin());
    PipeV2Reader reader(controller.pipePairId(), clockNow);
    FakePipe pipe;
    replaceInput(pipe, frame(MOTCHI_SP_V2_HELLO_ACK, 1, 0, std::array<uint8_t, 8>{}));
    motchi::startup::launch::HelperProcess helper;
    motchi::startup::launch::HelperProcessTestAccess::bind(helper, reader, *controller.cancellation(),
                                                  readChunk, writeChunk, &pipe);
    CHECK(reader.read(&motchi::startup::launch::HelperProcess::readCallback, &helper) == PipeV2Reader::Result::Frame);
    CHECK(reader.beginOperation(controller.generation()) == 1);
    pipe.output.clear();
    std::array<uint8_t, MOTCHI_SP_V2_PAYLOAD_ERROR> error{};
    error[0] = static_cast<uint8_t>(MOTCHI_STARTUP_V2_ERR_NETWORK_UNREACHABLE);
    error[1] = static_cast<uint8_t>(MOTCHI_STARTUP_V2_ERR_NETWORK_UNREACHABLE >> 8);
    error[2] = 1;
    error[3] = MOTCHI_STARTUP_V2_STATE_AUTHENTICATING;
    replaceInput(pipe, frame(MOTCHI_SP_V2_ERROR, 2, 1, error));
    CHECK(reader.read(&motchi::startup::launch::HelperProcess::readCallback, &helper) == PipeV2Reader::Result::Frame);
    CHECK(reader.type() == MOTCHI_SP_V2_ERROR);
    CHECK(motchi::startup::launch::detail::nextHelperControlFrame(true, false, false) ==
          motchi::startup::launch::detail::HelperControlFrame::Shutdown);
    CHECK(reader.sendShutdownFrame(&motchi::startup::launch::HelperProcess::writePayloadCallback, &helper));
    CHECK(outputTypes(pipe.output) == std::vector<uint16_t>{MOTCHI_SP_V2_SHUTDOWN});

    motchi::startup::launch::detail::HelperCleanupProof proof;
    proof.begin(controller.generation());
    proof.settledError(controller.generation());
    proof.shutdownSent(controller.generation());
    proof.processExit(controller.generation(), true, 0);
    CHECK(proof.helperRetired());
    CHECK(controller.failed(controller.generation(),
        {MOTCHI_STARTUP_V2_ERR_NETWORK_UNREACHABLE, true, Stage::None}) == EventResult::Applied);
    controller.cancellation()->recordHelperRetirement(controller.generation());
    controller.cancellation()->recordHostRetirement(controller.generation());
    (void)controller.poll();
    CHECK(controller.retryAvailable());
    CHECK(controller.retry());
    CHECK(controller.generation() == 2);
}

MOTCHI_TEST_MAIN()
