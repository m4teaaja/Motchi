// Copyright (c) 2026 The Motchi authors. MIT License.
#include "motchi/startup/launch/standalone_adapter.h"

#include <algorithm>
#include <array>
#include <bcrypt.h>
#include <chrono>
#include <cstring>
#include <sddl.h>

#include "motchi/startup_pipe_v2.h"
#include "motchi/startup_v2.h"

namespace motchi::startup::launch {
namespace {

constexpr uint32_t kPairCleanupMs = 2'000;

bool randomBytes(void* output, ULONG length) noexcept {
    return BCryptGenRandom(nullptr, static_cast<PUCHAR>(output), length, BCRYPT_USE_SYSTEM_PREFERRED_RNG) >= 0;
}

bool createProfileLease(detail::Handle& lease) noexcept {
    detail::Handle token;
    HANDLE rawToken = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &rawToken)) return false;
    token = detail::Handle(rawToken);
    DWORD needed = 0;
    (void)GetTokenInformation(token.get(), TokenUser, nullptr, 0, &needed);
    if (needed == 0) return false;
    std::vector<uint8_t> userBytes;
    try { userBytes.resize(needed); }
    catch (...) { return false; }
    if (!GetTokenInformation(token.get(), TokenUser, userBytes.data(), needed, &needed)) return false;
    auto* user = reinterpret_cast<TOKEN_USER*>(userBytes.data());
    LPWSTR sid = nullptr;
    if (!ConvertSidToStringSidW(user->User.Sid, &sid)) return false;
    std::wstring name;
    try { name = L"Global\\Motchi.Standalone.Profile1."; name += sid; }
    catch (...) { LocalFree(sid); return false; }
    LocalFree(sid);
    SetLastError(ERROR_SUCCESS);
    HANDLE event = CreateEventW(nullptr, TRUE, FALSE, name.c_str());
    if (!event) return false;
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        CloseHandle(event);
        return false;
    }
    lease = detail::Handle(event);
    return true;
}

}  // namespace

StandaloneAdapter::StandaloneAdapter(std::shared_ptr<StartupEventQueue> events, std::wstring stagingRoot) noexcept
    : events_(std::move(events)), stagingRoot_(std::move(stagingRoot)) {}

StandaloneAdapter::~StandaloneAdapter() { stop(); }

bool StandaloneAdapter::start() noexcept {
    if (!events_ || !cancellation_ || pairContext_.hostDeadlineMs <= GetTickCount64() ||
        pairContext_.hostDeadlineMs - GetTickCount64() > kOverallStartupDeadlineMs || worker_.joinable()) return false;
    if (!acquireProfileLease()) return false;
    try { worker_ = std::thread([this] { run(); }); }
    catch (...) { profileLease_ = detail::Handle{}; return false; }
    return true;
}

bool StandaloneAdapter::configure(StartupLaunchContext pairContext,
                                  std::shared_ptr<Cancellation> cancellation) noexcept {
    if (worker_.joinable() || !cancellation || pairContext.magic != kStartupContextMagic ||
        pairContext.version != kStartupHandshakeVersion || pairContext.size != sizeof(pairContext) ||
        pairContext.hostEpochStartMs == 0 || pairContext.hostDeadlineMs <= pairContext.hostEpochStartMs ||
        pairContext.hostDeadlineMs - pairContext.hostEpochStartMs > kOverallStartupDeadlineMs) return false;
    pairContext_ = pairContext;
    cancellation_ = std::move(cancellation);
    return true;
}

void StandaloneAdapter::stop() noexcept {
    {
        std::lock_guard lock(mutex_);
        stopRequested_ = true;
    }
    helper_.requestStop();
    wake_.notify_all();
    if (worker_.joinable() && worker_.get_id() != std::this_thread::get_id()) worker_.join();
    profileLease_ = detail::Handle{};
}

bool StandaloneAdapter::waitForRuntimeExit(uint32_t timeoutMs, uint32_t& exitCode) noexcept {
    std::unique_lock lock(mutex_);
    if (!wake_.wait_for(lock, std::chrono::milliseconds(timeoutMs), [this] { return runtimeFinished_; }))
        return false;
    exitCode = runtimeExitCode_;
    return true;
}

bool StandaloneAdapter::runtimeFinished() const noexcept {
    std::lock_guard lock(mutex_);
    return runtimeFinished_;
}

std::optional<AuthenticatedPipePair> StandaloneAdapter::authenticatedPair(uint64_t previousPairId) noexcept {
    std::lock_guard lock(mutex_);
    if (pairReady_ && pairReceipt_.id != 0 && pairReceipt_.id != previousPairId) return pairReceipt_;
    if (pairFailed_ && previousPairId != 0 && previousPairId == previousPairId_ && !stopRequested_) {
        restartRequested_ = true;
        wake_.notify_all();
    }
    return std::nullopt;
}

bool StandaloneAdapter::authenticateDevice(uint32_t generation, AuthenticatedPipePair pair,
                                           AuthenticationRequestMode mode, bool remember) noexcept {
    if (mode != AuthenticationRequestMode::Interactive && mode != AuthenticationRequestMode::Remembered) return false;
    {
        std::lock_guard lock(mutex_);
        if (!pairReady_ || pair.id != pairReceipt_.id || pair.major != MOTCHI_SP_V2_MAJOR ||
            pair.helloSequence != 1 || pair.firstOperationGeneration != 1) return false;
    }
    return queueCommand({CommandKind::Authenticate, generation, static_cast<uint8_t>(mode), remember, 0});
}

bool StandaloneAdapter::selectBuild(uint32_t generation, uint8_t channel) noexcept {
    if (channel < MOTCHI_STARTUP_V2_CHANNEL_STABLE || channel > MOTCHI_STARTUP_V2_CHANNEL_DEV) return false;
    return queueCommand({CommandKind::SelectBuild, generation, 0, false, channel});
}

bool StandaloneAdapter::enqueueVerifiedLaunch(uint32_t, const VerifiedHandoff&, uint64_t) noexcept {
    // V2 work is admitted by the controller and executed by dispatchVerifiedLaunch.
    return false;
}

bool StandaloneAdapter::enqueueConsumeReady(uint32_t generation, const VerifiedHandoff& handoff,
                                             uint64_t expiresMs) noexcept {
    if (!reader_ || !cancellation_ || generation == 0 || handoff.pipePairId != pairReceipt_.id ||
        GetTickCount64() >= expiresMs) return false;
    return reader_->sendOperationFrame(MOTCHI_SP_V2_CONSUME_READY, generation, *cancellation_,
                                       &HelperProcess::writeNonceCallback, &helper_);
}

void StandaloneAdapter::retireTransportAfterOutcomeRejection(uint32_t generation) noexcept {
    // This callback can run from HelperProcess::readExact while PipeV2Reader is
    // polling. Defer pair teardown until that read returns to the worker loop.
    deferredOutcomeRetirement_.request(generation);
    wake_.notify_all();
}

bool StandaloneAdapter::enqueueLaunchOutcome(uint32_t generation, uint8_t outcome) noexcept {
    if (!reader_ || !cancellation_ || generation == 0 || outcome < MOTCHI_SP_V2_OUTCOME_STARTED ||
        outcome > MOTCHI_SP_V2_OUTCOME_ABANDONED) return false;
    if (outcome == MOTCHI_SP_V2_OUTCOME_FAILED || outcome == MOTCHI_SP_V2_OUTCOME_ABANDONED) {
        // The helper clears the generation after this frame and then attempts
        // staging deletion. Drop host custody immediately before transferring
        // that cleanup opportunity; don't send while the runtime still owns it.
        stagingImage_ = VerifiedImagePin{};
        if (stagingPinReleasedTestHook_) stagingPinReleasedTestHook_(stagingPinReleasedTestContext_);
        if (runtimeRunning()) {
            (void)terminateRuntime(0);
            uint32_t ignoredExit = 0;
            if (runtimeRunning()) (void)waitRuntime(0, ignoredExit);
            if (runtimeRunning()) return false;
        }
    }
    const std::array<uint8_t, MOTCHI_SP_V2_PAYLOAD_LAUNCH_OUTCOME> payload{outcome, 0, 0, 0};
    const bool sent = reader_->sendOperationPayload(MOTCHI_SP_V2_LAUNCH_OUTCOME, generation, *cancellation_, payload,
                                                     &HelperProcess::writePayloadCallback, &helper_);
    if (sent && outcome == MOTCHI_SP_V2_OUTCOME_STARTED) startedOutcomeSent_ = true;
    if (sent && (outcome == MOTCHI_SP_V2_OUTCOME_FAILED || outcome == MOTCHI_SP_V2_OUTCOME_ABANDONED)) {
        // The helper consumes this ordered outcome as a settled failed launch,
        // clears activeGen, then accepts SHUTDOWN. A later CANCEL is ignored.
        failedOutcomeSent_ = true;
        settledErrorSeen_ = true;
        helperCleanupProof_.settledError(generation);
    }
    return sent;
}

bool StandaloneAdapter::executeVerifiedLaunch(uint32_t generation, const VerifiedHandoff& handoff,
                                              uint64_t expiresMs,
                                              const Cancellation& cancellation) noexcept {
    if (!stagingImage_.imageHandle() || stagedHandoff_.digest != handoff.digest ||
        stagedHandoff_.size != handoff.size || stagedHandoff_.nonce != handoff.nonce ||
        stagedHandoff_.pipePairId != handoff.pipePairId || !cancellation.launchAllowed(generation, expiresMs))
        return false;
    if (!runtime_.start(std::move(stagingImage_), handoff, generation, handoff.pipePairId,
                        expiresMs, cancellation, true)) return false;
    {
        // The finished latch belongs to the current runtime; an earlier attempt's
        // exit must not end a replacement.
        std::lock_guard lock(mutex_);
        runtimeFinished_ = false;
        runtimeExitCode_ = 0;
    }
    if (!events_ || !events_->postRuntimeResult(generation, handoff.nonce, true)) {
        const bool hadRuntime = runtime_.running();
        (void)runtime_.terminateStartup();
        detail::publishRuntimeFinishedIfTerminated(hadRuntime, runtime_.running(),
            [this] { publishRuntimeFinished(1); });
        return false;
    }
    return true;
}

bool StandaloneAdapter::createPair() noexcept {
    if (!makeNewPairContext()) return false;
    try { reader_ = std::make_unique<PipeV2Reader>(pairContext_.pairId); }
    catch (...) { return false; }
    if (!helper_.start(pairContext_, *reader_, *cancellation_, profileLease_.get())) {
        reader_.reset();
        return false;
    }
    helper_.setReadPoll([](void* context) noexcept {
        return !context || static_cast<StandaloneAdapter*>(context)->pumpReadOwner();
    }, this);
    helper_.setBeforeCancelWrite([](void* context) noexcept {
        return context ? static_cast<StandaloneAdapter*>(context)->beforeCancelWrite() : HelperProcess::CancelGate::Abort;
    }, this);
    const auto receipt = reader_->receipt();
    if (receipt.id != pairContext_.pairId || receipt.major != MOTCHI_SP_V2_MAJOR ||
        receipt.helloSequence != 1 || receipt.firstOperationGeneration != 1) {
        (void)helper_.terminate();
        reader_.reset();
        return false;
    }
    {
        std::lock_guard lock(mutex_);
        pairReceipt_ = receipt;
        pairReady_ = true;
        pairFailed_ = false;
        previousPairId_ = 0;
        restartRequested_ = false;
    }
    wake_.notify_all();
    return true;
}

bool StandaloneAdapter::makeNewPairContext() noexcept {
    std::array<uint8_t, 24> random{};
    if (!randomBytes(random.data(), static_cast<ULONG>(random.size()))) return false;
    uint64_t pairId = 0;
    std::memcpy(&pairId, random.data(), sizeof(pairId));
    if (pairId == 0) pairId = 1;
    if (pairSequence_ == UINT32_MAX) return false;
    ++pairSequence_;
    pairContext_.pairId = pairId;
    pairContext_.generation = pairSequence_;
    pairContext_.profile = MOTCHI_STARTUP_V2_PROFILE_STANDALONE_DEV;
    std::copy_n(random.begin() + sizeof(pairId), pairContext_.nonce.size(), pairContext_.nonce.begin());
    return pairContext_.nonce != HandoffNonce{};
}

void StandaloneAdapter::run() noexcept {
    if (!createPair()) {
        std::lock_guard lock(mutex_);
        pairFailed_ = true;
    }
    wake_.notify_all();
    for (;;) {
        Command command{};
        bool restart = false;
        bool stopping = false;
        uint32_t activeGeneration = 0;
        {
            std::unique_lock lock(mutex_);
            wake_.wait_for(lock, std::chrono::milliseconds(10), [this] {
                return stopRequested_ || restartRequested_ || pending_.kind != CommandKind::None;
            });
            stopping = stopRequested_;
            restart = restartRequested_;
            restartRequested_ = false;
            if (pending_.kind != CommandKind::None) {
                command = pending_;
                pending_ = {};
                commandActive_ = true;
            }
            activeGeneration = activeControllerGeneration_;
        }
        if (stopping) break;
        pollPendingRetirement();
        if (restart) {
            // A helper retained after a timed-out wait is released only once its exit is seen.
            uint32_t ignoredExitCode = 0;
            if (helper_.running()) (void)helper_.waitForExit(0, ignoredExitCode);
            // No new pair while earlier custody is unproven. Otherwise fall through so the
            // runtime is still polled; the next pair query asks for the restart again.
            if (!helper_.running() && !runtime_.running() && pendingRetirement_.replacementAllowed()) {
                reader_.reset();
                if (!createPair()) {
                    std::lock_guard lock(mutex_);
                    pairFailed_ = true;
                }
                continue;
            }
        }
        (void)runtime_.pollCleanup();
        if (runtime_.running()) {
            uint32_t code = 0;
            if (runtime_.waitForExit(0, code)) {
                if (!runtime_.cleanupSucceeded()) code = 1;
                std::lock_guard lock(mutex_);
                runtimeFinished_ = true;
                runtimeExitCode_ = code;
                wake_.notify_all();
            }
        }
        if (command.kind != CommandKind::None) {
            runCommand(command);
            continue;
        }
        if (activeGeneration != 0) serviceCancellation(activeGeneration);
    }
    helper_.requestStop();
    uint32_t helperExitCode = UINT32_MAX;
    const bool helperExited = stopHelperBounded(activeControllerGeneration_, helperExitCode);
    if (runtime_.running()) {
        const bool hadRuntime = runtime_.running();
        (void)runtime_.terminateStartup();
        detail::publishRuntimeFinishedIfTerminated(hadRuntime, runtime_.running(),
            [this] { publishRuntimeFinished(1); });
    }
    if (activeControllerGeneration_ != 0 && cancellation_ &&
        cancellation_->requestedGeneration() == activeControllerGeneration_) {
        finishPair(activeControllerGeneration_, true, helperExited, helperExitCode);
    }
    std::lock_guard lock(mutex_);
    pairReady_ = false;
    pairReceipt_ = {};
    if (!runtimeFinished_) {
        runtimeFinished_ = true;
        runtimeExitCode_ = 1;
    }
    wake_.notify_all();
}

void StandaloneAdapter::runCommand(Command command) noexcept {
    if (!reader_ || !pairReceipt_.id || !command.generation) {
        publishFailure(command.generation, MOTCHI_STARTUP_V2_ERR_START_FAILED, true);
        finishPair(command.generation, true);
        return;
    }
    helper_.setCancellationGeneration(command.generation);
    helperCleanupProof_.begin(command.generation);
    settledErrorSeen_ = false;
    protectedErrorAwaitingCancel_ = false;
    cancelRuntimeTerminationRequested_ = false;
    failedOutcomeSent_ = false;
    shutdownSent_ = false;
    std::array<uint8_t, MOTCHI_SP_V2_PAYLOAD_DEVICE_AUTH> auth{
        command.mode, static_cast<uint8_t>(command.remember ? 1 : 0), 0, 0};
    std::array<uint8_t, MOTCHI_SP_V2_PAYLOAD_SELECT_BUILD> select{command.channel, 0, 0, 0};
    const uint16_t type = command.kind == CommandKind::Authenticate ? MOTCHI_SP_V2_DEVICE_AUTH :
                                                                      MOTCHI_SP_V2_SELECT_BUILD;
    const bool submitted = command.kind == CommandKind::Authenticate ?
        reader_->beginOperationFrame(type, command.generation, auth, &HelperProcess::writePayloadCallback, &helper_) :
        reader_->beginOperationFrame(type, command.generation, select, &HelperProcess::writePayloadCallback, &helper_);
    if (!submitted) {
        publishFailure(command.generation, MOTCHI_STARTUP_V2_ERR_PROTOCOL_VIOLATION, false);
        finishPair(command.generation, true);
        return;
    }
    {
        std::lock_guard lock(mutex_);
        activeControllerGeneration_ = command.generation;
    }
    readFrames(command.generation, type);
    {
        std::lock_guard lock(mutex_);
        commandActive_ = false;
    }
}

void StandaloneAdapter::readFrames(uint32_t controllerGeneration, uint16_t operationType) noexcept {
    for (;;) {
        if (!reader_ || !events_) { finishPair(controllerGeneration, true); return; }
        const auto result = reader_->read(&HelperProcess::readCallback, &helper_);
        if (failedOutcomeSent_ && shutdownSent_) {
            finishPair(controllerGeneration, true);
            return;
        }
        if (deferredOutcomeRetirement_.take(controllerGeneration)) {
            finishPair(controllerGeneration, true);
            return;
        }
        if (result != PipeV2Reader::Result::Frame) {
            if (settledErrorSeen_ && helper_.cancelSent() && shutdownSent_) {
                finishPair(controllerGeneration, true);
                return;
            }
            const bool cancelPending = cancellation_ &&
                cancellation_->requestedGeneration() == controllerGeneration;
            uint32_t exitCode = 0;
            if (runtime_.running()) {
                const bool helperExited = helper_.waitForExit(kPairCleanupMs, exitCode);
                const bool relinquished = startedOutcomeSent_ && helperExited && exitCode == 0;
                if (!relinquished) {
                    const bool hadRuntime = runtime_.running();
                    (void)runtime_.terminateStartup();
                    detail::publishRuntimeFinishedIfTerminated(hadRuntime, runtime_.running(),
                        [this] { publishRuntimeFinished(1); });
                }
                finishPair(controllerGeneration, !relinquished, helperExited, exitCode);
                return;
            }
            if (!cancelPending && !settledErrorSeen_)
                publishFailure(controllerGeneration, result == PipeV2Reader::Result::VersionUnsupported ?
                    MOTCHI_STARTUP_V2_ERR_VERSION_UNSUPPORTED : MOTCHI_STARTUP_V2_ERR_PROTOCOL_VIOLATION, false);
            finishPair(controllerGeneration, cancelPending || settledErrorSeen_);
            return;
        }

        const uint16_t frameType = reader_->type();
        const auto decoded = reader_->decodedEvent();
        if (!decoded) {
            publishFailure(controllerGeneration, MOTCHI_STARTUP_V2_ERR_PROTOCOL_VIOLATION, false);
            finishPair(controllerGeneration, true);
            return;
        }
        CustodyReceipt custody{};
        if (frameType == MOTCHI_SP_V2_ARTIFACT_READY) {
            stagedHandoff_ = decoded->handoff;
        } else if (frameType == MOTCHI_SP_V2_READY_CONSUMED) {
            VerifiedImagePin pin;
            const uint64_t ttlDeadline = stagedHandoff_.publishedMs <=
                UINT64_MAX - stagedHandoff_.validForMs ?
                stagedHandoff_.publishedMs + stagedHandoff_.validForMs : 0;
            const uint64_t stageDeadline = std::min({stagedHandoff_.signedDeadlineMs, ttlDeadline,
                                                      pairContext_.hostDeadlineMs});
            if (decoded->nonce != stagedHandoff_.nonce || stagedHandoff_.pipePairId != pairReceipt_.id ||
                !VerifiedImagePin::open(stagingRoot_, stagedHandoff_, pin) ||
                stageDeadline == 0 || GetTickCount64() >= stageDeadline ||
                cancellation_->requestedGeneration() == controllerGeneration) {
                publishFailure(controllerGeneration, MOTCHI_STARTUP_V2_ERR_STAGING_FAILED, true);
                finishPair(controllerGeneration, true);
                return;
            }
            uint64_t lease = makeLeaseId();
            if (lease == 0) {
                publishFailure(controllerGeneration, MOTCHI_STARTUP_V2_ERR_STAGING_FAILED, true);
                finishPair(controllerGeneration, true);
                return;
            }
            stagingImage_ = std::move(pin);
            custody = {controllerGeneration, stagedHandoff_.nonce, pairReceipt_.id, lease};
        }
        if (!reader_->post(*events_, custody)) {
            publishFailure(controllerGeneration, MOTCHI_STARTUP_V2_ERR_PROTOCOL_VIOLATION, false);
            finishPair(controllerGeneration, true);
            return;
        }

        if (operationType == MOTCHI_SP_V2_DEVICE_AUTH && frameType == MOTCHI_SP_V2_DEVICE_ENTITLEMENTS) {
            if (!helper_.cancelSent() || !cancellation_ ||
                cancellation_->requestedGeneration() != controllerGeneration) return;
            // CANCEL may have been written from the read callback while this
            // final auth frame was being assembled. Keep the sole reader alive
            // until the matching ACK or the original cleanup deadline.
            operationType = 0;
            continue;
        }
        if (frameType == MOTCHI_SP_V2_ERROR) {
            const auto errorCode = decoded->error.code;
            if (errorCode == MOTCHI_STARTUP_V2_ERR_STAGING_FAILED &&
                decoded->protocolState == MOTCHI_STARTUP_V2_STATE_CANCELLING) {
                publishFailure(controllerGeneration, errorCode, false);
                finishPair(controllerGeneration, true);
                return;
            }
            if (errorCode == MOTCHI_STARTUP_V2_ERR_SESSION_EXPIRED) {
                protectedErrorAwaitingCancel_ = true;
            } else {
                settledErrorSeen_ = true;
                helperCleanupProof_.settledError(controllerGeneration);
            }
            if (helper_.cancelSent() && settledErrorSeen_) {
                if (!shutdownSent_ && reader_->sendShutdownFrame(&HelperProcess::writePayloadCallback, &helper_)) {
                    shutdownSent_ = true;
                    helperCleanupProof_.shutdownSent(controllerGeneration);
                }
                operationType = 0;
                continue;
            }
            return;
        }
        if (frameType == MOTCHI_SP_V2_CANCELLED) {
            const auto deadline = cancellation_ ? cancellation_->retirementDeadline(controllerGeneration) : 0;
            helperCleanupProof_.cancelled(controllerGeneration, reader_->correlatedCancel(),
                deadline != 0 && decoded->receivedMs < deadline);
            // The helper keeps serving after CANCELLED. Only now is it safe to
            // request its clean exit; SHUTDOWN before this ACK can strand proof.
            if (!shutdownSent_ &&
                detail::nextHelperControlFrame(false, reader_->correlatedCancel(), helper_.cancelSent()) ==
                    detail::HelperControlFrame::Shutdown &&
                reader_->sendShutdownFrame(&HelperProcess::writePayloadCallback, &helper_)) {
                shutdownSent_ = true;
                helperCleanupProof_.shutdownSent(controllerGeneration);
            }
            finishPair(controllerGeneration, true);
            return;
        }
        if (frameType == MOTCHI_SP_V2_ARTIFACT_READY) operationType = MOTCHI_SP_V2_SELECT_BUILD;
    }
}

void StandaloneAdapter::finishPair(uint32_t controllerGeneration, bool retired, bool helperAlreadyExited,
                                   uint32_t helperExitCode) noexcept {
    bool hostExited = !runtimeRunning();
    if (retired && !hostExited) {
        if (!(cancellation_ && cancellation_->requestedGeneration() == controllerGeneration &&
              cancelRuntimeTerminationRequested_)) {
            const bool hadRuntime = runtimeRunning();
            hostExited = terminateRuntime(2'000);
            detail::publishRuntimeFinishedIfTerminated(hadRuntime, runtimeRunning(),
                [this] { publishRuntimeFinished(1); });
        }
        hostExited = hostExited || !runtimeRunning();
    }
    if (!hostExited) hostExited = !runtimeRunning();
    uint32_t exitCode = 0;
    bool helperExited = helperAlreadyExited;
    if (helperAlreadyExited) exitCode = helperExitCode;
    else {
        uint32_t waitMs = kPairCleanupMs;
        if (helper_.cancelSent() && cancellation_ && controllerGeneration != 0) {
            const uint64_t deadline = cancellation_->retirementDeadline(controllerGeneration);
            const uint64_t now = GetTickCount64();
            waitMs = deadline > now ? static_cast<uint32_t>(std::min<uint64_t>(waitMs, deadline - now)) : 0;
        }
        if (controllerGeneration != 0 && cancellation_)
            waitMs = cleanupWaitMs(controllerGeneration, waitMs);
        helperExited = waitHelper(waitMs, exitCode);
    }
    if (!helperExited && !helper_.cleanupMayBeActive() &&
        !(cancellation_ && controllerGeneration != 0 &&
          cancellation_->requestedGeneration() == controllerGeneration)) {
        helperExited = terminateHelper();
        if (helperExited) exitCode = UINT32_MAX;  // A forced exit is not clean SHUTDOWN proof.
    }
    if (controllerGeneration != 0 && startedOutcomeSent_)
        helperCleanupProof_.successfulHandoffExit(controllerGeneration, helperExited, exitCode);
    if (controllerGeneration != 0)
        helperCleanupProof_.processExit(controllerGeneration, helperExited, exitCode);
    if (!retired && startedOutcomeSent_ && helperExited && exitCode == 0) {
        runtime_.allowScopedCleanup();
    }
    stagingImage_ = VerifiedImagePin{};
    stagedHandoff_ = {};
    if (retired && cancellation_ && controllerGeneration != 0) {
        pendingRetirement_.begin(controllerGeneration, helperExited,
                                  hostExited && runtimeCleanupSucceeded(), helperCleanupProof_.cleanupProven());
        pollPendingRetirement();
    }
    {
        std::lock_guard lock(mutex_);
        if (pairReceipt_.id != 0) previousPairId_ = pairReceipt_.id;
        pairReceipt_ = {};
        pairReady_ = false;
        pairFailed_ = true;
        activeControllerGeneration_ = 0;
        commandActive_ = false;
    }
    startedOutcomeSent_ = false;
    wake_.notify_all();
}

void StandaloneAdapter::pollPendingRetirement() noexcept {
    const uint32_t generation = pendingRetirement_.generation();
    if (generation == 0) return;
    bool helperRetired = !helper_.running();
    if (!helperRetired) {
        uint32_t ignoredExitCode = 0;
        helperRetired = helper_.waitForExit(0, ignoredExitCode);
    }
    bool hostRetired = !runtime_.running() && runtime_.cleanupSucceeded();
    if (!hostRetired) {
        uint32_t ignoredExitCode = 0;
        if (runtime_.running() && runtime_.waitForExit(0, ignoredExitCode)) {
            if (!runtime_.cleanupSucceeded()) ignoredExitCode = 1;
            publishRuntimeFinished(ignoredExitCode);
        }
        (void)runtime_.pollCleanup();
        hostRetired = !runtime_.running() && runtime_.cleanupSucceeded();
    }
    pendingRetirement_.update(generation, helperRetired, hostRetired, helperCleanupProof_.cleanupProven());
    if (cancellation_) (void)pendingRetirement_.publishWhenRequested(cancellation_->requestedGeneration(),
        [this](uint32_t value) { cancellation_->recordHelperRetirement(value); },
        [this](uint32_t value) { cancellation_->recordHostRetirement(value); });
}

void StandaloneAdapter::publishRuntimeFinished(uint32_t exitCode) noexcept {
    std::lock_guard lock(mutex_);
    runtimeFinished_ = true;
    runtimeExitCode_ = exitCode;
    wake_.notify_all();
}

void StandaloneAdapter::publishFailure(uint32_t generation, uint16_t code, bool retryable) noexcept {
    if (!events_ || generation == 0) return;
    ProviderEvent event;
    event.kind = EventKind::Failed;
    event.generation = generation;
    event.pipePairId = pairReceipt_.id;
    event.error = {code, retryable, Stage::None};
    (void)events_->post(event);
}

bool StandaloneAdapter::pumpReadOwner() noexcept {
    const uint32_t generation = activeControllerGeneration_;
    if (events_) (void)dispatchConsumeReady(*events_);
    (void)dispatchVerifiedLaunch(events_.get());
    (void)dispatchLaunchOutcome();
    if (generation != 0 && failedOutcomeSent_ && !shutdownSent_ && reader_ &&
        reader_->sendShutdownFrame(&HelperProcess::writePayloadCallback, &helper_)) {
        shutdownSent_ = true;
        helperCleanupProof_.shutdownSent(generation);
    }
    if (generation != 0 && failedOutcomeSent_ && shutdownSent_) return true;
    return generation == 0 || !deferredOutcomeRetirement_.requested(generation);
}

HelperProcess::CancelGate StandaloneAdapter::beforeCancelWrite() noexcept {
    if (failedOutcomeSent_) return HelperProcess::CancelGate::Settled;
    if (!cancellation_ || activeControllerGeneration_ == 0) return HelperProcess::CancelGate::Abort;
    const uint64_t deadline = cancellation_->retirementDeadline(activeControllerGeneration_);
    if (deadline == 0) return HelperProcess::CancelGate::Abort;
    if (cancelWriteGeneration_ != activeControllerGeneration_) {
        cancelWriteGeneration_ = activeControllerGeneration_;
        cancelWriteGate_.begin(deadline);
    }
    stagingImage_ = VerifiedImagePin{};
    const bool hadRuntime = runtimeRunning();
    if (hadRuntime && !cancelRuntimeTerminationRequested_) {
        cancelRuntimeTerminationRequested_ = true;
        (void)terminateRuntime(0);
    }
    uint32_t ignoredExit = 0;
    if (runtimeRunning()) (void)waitRuntime(0, ignoredExit);
    detail::publishRuntimeFinishedIfTerminated(hadRuntime, runtimeRunning(),
        [this] { publishRuntimeFinished(1); });
    // The staging pin is dropped above. An exited runtime has released its image
    // pin: scoped retention is only authorized after a started outcome.
    if (GetTickCount64() >= deadline) return HelperProcess::CancelGate::Abort;
    if (!runtimeRunning()) return HelperProcess::CancelGate::Write;
    return HelperProcess::CancelGate::Wait;
}

bool StandaloneAdapter::helperRunning() const noexcept {
    return processTestHooks_.helperRunning ? processTestHooks_.helperRunning(processTestHooks_.context) : helper_.running();
}
bool StandaloneAdapter::waitHelper(uint32_t timeoutMs, uint32_t& exitCode) noexcept {
    return processTestHooks_.helperWait ? processTestHooks_.helperWait(processTestHooks_.context, timeoutMs, exitCode) :
                                          helper_.waitForExit(timeoutMs, exitCode);
}
uint32_t StandaloneAdapter::cleanupWaitMs(uint32_t generation, uint32_t maximumMs) const noexcept {
    if (!cancellation_ || generation == 0 || cancellation_->requestedGeneration() != generation)
        return maximumMs;
    const uint64_t deadline = cancellation_->retirementDeadline(generation);
    if (deadline == 0) return 0;
    const uint64_t now = cancellation_->monotonicNowMs();
    return static_cast<uint32_t>(std::min<uint64_t>(maximumMs, deadline > now ? deadline - now : 0));
}
bool StandaloneAdapter::stopHelperBounded(uint32_t generation, uint32_t& exitCode) noexcept {
    const uint32_t waitMs = generation != 0 ? cleanupWaitMs(generation, kPairCleanupMs) : kPairCleanupMs;
    bool exited = waitHelper(waitMs, exitCode);
    const bool cleanupMayBeActive = helper_.cleanupMayBeActive() ||
        (cancellation_ && generation != 0 && cancellation_->requestedGeneration() == generation);
    if (!exited && !cleanupMayBeActive) exited = terminateHelper();
    if (!exited && cleanupMayBeActive) helper_.quarantine();
    return exited;
}
bool StandaloneAdapter::terminateHelper() noexcept {
    return processTestHooks_.helperTerminate ? processTestHooks_.helperTerminate(processTestHooks_.context) : helper_.terminate();
}
bool StandaloneAdapter::runtimeRunning() const noexcept {
    return processTestHooks_.runtimeRunning ? processTestHooks_.runtimeRunning(processTestHooks_.context) : runtime_.running();
}
bool StandaloneAdapter::runtimeCleanupSucceeded() const noexcept {
    return processTestHooks_.runtimeCleanup ? processTestHooks_.runtimeCleanup(processTestHooks_.context) : runtime_.cleanupSucceeded();
}
bool StandaloneAdapter::waitRuntime(uint32_t timeoutMs, uint32_t& exitCode) noexcept {
    return processTestHooks_.runtimeWait ? processTestHooks_.runtimeWait(processTestHooks_.context, timeoutMs, exitCode) :
                                          runtime_.waitForExit(timeoutMs, exitCode);
}
bool StandaloneAdapter::terminateRuntime(uint32_t waitMs) noexcept {
    return processTestHooks_.runtimeTerminate ? processTestHooks_.runtimeTerminate(processTestHooks_.context, waitMs) :
                                               runtime_.terminateStartup(waitMs);
}

void StandaloneAdapter::serviceCancellation(uint32_t generation) noexcept {
    if (!reader_ || !cancellation_ || cancellation_->requestedGeneration() != generation) return;
    helper_.setCancellationGeneration(generation);
    if (helper_.cancelSent()) {
        // A frame callback may have returned after sending CANCEL (for
        // example, a racing ERROR). Resume the same reader owner to drain ACK.
        readFrames(generation, 0);
        return;
    }
    if (failedOutcomeSent_) {
        if (!shutdownSent_ && reader_->sendShutdownFrame(&HelperProcess::writePayloadCallback, &helper_)) {
            shutdownSent_ = true;
            helperCleanupProof_.shutdownSent(generation);
            finishPair(generation, true);
        } else finishPair(generation, true);
        return;
    }
    const auto gate = beforeCancelWrite();
    if (gate == HelperProcess::CancelGate::Abort) {
        finishPair(generation, true);
        return;
    }
    if (gate != HelperProcess::CancelGate::Write) return;
    const bool sent = reader_->sendOperationFrame(MOTCHI_SP_V2_CANCEL, generation,
        *cancellation_, &HelperProcess::writeNonceCallback, &helper_);
    if (sent && settledErrorSeen_) {
        if (reader_->sendShutdownFrame(&HelperProcess::writePayloadCallback, &helper_)) {
            shutdownSent_ = true;
            helperCleanupProof_.shutdownSent(generation);
        } else {
            finishPair(generation, true);
            return;
        }
    }
    if (sent) readFrames(generation, 0);
    else finishPair(generation, true);
}

bool StandaloneAdapter::queueCommand(Command command) noexcept {
    if (command.generation == 0) return false;
    {
        std::lock_guard lock(mutex_);
        if (stopRequested_ || !pairReady_ || pending_.kind != CommandKind::None || commandActive_) return false;
        pending_ = command;
    }
    wake_.notify_all();
    return true;
}

uint64_t StandaloneAdapter::makeLeaseId() noexcept {
    uint64_t lease = 0;
    if (!randomBytes(&lease, sizeof(lease))) return 0;
    return lease == 0 ? 1 : lease;
}

bool StandaloneAdapter::acquireProfileLease() noexcept {
    if (profileLease_) return true;
    return createProfileLease(profileLease_);
}

}  // namespace motchi::startup::launch
