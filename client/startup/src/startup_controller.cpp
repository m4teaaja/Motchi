#include "motchi/startup/controller.h"
#include "motchi/startup_pipe_v2.h"
#include "startup_validation.h"

#include <algorithm>
#include <chrono>

namespace motchi::startup {
namespace {
constexpr UINT kProviderEventMessage = WM_APP + 0x282;

bool validError(Error error) noexcept {
    if (error.stage != Stage::None && error.stage != Stage::VerifyMetadata && error.stage != Stage::Download &&
        error.stage != Stage::VerifyArtifact) return false;
    switch (error.code) {
        case MOTCHI_STARTUP_ERR_PROTOCOL_VIOLATION: case MOTCHI_STARTUP_ERR_VERSION_UNSUPPORTED:
        case MOTCHI_STARTUP_ERR_INVALID_INPUT: case MOTCHI_STARTUP_ERR_AUTHENTICATION_FAILED:
        case MOTCHI_STARTUP_ERR_SESSION_EXPIRED: case MOTCHI_STARTUP_ERR_NOT_ENTITLED:
        case MOTCHI_STARTUP_ERR_ENTITLEMENT_WITHDRAWN: case MOTCHI_STARTUP_ERR_NETWORK_UNREACHABLE:
        case MOTCHI_STARTUP_ERR_TLS_IDENTITY: case MOTCHI_STARTUP_ERR_NETWORK_TIMEOUT:
        case MOTCHI_STARTUP_ERR_REDIRECT_REFUSED: case MOTCHI_STARTUP_ERR_RESPONSE_TOO_LARGE:
        case MOTCHI_STARTUP_ERR_TRUNCATED_RESPONSE: case MOTCHI_STARTUP_ERR_RATE_LIMITED:
        case MOTCHI_STARTUP_ERR_SERVICE_UNAVAILABLE: case MOTCHI_STARTUP_ERR_UNEXPECTED_STATUS:
        case MOTCHI_STARTUP_ERR_METADATA_INVALID: case MOTCHI_STARTUP_ERR_METADATA_EXPIRED:
        case MOTCHI_STARTUP_ERR_ROLLBACK_DETECTED: case MOTCHI_STARTUP_ERR_NO_COMPATIBLE_TARGET:
        case MOTCHI_STARTUP_ERR_ARTIFACT_SIZE_MISMATCH: case MOTCHI_STARTUP_ERR_ARTIFACT_DIGEST_MISMATCH:
        case MOTCHI_STARTUP_ERR_STAGING_FAILED: case MOTCHI_STARTUP_ERR_ALREADY_RUNNING:
        case MOTCHI_STARTUP_ERR_CANCELLED: case MOTCHI_STARTUP_ERR_START_FAILED:
        case MOTCHI_STARTUP_ERR_READINESS_TIMEOUT:
        case MOTCHI_STARTUP_ERR_INTERNAL: return true;
        default: return false;
    }
}

bool retryable(uint16_t code) noexcept {
    switch (code) {
        case MOTCHI_STARTUP_ERR_AUTHENTICATION_FAILED: case MOTCHI_STARTUP_ERR_SESSION_EXPIRED:
        case MOTCHI_STARTUP_ERR_NETWORK_UNREACHABLE: case MOTCHI_STARTUP_ERR_NETWORK_TIMEOUT:
        case MOTCHI_STARTUP_ERR_TRUNCATED_RESPONSE: case MOTCHI_STARTUP_ERR_RATE_LIMITED:
        case MOTCHI_STARTUP_ERR_SERVICE_UNAVAILABLE: case MOTCHI_STARTUP_ERR_ARTIFACT_SIZE_MISMATCH:
        case MOTCHI_STARTUP_ERR_ARTIFACT_DIGEST_MISMATCH: case MOTCHI_STARTUP_ERR_STAGING_FAILED:
        case MOTCHI_STARTUP_ERR_CANCELLED: case MOTCHI_STARTUP_ERR_START_FAILED:
        case MOTCHI_STARTUP_ERR_READINESS_TIMEOUT: return true;
        default: return false;
    }
}
}  // namespace

bool validStartupError(Error error) noexcept {
    return validError(error) && error.retryable == retryable(error.code);
}

uint64_t startupMonotonicMs() noexcept {
    return GetTickCount64();
}

bool StartupEventQueue::attach(HWND window) noexcept {
    if (!IsWindow(window)) return false;
    std::lock_guard lock(mutex_);
    if (window_ && window_ != window) return false;
    window_ = window;
    return true;
}

void StartupEventQueue::setGenerationFloor(uint32_t generation) noexcept {
    std::lock_guard lock(mutex_);
    if (generation <= generationFloor_) return;
    generationFloor_ = generation;
    size_t kept = 0;
    for (size_t i = 0; i < count_; ++i) {
        if (queue_[i].first.generation >= generationFloor_) queue_[kept++] = queue_[i];
    }
    count_ = kept;
}

void StartupEventQueue::bindPair(uint64_t pairId) noexcept {
    std::lock_guard lock(mutex_);
    if (activePair_ == pairId) return;
    if (activePair_ && retiredPairCount_ < retiredPairs_.size()) retiredPairs_[retiredPairCount_++] = activePair_;
    activePair_ = pairId;
    size_t kept = 0;
    for (size_t i = 0; i < count_; ++i) {
        if (!retiredPair(queue_[i].first.pipePairId)) queue_[kept++] = queue_[i];
    }
    count_ = kept;
}

bool StartupEventQueue::retiredPair(uint64_t pairId) const noexcept {
    const auto end = retiredPairs_.begin() + retiredPairCount_;
    return std::find(retiredPairs_.begin(), end, pairId) != end;
}

bool Cancellation::acknowledge(uint32_t generation) noexcept {
    if (pipeV2StrictAck_.load()) return false;
    return acceptCancelledFrame(generation, clockNow());
}

bool Cancellation::acceptCancelledFrame(uint32_t generation, uint64_t atMs) noexcept {
    if (generation == 0) return false;
    const uint64_t deadline = retirementDeadline(generation);
    if (deadline == 0 || (pipeV2StrictAck_ && atMs >= deadline)) return false;
    std::lock_guard lock(proofMutex_);
    if (lifecycle_.load().generation() != generation || acknowledgedProof_.generation >= generation) return false;
    acknowledgedProof_ = {generation, atMs};
    return true;
}

uint32_t Cancellation::requestedGeneration() const noexcept {
    const auto state = lifecycle_.load();
    return state.retired() ? state.generation() : 0;
}

uint64_t Cancellation::retirementDeadline(uint32_t generation) const noexcept {
    const auto state = lifecycle_.load();
    if (!state.retired() || state.generation() != generation) return 0;
    return deadlineMs_.load() - (state.cleanupOffset() - 1);
}

bool Cancellation::launchAllowed(uint32_t generation, uint64_t expiresMs) const noexcept {
    const uint64_t now = clockNow();
    const auto state = lifecycle_.load();
    return state.generation() == generation && state.decision() == Decision::LaunchAdmitted &&
           now < std::min(expiresMs, deadlineMs_.load());
}

bool Cancellation::readinessAllowed(uint32_t generation) const noexcept {
    const uint64_t now = clockNow();
    const auto state = lifecycle_.load();
    const uint64_t deadline = deadlineMs_.load();
    return state.generation() == generation && state.decision() == Decision::LaunchAdmitted &&
           deadline != 0 && now < deadline;
}

bool Cancellation::consumeAllowed(uint32_t generation, uint64_t expiresMs) const noexcept {
    const uint64_t now = clockNow();
    const auto state = lifecycle_.load();
    return state.generation() == generation && state.decision() == Decision::Pending &&
           now < std::min(expiresMs, deadlineMs_.load());
}

VerifiedLaunchAdapter::Admission VerifiedLaunchAdapter::reserveLaunch(LaunchWork work, bool v2) noexcept {
    std::lock_guard lock(queueMutex_);
    auto& cancellation = *work.cancellation;
    using Decision = Cancellation::Decision;
    auto expected = cancellation.lifecycle_.load();
    const uint64_t now = cancellation.clockNow();
    if (expected.generation() != work.generation || expected.decision() != Decision::Pending ||
        now >= cancellation.deadlineMs_.load()) return Admission::Fenced;
    if (now >= work.expiresMs) return Admission::Expired;
    clearAbandonedFixtureOutcome();
    if (outcomeWork_.generation != 0 || launchWork_ ||
        (v2 && consumeWork_ && consumeWork_->generation == work.generation)) return Admission::Busy;
    // The slot and its outcome become visible to adapter workers only after this CAS.
    // The host can close the fence even while the UI is paused inside the queue lock.
    if (!cancellation.lifecycle_.compare_exchange_strong(expected, {work.generation, Decision::LaunchAdmitted}))
        return Admission::Fenced;
    outcomeWork_ = {work.generation, 0, v2, work.cancellation};
    if (v2) launchWork_ = std::move(work);
    return Admission::Accepted;
}

bool VerifiedLaunchAdapter::reserveConsume(LaunchWork work) noexcept {
    std::lock_guard lock(queueMutex_);
    if (consumeWork_) {
        const auto state = consumeWork_->cancellation->lifecycle_.load();
        if (state.generation() == consumeWork_->generation && state.decision() == Cancellation::Decision::Pending)
            return false;
    }
    consumeWork_ = std::move(work);
    return true;
}

bool VerifiedLaunchAdapter::dispatchConsumeReady(StartupEventQueue& events) noexcept {
    std::optional<LaunchWork> work;
    {
        std::lock_guard lock(queueMutex_);
        work.swap(consumeWork_);
    }
    if (!work) return false;
    const auto& [generation, handoff, expires, cancellation] = *work;
    if (!cancellation->consumeAllowed(generation, expires)) return true;
    if (!enqueueConsumeReady(generation, handoff, expires)) {
        ProviderEvent failure;
        failure.kind = EventKind::ConsumeSubmissionFailed;
        failure.generation = generation;
        failure.pipePairId = handoff.pipePairId;
        failure.nonce = handoff.nonce;
        (void)events.enqueue(failure, StartupEventQueue::Origin::Host);
    }
    return true;
}

void VerifiedLaunchAdapter::finishLaunch(uint32_t generation, uint8_t outcome) noexcept {
    std::lock_guard lock(queueMutex_);
    if (outcomeWork_.generation != generation || outcomeWork_.value != 0) return;
    if (launchWork_ && launchWork_->generation == generation) launchWork_.reset();
    if (outcome) outcomeWork_.value = outcome;
    else outcomeWork_ = {};
}

bool VerifiedLaunchAdapter::dispatchVerifiedLaunch(StartupEventQueue* events) noexcept {
    std::optional<LaunchWork> work;
    {
        std::lock_guard lock(queueMutex_);
        work.swap(launchWork_);
    }
    if (!work) return false;
    const auto& [generation, handoff, expires, cancellation] = *work;
    if (cancellation->launchAllowed(generation, expires) &&
        executeVerifiedLaunch(generation, handoff, expires, *cancellation)) return true;
    if (events && cancellation->requestedGeneration() < generation)
        (void)events->postRuntimeResult(generation, handoff.nonce, false);
    return true;
}

bool VerifiedLaunchAdapter::dispatchLaunchOutcome() noexcept {
    OutcomeWork work;
    {
        std::lock_guard lock(queueMutex_);
        clearAbandonedFixtureOutcome();
        if (outcomeWork_.generation == 0) return false;
        work = outcomeWork_;
        if (work.value == 0) {
            const auto state = work.cancellation->lifecycle_.load();
            if (state.generation() != work.generation) return false;
            if (state.decision() == Cancellation::Decision::ReadyCommitted) work.value = kLaunchOutcomeStarted;
            else if (state.abandoned() && work.v2) work.value = kLaunchOutcomeAbandoned;
            else return false;
        }
        if (launchWork_ && launchWork_->generation == work.generation) launchWork_.reset();
        outcomeWork_ = {};
    }
    if (!enqueueLaunchOutcome(work.generation, work.value)) retireTransportAfterOutcomeRejection(work.generation);
    return true;
}

void VerifiedLaunchAdapter::clearAbandonedFixtureOutcome() noexcept {
    // V1 has no abandoned outcome. Release the slot on dispatch or before adapter reuse.
    if (outcomeWork_.generation != 0 && !outcomeWork_.v2 && outcomeWork_.value == 0 &&
        outcomeWork_.cancellation->lifecycle_.load().abandoned()) outcomeWork_ = {};
}

void StartupEventQueue::detach() noexcept {
    std::lock_guard lock(mutex_);
    window_ = nullptr;
    count_ = 0;
    fault_ = false;
    wakePending_ = false;
    generationFloor_ = 1;
    activePair_ = 0;
    retiredPairCount_ = 0;
}

bool StartupEventQueue::post(const ProviderEvent& event) noexcept {
    return enqueue(event);
}

bool StartupEventQueue::postRuntimeResult(uint32_t generation, const HandoffNonce& nonce, bool ready) noexcept {
    ProviderEvent event;
    event.kind = EventKind::RuntimeResult;
    event.generation = generation;
    event.nonce = nonce;
    event.runtimeReady = ready;
    return enqueue(event, Origin::Host);
}

bool StartupEventQueue::enqueue(const ProviderEvent& event, Origin origin, bool correlatedCancel) noexcept {
    ProviderEvent admitted = event;
    if (origin != Origin::Pipe && admitted.receivedMs == 0) admitted.receivedMs = clock_.load()();
    std::lock_guard lock(mutex_);
    if (!window_ || fault_) return false;
    if (retiredPair(admitted.pipePairId)) return true;
    const bool hostEvent = admitted.kind == EventKind::RuntimeResult || admitted.kind == EventKind::ConsumeSubmissionFailed;
    const bool malformed = admitted.generation == 0 || (origin == Origin::Host) != hostEvent ||
        admitted.kind > EventKind::ConsumeSubmissionFailed ||
        ((admitted.kind == EventKind::Authenticated || admitted.kind == EventKind::DeviceAuthenticated) &&
         admitted.channelCount > MOTCHI_STARTUP_MAX_CHANNELS);
    if (!malformed && admitted.generation < generationFloor_) return true;
    const auto& incoming = admitted.progress;
    auto* last = count_ == 0 ? nullptr : &queue_[count_ - 1];
    const bool coalesce = last && admitted.kind == EventKind::Progress && last->first.kind == EventKind::Progress &&
        last->first.generation == admitted.generation && last->first.pipePairId == admitted.pipePairId &&
        last->latest.stage == incoming.stage &&
        (last->latest.total == 0 || last->latest.done <= last->latest.total) &&
        incoming.done >= last->latest.done && (incoming.total == 0 || incoming.done <= incoming.total) &&
        (last->latest.total == 0 || incoming.total == last->latest.total);

    if (malformed || (!coalesce && count_ == kCapacity)) fault_ = true;
    else if (coalesce) {
        last->latest = incoming;
        last->coalesced = true;
    } else queue_[count_++] = {admitted, incoming, false, generationFloor_, correlatedCancel};

    if (!wakePending_) wakePending_ = PostMessageW(window_, kProviderEventMessage, 0, 0) != FALSE;
    // The periodic timer also drains the mailbox if posting a wake message fails.
    return !fault_;
}

size_t StartupEventQueue::drain(StartupController& controller) noexcept {
    std::array<Entry, kCapacity> batch;
    size_t count = 0;
    bool fault = false;
    {
        std::lock_guard lock(mutex_);
        if (controller.generation() > generationFloor_) {
            generationFloor_ = controller.generation();
            size_t kept = 0;
            for (size_t i = 0; i < count_; ++i) {
                if (queue_[i].first.generation >= generationFloor_) queue_[kept++] = queue_[i];
            }
            count_ = kept;
        }
        count = count_;
        std::copy_n(queue_.begin(), count, batch.begin());
        fault = fault_;
        count_ = 0;
        fault_ = false;
        wakePending_ = false;
    }
    if (fault) {
        controller.protocolViolation();
        (void)controller.poll();
        return count;
    }
    // Runtime readiness can claim Ready. Validate the rest of this dispatch snapshot first,
    // so a duplicate or invalid tail faults before the candidate reaches the host arbiter.
    bool batchFault = false;
    for (size_t pass = 0; pass < 2 && !batchFault; ++pass) for (size_t i = 0; i < count; ++i) {
        const auto& entry = batch[i];
        const auto& event = entry.first;
        if ((event.kind == EventKind::RuntimeResult) != (pass == 1)) continue;
        if (event.kind != EventKind::RuntimeResult) {
            const auto pair = controller.classifyPair(event.pipePairId);
            if (pair == EventResult::Late) continue;
            if (pair == EventResult::Invalid) {
                controller.protocolViolation();
                batchFault = true;
                break;
            }
        }
        if (event.generation > entry.admittedGeneration) {
            controller.protocolViolation();
            batchFault = true;
            break;
        }
        EventResult result = EventResult::Invalid;
        switch (event.kind) {
            case EventKind::Authenticated:
                result = controller.authenticated(event.generation,
                    std::span<const uint8_t>(event.channels.data(), event.channelCount), event.deviceSession);
                break;
            case EventKind::DeviceAuthenticated:
                result = controller.deviceAuthenticated(event.generation,
                    std::span<const uint8_t>(event.channels.data(), event.channelCount), event.authenticationMode);
                break;
            case EventKind::State:
            case EventKind::Progress:
                result = controller.progress(event.generation, event.progress);
                // Validate the first queued sample against the previous dispatch as well.
                if (result == EventResult::Applied && entry.coalesced)
                    result = controller.progress(event.generation, entry.latest);
                break;
            case EventKind::ArtifactVerified: result = controller.artifactVerified(event.generation, event.handoff); break;
            case EventKind::RuntimeResult: result = controller.runtimeResult(event.generation, event.nonce, event.runtimeReady); break;
            case EventKind::ReadyConsumed:
                result = controller.readyConsumed(event.generation, event.nonce, event.custody);
                break;
            case EventKind::Cancelled:
                result = controller.cancelled(event.generation, event.receivedMs, entry.correlatedCancel);
                break;
            case EventKind::ConsumeSubmissionFailed:
                result = controller.consumeSubmissionFailed(event.generation, event.nonce);
                break;
            case EventKind::Failed: result = controller.failed(event.generation, event.error, event.protocolState); break;
        }
        if (result == EventResult::Invalid) {
            controller.protocolViolation();
            batchFault = true;
            break;
        }
        setGenerationFloor(controller.generation());
    }
    (void)controller.poll();
    return count;
}
StartupController::~StartupController() {
    (void)exit();
    stopArbiter_.store(true);
    arbiterWake_.notify_all();
    if (arbiterThread_.joinable()) arbiterThread_.join();
    else if (clock_ != startupMonotonicMs && !fixtureDeadlineWorker_) (void)arbitrateHostOutcome();
}

bool StartupController::nextGeneration(bool keepSelection) noexcept {
    auto expected = cancellation_->lifecycle_.load();
    if (generation_ == UINT32_MAX ||
        (expected.decision() != Decision::Pending && expected.decision() != Decision::Retiring) ||
        !cancellation_->lifecycle_.compare_exchange_strong(expected, {generation_ + 1})) return false;
    ++generation_;
    progress_ = {};
    error_ = {};
    cleanupError_ = {};
    failureCauseRecorded_ = false;
    generationTerminal_ = false;
    operationActive_ = false;
    retirementGeneration_ = 0;
    if (!keepSelection) selected_ = 0;
    return true;
}

EventResult StartupController::classify(uint32_t generation) noexcept {
    if (!beforeDeadline()) return EventResult::Late;
    if (generation == 0 || generation > generation_) return EventResult::Invalid;
    if (generation < generation_ || generationTerminal_) return EventResult::Late;
    return EventResult::Applied;
}

EventResult StartupController::classifyPair(uint64_t pairId) const noexcept {
    if (pairId == pipePairId_ && (!v2Flow_ || pairId != 0)) return EventResult::Applied;
    const auto end = usedPipePairs_.begin() + usedPipePairCount_;
    return std::find(usedPipePairs_.begin(), end, pairId) != end ? EventResult::Late : EventResult::Invalid;
}

uint64_t StartupController::armHostDeadline() noexcept {
    std::unique_lock<std::mutex> schedulerLock(armMutex_, std::defer_lock);
    const bool runWorker = clock_ == startupMonotonicMs || fixtureDeadlineWorker_;
    if (runWorker) schedulerLock.lock();
    auto& deadlineRegister = cancellation_->deadlineMs_;
    const uint64_t alreadyArmed = deadlineRegister.load();
    if (alreadyArmed != 0) return !runWorker || arbiterThread_.joinable() ? alreadyArmed : 0;
    const auto now = clock_();
    const auto deadline = now > UINT64_MAX - kOverallStartupDeadlineMs ? UINT64_MAX :
        now + kOverallStartupDeadlineMs;
    uint64_t unarmed = 0;
    const bool armed = deadlineRegister.compare_exchange_strong(unarmed, deadline);
    if (armed && runWorker) {
        try {
            arbiterThread_ = std::thread([this] {
                // Only this worker holds the wait mutex. A stopped UI cannot block this loop.
                std::mutex waitMutex;
                std::unique_lock lock(waitMutex);
                for (;;) {
                    if (!stopArbiter_.load()) arbiterWake_.wait_for(lock, std::chrono::milliseconds(10));
                    const bool stopping = stopArbiter_.load();
                    (void)arbitrateHostOutcome();
                    if (stopping) break;
                }
            });
        } catch (...) {
            // Production cannot suspend unless the deadline arbiter is running.
            uint64_t expected = deadline;
            deadlineRegister.compare_exchange_strong(expected, 0);
            return 0;
        }
    }
    return armed ? deadline : unarmed;
}

HostOutcome StartupController::hostOutcome() noexcept {
    // Production has exactly one transition owner: the independent host-lifetime worker.
    // Synchronous arbitration is reserved for injected-clock fixture runs.
    return clock_ == startupMonotonicMs || fixtureDeadlineWorker_ ? outcome() : arbitrateHostOutcome();
}

HostOutcome StartupController::arbitrateHostOutcome() noexcept {
    auto& lifecycle = cancellation_->lifecycle_;
    for (;;) {
        auto expected = lifecycle.load();
        const auto candidate = expected.decision();
        if (const auto terminal = toHostOutcome(candidate); terminal != HostOutcome::Pending) return terminal;
        // Read the candidate before sampling time. A competing transition invalidates the sample.
        const uint64_t now = clock_();
        const uint64_t deadline = cancellation_->deadlineMs_.load();
        const bool expired = deadline != 0 && now >= deadline;
        Decision committed;
        if (expired || candidate == Decision::ContinueRequested) committed = Decision::Continue;
        else if (candidate == Decision::AbortRequested) committed = Decision::Abort;
        else if (candidate == Decision::ReadyClaimed) committed = Decision::ReadyCommitted;
        else {
            if (lifecycle.load().word == expected.word) return HostOutcome::Pending;
            continue;
        }

        bool retire = committed != Decision::ReadyCommitted && expected.generation() != 0;
        uint32_t offset = expected.cleanupOffset();
        if (committed == Decision::ReadyCommitted) {
            // Ready can be claimed before this worker samples time. Re-sample after
            // observing that claim and immediately before the terminal CAS so a
            // delayed arbiter cannot commit Ready from a pre-deadline sample.
            const uint64_t commitNow = clock_();
            if (deadline != 0 && commitNow >= deadline) {
                committed = Decision::Continue;
                retire = expected.generation() != 0;
                offset = offset ? offset : cleanupOffset(commitNow);
            }
        } else if (retire && offset == 0) {
            offset = cleanupOffset(now);
        }
        if (lifecycle.compare_exchange_strong(expected, {expected.generation(), committed,
            retire ? offset : 0, retire, retire && !expected.retired()})) return toHostOutcome(committed);
    }
}

bool StartupController::beforeDeadline() noexcept {
    const uint64_t deadline = cancellation_->deadlineMs_.load();
    if (deadline != 0 && clock_() >= deadline) return false;
    const auto candidate = cancellation_->lifecycle_.load().decision();
    return candidate == Decision::Pending || candidate == Decision::LaunchAdmitted ||
           candidate == Decision::ReadyClaimed || candidate == Decision::Retiring;
}

bool StartupController::begin() noexcept {
    if (view_ != View::Dormant) return false;
    if (armHostDeadline() == 0 && (clock_ == startupMonotonicMs || fixtureDeadlineWorker_)) return false;
    if (!beforeDeadline()) return false;
    channelCount_ = 0;
    selected_ = 0;
    if (v2Flow_) view_ = View::AwaitingPair;
    return startAuthentication();
}

bool StartupController::setAuthenticationRequest(AuthenticationRequestMode mode, bool remember) noexcept {
    if (view_ != View::Dormant || (mode != AuthenticationRequestMode::Interactive &&
        mode != AuthenticationRequestMode::Remembered) ||
        (mode == AuthenticationRequestMode::Remembered && remember)) return false;
    authRequestMode_ = mode;
    rememberRequested_ = remember;
    authRequestConfigured_ = true;
    v2Flow_ = true;
    cancellation_->pipeV2StrictAck_.store(true);
    return true;
}

bool StartupController::startAuthentication(bool keepSelection) noexcept {
    const auto pair = v2Flow_ ? provider_.authenticatedPair(pipePairId_) :
                                 std::optional<AuthenticatedPipePair>{AuthenticatedPipePair{}};
    if (v2Flow_) {
        if (!pair) {
            // A retry can retire the previous helper before its replacement completes
            // the inherited-pipe HELLO handshake. Keep the serialized controller in
            // AwaitingPair so the host deadline continues while the fresh pair is prepared.
            if (view_ == View::Error) {
                view_ = View::AwaitingPair;
                retryAwaitingPair_ = true;
                return true;
            }
            return view_ == View::AwaitingPair;
        }
        const auto end = usedPipePairs_.begin() + usedPipePairCount_;
        if (pair->id == 0 || pair->major != MOTCHI_SP_V2_MAJOR || pair->helloSequence != 1 ||
            pair->firstOperationGeneration != 1 || end == usedPipePairs_.end() ||
            std::find(usedPipePairs_.begin(), end, pair->id) != end) {
            if (view_ == View::AwaitingPair) protocolViolation();
            return false;
        }
    }
    retryAwaitingPair_ = false;
    if (!nextGeneration(keepSelection)) return false;
    if (v2Flow_) {
        pipePairId_ = pair->id;
        usedPipePairs_[usedPipePairCount_++] = pair->id;
    }
    const auto generation = generation_;
    operation_ = Operation::Authentication;
    channelCount_ = 0;
    deviceSession_ = false;
    view_ = View::Authenticating;
    if (events_) {
        events_->bindPair(pipePairId_);
        events_->setGenerationFloor(generation);
    }
    if (!beforeDeadline()) return false;
    // V2 authenticates through the device-auth seam; V1 keeps its explicit beginAuthentication
    // entry point. V2 never downgrades to the V1 call.
    const bool accepted = v2Flow_ ? provider_.authenticateDevice(generation, *pair, authRequestMode_, rememberRequested_)
                                  : provider_.beginAuthentication(generation);
    // The host can time out while an adapter submission stalls. Its fence owns the attempt;
    // the returning UI thread must not resurrect that generation or expose a retryable result.
    if (generation != generation_ || !beforeDeadline()) return false;
    if (accepted) {
        operationActive_ = true;
        return true;
    }
    failLocally();
    return false;
}

bool StartupController::startProvisioning(uint8_t channel) noexcept {
    if (cancellation_->lifecycle_.load().decision() != Decision::Pending || !nextGeneration(true)) return false;
    const auto generation = generation_;
    operation_ = Operation::Provisioning;
    selected_ = channel;
    view_ = View::Progress;
    if (events_) events_->setGenerationFloor(generation);
    if (!beforeDeadline()) return false;
    if (provider_.selectBuild(generation, channel)) {
        if (generation == generation_ && cancellation_->requestedGeneration() < generation) operationActive_ = true;
        return generation == generation_ && cancellation_->requestedGeneration() < generation;
    }
    if (generation != generation_ || cancellation_->requestedGeneration() >= generation) return false;
    failLocally();
    return false;
}

bool StartupController::selectBuild(uint8_t channel) noexcept {
    if (!beforeDeadline()) return false;
    const auto end = channels_.begin() + channelCount_;
    if (view_ != View::SelectBuild || std::find(channels_.begin(), end, channel) == end) return false;
    return startProvisioning(channel);
}

bool StartupController::retry() noexcept {
    pollCleanup();
    if (!beforeDeadline() || view_ != View::Error || awaitingCleanup()) return false;
    if (v2Flow_) {
        // V2 Retry always starts fresh authentication, clears selection, and requires both
        // owners to have proven retirement before a new attempt is admitted.
        if (!error_.retryable || !bothOwnersRetired()) return false;
        return startAuthentication(false);
    }
    // V1 legacy: a fresh generation repeats every online check, reusing the session when it
    // survives the failure and re-authenticating after an expired session.
    if (failedOperation_ == Operation::Authentication || retrySelectionAfterAuthentication_)
        return startAuthentication(retrySelectionAfterAuthentication_);
    return startProvisioning(selected_);
}

bool StartupController::continueWithoutMotchi() noexcept {
    return recoveryActionsAvailable() && requestOutcome(Decision::ContinueRequested, clock_());
}

bool StartupController::exit() noexcept {
    if (!jvmWaiting()) return false;
    return requestOutcome(Decision::AbortRequested, clock_());
}

bool StartupController::requestOutcome(Decision intent, uint64_t now) noexcept {
    const uint64_t deadline = cancellation_->deadlineMs_.load();
    if (intent == Decision::ContinueRequested && deadline != 0 && now >= deadline) return false;
    auto& lifecycle = cancellation_->lifecycle_;
    auto expected = lifecycle.load();
    const auto current = expected.decision();
    if (current == intent) return true;
    if (current != Decision::Pending && current != Decision::LaunchAdmitted &&
        current != Decision::ReadyClaimed && current != Decision::Retiring) return false;
    const auto offset = expected.cleanupOffset() ? expected.cleanupOffset() : cleanupOffset(now);
    if (!lifecycle.compare_exchange_strong(expected, {expected.generation(), intent, offset, expected.retired()}))
        return false;
    view_ = View::Cancelling;
    arbiterWake_.notify_one();
    return true;
}

void StartupController::requestCleanup(bool retireConnection) noexcept {
    generationTerminal_ = true;
    if (awaitingCleanup() || generation_ == 0 || generation_ <= cleanupSettledGeneration_ ||
        (!retireConnection && !operationActive_ && !sessionOpen_)) return;
    uint64_t boundary = cancellation_->retirementDeadline(generation_);
    if (boundary == 0) {
        if (!retireForFailure(clock_())) return;
        boundary = cancellation_->retirementDeadline(generation_);
    }
    operationActive_ = false;
    sessionOpen_ = false;
    // Keep this authenticated pair for the generation's single CANCEL and its
    // cleanup proof. A failure frame itself is not helper retirement evidence.
    cleanupGeneration_ = generation_;
    retirementGeneration_ = generation_;
    cleanupDeadlineMs_ = boundary;
}

void StartupController::pollCleanup() noexcept {
    if (!awaitingCleanup()) return;
    const uint32_t generation = cleanupGeneration_;
    const bool helperDone = cancellation_->helperRetiredBefore(generation, cleanupDeadlineMs_);
    const bool hostDone = cancellation_->hostRetiredBefore(generation, cleanupDeadlineMs_);
    // V2 recovery requires both owners to prove retirement; V1 legacy completes on the helper ACK.
    if (helperDone && (!v2Flow_ || hostDone)) {
        cleanupSettledGeneration_ = std::max(cleanupSettledGeneration_, generation);
        cleanupGeneration_ = 0;
        cleanupDeadlineMs_ = 0;
        view_ = jvmWaiting() ? View::Error : View::Terminal;
        return;
    }
    if (clock_() < cleanupDeadlineMs_) return;
    // The bounded cleanup window elapsed before both proofs arrived. Record 803 and quarantine
    // the unretired resources; Continue and Exit stay available, Retry stays blocked until both
    // owners prove retirement (a timeout never permanently disables Retry).
    recordCleanupFailure({MOTCHI_STARTUP_V2_ERR_STAGING_FAILED, true, Stage::None});
}

void StartupController::protocolViolation() noexcept {
    if (view_ == View::Cancelling) {
        if (!failureCauseRecorded_) {
            error_ = {MOTCHI_STARTUP_V2_ERR_PROTOCOL_VIOLATION, false, Stage::None};
            failureCauseRecorded_ = true;
        }
        return;
    }
    if (!retireForFailure(clock_())) return;
    requestCleanup(true);
    error_ = {MOTCHI_STARTUP_ERR_PROTOCOL_VIOLATION, false, Stage::None};
    failureCauseRecorded_ = true;
    failedOperation_ = Operation::Authentication;
    view_ = awaitingCleanup() ? View::Cancelling : View::Error;
}

void StartupController::failLocally() noexcept {
    error_ = {MOTCHI_STARTUP_ERR_INTERNAL, false, Stage::None};
    failureCauseRecorded_ = true;
    failedOperation_ = operation_;
    if (v2Flow_) requestCleanup(true);
    view_ = awaitingCleanup() ? View::Cancelling : View::Error;
    generationTerminal_ = true;
}

EventResult StartupController::poll() noexcept {
    if (clock_ != startupMonotonicMs) (void)hostOutcome();
    switch (outcome()) {
        case HostOutcome::MotchiReady: applyOutcome(Decision::ReadyCommitted); break;
        case HostOutcome::ContinueWithoutMotchi: applyOutcome(Decision::Continue); break;
        case HostOutcome::AbortMinecraftStartup: applyOutcome(Decision::Abort); break;
        case HostOutcome::Pending: break;
    }
    pollCleanup();
    if (!jvmWaiting()) return EventResult::Late;
    if (beforeDeadline()) {
        if (view_ == View::Dormant) return EventResult::Invalid;
        if (view_ == View::AwaitingPair) (void)startAuthentication();
    }
    // Retire a pending offer whose lease expired without a matching ACK.
    if (view_ == View::ConsumePending && pendingHandoffExpiryMs_ != 0 && clock_() >= pendingHandoffExpiryMs_)
        retireExpiredOffer();
    return EventResult::Applied;
}

uint64_t StartupController::remainingMs() const noexcept {
    const auto deadline = cancellation_->deadlineMs_.load();
    const auto now = clock_();
    if (!jvmWaiting() || now >= deadline) return 0;
    return deadline - now;
}

EventResult StartupController::authenticated(uint32_t generation, std::span<const uint8_t> channels,
                                               bool deviceSession) noexcept {
    if (v2Flow_) return EventResult::Invalid;
    return authenticatedInternal(generation, channels, deviceSession);
}

EventResult StartupController::deviceAuthenticated(uint32_t generation, std::span<const uint8_t> channels,
                                                      AuthenticationResultMode mode) noexcept {
    // The protocol major is selected before begin(); an event cannot upgrade a V1
    // provider session into the V2 device-authentication state machine.
    if (!v2Flow_) return EventResult::Invalid;
    if (const auto result = classify(generation); result != EventResult::Applied) return result;
    if ((authRequestMode_ == AuthenticationRequestMode::Remembered &&
         mode != AuthenticationResultMode::ExistingDeviceSession) ||
        (authRequestMode_ == AuthenticationRequestMode::Interactive &&
         mode != AuthenticationResultMode::BrowserFlowCompleted)) return EventResult::Invalid;
    const auto result = authenticatedInternal(generation, channels,
        mode == AuthenticationResultMode::ExistingDeviceSession);
    if (result == EventResult::Applied) authResultMode_ = mode;
    return result;
}

EventResult StartupController::authenticatedInternal(uint32_t generation, std::span<const uint8_t> channels,
                                                       bool deviceSession) noexcept {
    if (const auto result = classify(generation); result != EventResult::Applied) return result;
    if (view_ != View::Authenticating || channels.size() > channels_.size()) return EventResult::Invalid;
    uint8_t previous = 0;
    for (const uint8_t channel : channels) {
        if (channel < MOTCHI_STARTUP_CHANNEL_STABLE || channel > MOTCHI_STARTUP_CHANNEL_DEV || channel <= previous)
            return EventResult::Invalid;
        previous = channel;
    }
    operationActive_ = false;
    sessionOpen_ = true;
    if (channels.empty()) {
        error_ = {MOTCHI_STARTUP_ERR_NOT_ENTITLED, false, Stage::None};
        failureCauseRecorded_ = true;
        failedOperation_ = Operation::Authentication;
        view_ = View::Error;
        generationTerminal_ = true;
        return EventResult::Applied;
    }
    std::copy(channels.begin(), channels.end(), channels_.begin());
    channelCount_ = static_cast<uint8_t>(channels.size());
    deviceSession_ = deviceSession;
    authResultMode_ = deviceSession ? AuthenticationResultMode::ExistingDeviceSession :
                                      AuthenticationResultMode::BrowserFlowCompleted;
    // V1 legacy resubmits the remembered selection after an expired-session re-authentication;
    // V2 always returns to explicit build selection after fresh authentication.
    if (!v2Flow_ && retrySelectionAfterAuthentication_) {
        retrySelectionAfterAuthentication_ = false;
        selected_ = retryChannel_;
        retryChannel_ = 0;
        if (std::find(channels_.begin(), channels_.begin() + channelCount_, selected_) ==
            channels_.begin() + channelCount_) {
            error_ = {MOTCHI_STARTUP_ERR_NOT_ENTITLED, false, Stage::None};
            failureCauseRecorded_ = true;
            failedOperation_ = Operation::Authentication;
            view_ = View::Error;
            generationTerminal_ = true;
            return EventResult::Applied;
        }
        (void)startProvisioning(selected_);
        return EventResult::Applied;
    }
    view_ = View::SelectBuild;
    generationTerminal_ = true;
    return EventResult::Applied;
}

EventResult StartupController::progress(uint32_t generation, Progress value) noexcept {
    if (const auto result = classify(generation); result != EventResult::Applied) return result;
    if (view_ != View::Progress || (value.stage != Stage::VerifyMetadata && value.stage != Stage::Download &&
        value.stage != Stage::VerifyArtifact) || (value.total != 0 && value.done > value.total)) return EventResult::Invalid;
    const auto stageValue = static_cast<uint8_t>(value.stage);
    const auto oldStageValue = static_cast<uint8_t>(progress_.stage);
    if ((progress_.stage == Stage::None && value.stage != Stage::VerifyMetadata) ||
        (progress_.stage != Stage::None && stageValue > oldStageValue + 1) || stageValue < oldStageValue ||
        (value.stage == progress_.stage &&
         (value.done < progress_.done || (progress_.total != 0 && value.total != progress_.total))))
        return EventResult::Invalid;
    progress_ = value;
    return EventResult::Applied;
}

EventResult StartupController::artifactVerified(uint32_t generation, const VerifiedHandoff& handoff) noexcept {
    if (const auto result = classify(generation); result != EventResult::Applied) return result;
    if (v2Flow_) return artifactOffered(generation, handoff);
    const auto now = clock_();
    const auto nonceEnd = usedNonces_.begin() + usedNonceCount_;
    if (view_ != View::Progress || progress_.stage != Stage::VerifyArtifact) return EventResult::Invalid;
    if (handoff.profile != 1 || handoff.channel != selected_ || handoff.size == 0 ||
        handoff.size > 134'217'728 || handoff.digest == decltype(handoff.digest){} ||
        handoff.nonce == HandoffNonce{} || handoff.validForMs == 0 || handoff.validForMs > 60'000 ||
        handoff.receivedMs > now || now - handoff.receivedMs >= handoff.validForMs ||
        usedNonceCount_ == usedNonces_.size() ||
        std::find(usedNonces_.begin(), nonceEnd, handoff.nonce) != nonceEnd) return EventResult::Invalid;
    if (!beforeDeadline()) return EventResult::Late;
    const auto validityLeft = handoff.validForMs - (now - handoff.receivedMs);
    const auto expires = now + std::min(validityLeft, cancellation_->deadlineMs_.load() - now);
    usedNonces_[usedNonceCount_++] = handoff.nonce;
    using Admission = VerifiedLaunchAdapter::Admission;
    const auto admission = launch_ ? launch_->reserveLaunch({generation, handoff, expires, cancellation_}, false)
                                   : Admission::Busy;
    if (admission == Admission::Fenced) return EventResult::Late;
    if (admission != Admission::Accepted || !launch_->enqueueVerifiedLaunch(generation, handoff, expires)) {
        requestCleanup();
        error_ = {MOTCHI_STARTUP_ERR_START_FAILED, true, Stage::None};
        failureCauseRecorded_ = true;
        failedOperation_ = Operation::Authentication;
        view_ = View::Cancelling;
        return EventResult::Applied;
    }
    view_ = View::Starting;
    return EventResult::Applied;
}

bool StartupController::validHandoff(const VerifiedHandoff& handoff) const noexcept {
    const auto now = clock_();
    const auto nonceEnd = usedNonces_.begin() + usedNonceCount_;
    const bool common = handoff.profile == MOTCHI_STARTUP_V2_PROFILE_STANDALONE_DEV &&
        handoff.channel == selected_ && handoff.size != 0 && handoff.size <= MOTCHI_STARTUP_V2_ARTIFACT_BYTES &&
        handoff.digest != decltype(handoff.digest){} && handoff.nonce != HandoffNonce{} &&
        usedNonceCount_ != usedNonces_.size() && std::find(usedNonces_.begin(), nonceEnd, handoff.nonce) == nonceEnd;
    if (!common) return false;
    if (v2Flow_ && handoff.pipePairId != pipePairId_) return false;
    if (handoff.signedExpiryUnixMs == 0 || handoff.signedDeadlineMs == 0) {
        if (v2Flow_) return false;
        return handoff.validForMs != 0 && handoff.validForMs <= MOTCHI_STARTUP_V2_HANDOFF_VALIDITY_MS &&
            handoff.receivedMs <= now && now - handoff.receivedMs < handoff.validForMs;
    }
    if (handoff.signedExpiryUnixMs > 253402300799999ULL || handoff.signedDeadlineMs <= handoff.publishedMs ||
        handoff.validForMs == 0 || handoff.validForMs > MOTCHI_STARTUP_V2_HANDOFF_VALIDITY_MS ||
        handoff.publishedMs > now || handoff.publishedMs > UINT64_MAX - handoff.validForMs ||
        handoff.signedDeadlineMs <= now || now >= handoff.publishedMs + handoff.validForMs)
        return false;
    return true;
}

EventResult StartupController::artifactOffered(uint32_t generation, const VerifiedHandoff& handoff) noexcept {
    if (const auto result = classify(generation); result != EventResult::Applied) return result;
    if (view_ != View::Progress || progress_.stage != Stage::VerifyArtifact || !validHandoff(handoff))
        return EventResult::Invalid;
    if (!beforeDeadline()) return EventResult::Late;
    const auto now = clock_();
    uint64_t expires = 0;
    if (handoff.signedDeadlineMs != 0) {
        const uint64_t ttlExpiry = handoff.publishedMs + handoff.validForMs;
        expires = std::min({handoff.signedDeadlineMs, ttlExpiry, cancellation_->deadlineMs_.load()});
    } else {
        const auto deadline = cancellation_->deadlineMs_.load();
        if (now >= deadline) return EventResult::Late;
        expires = now + std::min<uint64_t>(handoff.validForMs - (now - handoff.receivedMs), deadline - now);
    }
    if (now >= expires) return EventResult::Invalid;
    pendingHandoff_ = handoff;
    pendingHandoffExpiryMs_ = expires;
    usedNonces_[usedNonceCount_++] = handoff.nonce;
    view_ = View::OfferPending;
    if (!launch_ || !launch_->reserveConsume({generation, handoff, expires, cancellation_})) startFailed();
    else view_ = View::ConsumePending;
    return EventResult::Applied;
}

EventResult StartupController::consumeSubmissionFailed(uint32_t generation, const HandoffNonce& nonce) noexcept {
    if (const auto result = classify(generation); result != EventResult::Applied) return result;
    if (view_ != View::ConsumePending || nonce != pendingHandoff_.nonce) return EventResult::Invalid;
    startFailed();
    return EventResult::Applied;
}

void StartupController::startFailed() noexcept {
    requestCleanup();
    error_ = {MOTCHI_STARTUP_V2_ERR_START_FAILED, true, Stage::None};
    failureCauseRecorded_ = true;
    failedOperation_ = Operation::Provisioning;
    view_ = awaitingCleanup() ? View::Cancelling : View::Error;
}

EventResult StartupController::readyConsumed(uint32_t generation, const HandoffNonce& nonce) noexcept {
    return readyConsumed(generation, nonce, {});
}

EventResult StartupController::readyConsumed(uint32_t generation, const HandoffNonce& nonce,
                                             const CustodyReceipt& custody) noexcept {
    if (const auto result = classify(generation); result != EventResult::Applied) return result;
    if (view_ != View::ConsumePending) {
        // A READY_CONSUMED outside the awaiting window, including a duplicate for an already
        // consumed offer while the generation is still active, faults the connection.
        return EventResult::Invalid;
    }
    if (nonce != pendingHandoff_.nonce) return EventResult::Invalid;
    if (!beforeDeadline()) return EventResult::Late;
    const uint64_t now = clock_();
    if (now >= pendingHandoffExpiryMs_) {
        retireExpiredOffer();
        return EventResult::Late;
    }
    if (!custody.matches(generation, nonce, pendingHandoff_.pipePairId)) return EventResult::Invalid;
    using Admission = VerifiedLaunchAdapter::Admission;
    const auto admission = launch_ ?
        launch_->reserveLaunch({generation, pendingHandoff_, pendingHandoffExpiryMs_, cancellation_}, true) :
        Admission::Busy;
    switch (admission) {
        case Admission::Fenced: return EventResult::Late;
        case Admission::Expired: retireExpiredOffer(); return EventResult::Late;
        case Admission::Busy: startFailed(); break;
        case Admission::Accepted: view_ = View::Starting; break;
    }
    return EventResult::Applied;
}

EventResult StartupController::cancelled(uint32_t generation) noexcept {
    return cancelled(generation, clock_());
}

EventResult StartupController::cancelled(uint32_t generation, uint64_t receivedMs) noexcept {
    return cancelled(generation, receivedMs, false);
}

EventResult StartupController::cancelled(uint32_t generation, uint64_t receivedMs, bool correlated) noexcept {
    if (generation == 0 || generation > generation_) return EventResult::Invalid;
    if (generation < generation_) return EventResult::Late;
    if (generation <= cleanupSettledGeneration_) return EventResult::Late;
    // The host deadline arbiter can publish retirement before the UI poll observes its
    // outcome. Adopt that exact fence before classifying a matching helper proof.
    if (cleanupGeneration_ == 0 && cancellation_->requestedGeneration() == generation)
        requestCleanup(true);
    if (cleanupGeneration_ == 0) {
        const bool active = operationActive_ || view_ == View::Authenticating || view_ == View::Progress ||
            view_ == View::OfferPending || view_ == View::ConsumePending || view_ == View::Starting;
        return active ? EventResult::Invalid : EventResult::Late;
    }
    if (generation != cleanupGeneration_ || cancellation_->acknowledged(generation))
        return EventResult::Late;
    if (receivedMs >= cleanupDeadlineMs_) {
        pollCleanup();
        return EventResult::Late;
    }
    if (v2Flow_ && !correlated) return EventResult::Invalid;
    if (!cancellation_->acceptCancelledFrame(generation, receivedMs)) return EventResult::Late;
    pollCleanup();
    return EventResult::Applied;
}

EventResult StartupController::runtimeResult(uint32_t generation, const HandoffNonce& nonce, bool ready) noexcept {
    if (const auto result = classify(generation); result != EventResult::Applied) return result;
    if (view_ != View::Starting || usedNonceCount_ == 0 || nonce != usedNonces_[usedNonceCount_ - 1])
        return EventResult::Invalid;
    auto& lifecycle = cancellation_->lifecycle_;
    auto expected = lifecycle.load();
    const uint64_t now = clock_();
    if (expected.generation() != generation || expected.decision() != Decision::LaunchAdmitted ||
        now >= cancellation_->deadlineMs_.load() ||
        !lifecycle.compare_exchange_strong(expected, {generation, ready ? Decision::ReadyClaimed : Decision::Retiring,
                                                     ready ? 0 : cleanupOffset(now), !ready}))
        return EventResult::Late;
    if (ready) {
        arbiterWake_.notify_one();
        return EventResult::Applied;
    }
    if (launch_) launch_->finishLaunch(generation, kLaunchOutcomeFailed);
    requestCleanup(true);
    error_ = {MOTCHI_STARTUP_ERR_START_FAILED, true, Stage::None};
    failureCauseRecorded_ = true;
    failedOperation_ = Operation::Authentication;
    view_ = View::Cancelling;
    return EventResult::Applied;
}

EventResult StartupController::failed(uint32_t generation, Error error, uint8_t protocolState) noexcept {
    // A matching cancellation-stage 803 is the cleanup-failure cause; it is preserved and
    // quarantines the unretired work instead of being dropped as late work.
    const bool staging803 = error.code == MOTCHI_STARTUP_V2_ERR_STAGING_FAILED && view_ == View::Cancelling;
    if (staging803 && protocolState != MOTCHI_STARTUP_V2_STATE_CANCELLING) return EventResult::Invalid;
    const bool cleanupStage803 = cleanupGeneration_ != 0 && generation == cleanupGeneration_ && staging803;
    if (cleanupStage803) {
        if (!validStartupError(error)) return EventResult::Invalid;
        recordCleanupFailure(error);
        return EventResult::Applied;
    }
    if (const auto result = classify(generation); result != EventResult::Applied) return result;
    if ((view_ != View::Authenticating && view_ != View::DiscordLogin && view_ != View::Progress &&
         view_ != View::OfferPending && view_ != View::ConsumePending && view_ != View::Starting &&
         view_ != View::Cancelling) ||
         !validStartupError(error)) return EventResult::Invalid;
    const bool retire = v2Flow_ || view_ == View::Starting || error.code == MOTCHI_STARTUP_V2_ERR_SESSION_EXPIRED;
    if (retire && !retireForFailure(clock_())) return EventResult::Late;
    error_ = error;
    failureCauseRecorded_ = true;
    failedOperation_ = operation_;
    if (error.code == MOTCHI_STARTUP_V2_ERR_SESSION_EXPIRED) {
        // Protected 302 clears entitlements/selection and retires the connection. A V1 retry
        // re-authenticates and resubmits the previous selection; a V2 retry returns to selection.
        if (operation_ == Operation::Provisioning) retryChannel_ = selected_;
        selected_ = 0;
        channelCount_ = 0;
        sessionOpen_ = false;
        deviceSession_ = false;
        retrySelectionAfterAuthentication_ = retryChannel_ != 0;
        requestCleanup(true);
    } else if (retire) {
        // Every failure can leave cleanup outstanding. Let the adapter prove either
        // correlated CANCELLED or settled SHUTDOWN before exposing Retry.
        requestCleanup(true);
    }
    operationActive_ = false;
    if (error.code == MOTCHI_STARTUP_V2_ERR_AUTHENTICATION_FAILED &&
        authRequestMode_ == AuthenticationRequestMode::Remembered) {
        authRequestMode_ = AuthenticationRequestMode::Interactive;
        rememberRequested_ = false;
    }
    view_ = awaitingCleanup() ? View::Cancelling : View::Error;
    generationTerminal_ = true;
    return EventResult::Applied;
}

void StartupController::retireExpiredOffer() noexcept {
    pendingHandoff_ = {};
    pendingHandoffExpiryMs_ = 0;
    requestCleanup();
    error_ = {MOTCHI_STARTUP_V2_ERR_READINESS_TIMEOUT, true, Stage::None};
    failureCauseRecorded_ = true;
    failedOperation_ = Operation::Provisioning;
    view_ = awaitingCleanup() ? View::Cancelling : View::Error;
}

void StartupController::recordCleanupFailure(Error error) noexcept {
    cleanupError_ = error;
    cleanupSettledGeneration_ = std::max(cleanupSettledGeneration_, cleanupGeneration_);
    cleanupGeneration_ = 0;
    // Cleanup diagnostics are secondary to the first actionable cause. In particular,
    // cancellation 803 must not hide a preceding protected 302, internal error, or pipe fault.
    // Keep the original deadline instead of erasing the bounded-cleanup decision boundary.
    if (!failureCauseRecorded_) {
        error_ = error;
        failureCauseRecorded_ = true;
        failedOperation_ = operation_;
    }
    view_ = jvmWaiting() ? View::Error : View::Terminal;
}

uint32_t StartupController::cleanupOffset(uint64_t now) const noexcept {
    const auto host = cancellation_->deadlineMs_.load();
    if (host == 0) return 0;
    const uint64_t local = now + std::min<uint64_t>(UINT64_MAX - now, kCleanupDeadlineMs);
    return 1 + static_cast<uint32_t>(std::min(host - std::min(host, local), kOverallStartupDeadlineMs));
}

bool StartupController::retireForFailure(uint64_t now) noexcept {
    const uint64_t deadline = cancellation_->deadlineMs_.load();
    auto& lifecycle = cancellation_->lifecycle_;
    auto expected = lifecycle.load();
    const auto current = expected.decision();
    if ((deadline != 0 && now >= deadline) ||
        (current != Decision::Pending && current != Decision::LaunchAdmitted && current != Decision::ReadyClaimed))
        return false;
    const auto generation = expected.generation();
    if (!lifecycle.compare_exchange_strong(expected, {generation, Decision::Retiring, cleanupOffset(now),
                                                     generation != 0})) return false;
    if (generation != 0 && launch_) launch_->finishLaunch(generation, 0);
    return true;
}

void StartupController::applyOutcome(Decision committed) noexcept {
    if (outcomeApplied_) return;
    outcomeApplied_ = true;
    if (committed == Decision::Continue || committed == Decision::Abort) {
        requestCleanup(v2Flow_);
    } else {  // Decision::ReadyCommitted
        operationActive_ = false;
        sessionOpen_ = false;
    }
    view_ = awaitingCleanup() ? View::Cancelling : View::Terminal;
}

HostOutcome StartupController::toHostOutcome(Decision decision) noexcept {
    switch (decision) {
        case Decision::ReadyCommitted: return HostOutcome::MotchiReady;
        case Decision::Continue: return HostOutcome::ContinueWithoutMotchi;
        case Decision::Abort: return HostOutcome::AbortMinecraftStartup;
        default: return HostOutcome::Pending;
    }
}

}  // namespace motchi::startup
