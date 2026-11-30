#include "motchi/startup/controller.h"

#include <algorithm>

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

bool Cancellation::acknowledge(uint32_t generation) noexcept {
    if (pipeV2StrictAck_.load()) return false;
    return acceptCancelledFrame(generation);
}

bool Cancellation::acceptCancelledFrame(uint32_t generation) noexcept {
    if (generation == 0 || requested_.load() != generation) return false;
    auto previous = acknowledged_.load();
    while (previous < generation) {
        if (acknowledged_.compare_exchange_weak(previous, generation)) return true;
    }
    return false;
}

void StartupEventQueue::detach() noexcept {
    std::lock_guard lock(mutex_);
    window_ = nullptr;
    count_ = 0;
    fault_ = false;
    wakePending_ = false;
    generationFloor_ = 1;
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
    return enqueue(event, true);
}

bool StartupEventQueue::enqueue(const ProviderEvent& event, bool fromRuntime) noexcept {
    std::lock_guard lock(mutex_);
    if (!window_ || fault_) return false;
    const bool malformed = event.generation == 0 ||
        (fromRuntime ? event.kind != EventKind::RuntimeResult :
            (event.kind == EventKind::RuntimeResult || event.kind > EventKind::ReadyConsumed)) ||
        ((event.kind == EventKind::Authenticated || event.kind == EventKind::DeviceAuthenticated) &&
         event.channelCount > MOTCHI_STARTUP_MAX_CHANNELS);
    if (!malformed && event.generation < generationFloor_) return true;
    const auto& incoming = event.progress;
        auto* last = count_ == 0 ? nullptr : &queue_[count_ - 1];
    const bool coalesce = last && event.kind == EventKind::Progress && last->first.kind == EventKind::Progress &&
        last->first.generation == event.generation && last->latest.stage == incoming.stage &&
        (last->latest.total == 0 || last->latest.done <= last->latest.total) &&
        incoming.done >= last->latest.done && (incoming.total == 0 || incoming.done <= incoming.total) &&
        (last->latest.total == 0 || incoming.total == last->latest.total);

    if (malformed || (!coalesce && count_ == kCapacity)) fault_ = true;
    else if (coalesce) {
        last->latest = incoming;
        last->coalesced = true;
    } else queue_[count_++] = {event, incoming, false, generationFloor_};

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
    (void)controller.poll();
    if (fault) {
        controller.protocolViolation();
        return count;
    }
    for (size_t i = 0; i < count; ++i) {
        const auto& entry = batch[i];
        const auto& event = entry.first;
        if (event.generation > entry.admittedGeneration) {
            controller.protocolViolation();
            break;
        }
        EventResult result = EventResult::Invalid;
        switch (event.kind) {
            case EventKind::Authenticated:
                if (controller.generation() != UINT32_MAX)
                    setGenerationFloor(controller.generation() + 1);
                result = controller.authenticated(event.generation,
                    std::span<const uint8_t>(event.channels.data(), event.channelCount), event.deviceSession);
                break;
            case EventKind::DeviceAuthenticated:
                if (controller.generation() != UINT32_MAX)
                    setGenerationFloor(controller.generation() + 1);
                result = controller.deviceAuthenticated(event.generation,
                    std::span<const uint8_t>(event.channels.data(), event.channelCount), event.authenticationMode);
                break;
            case EventKind::Progress:
                result = controller.progress(event.generation, event.progress);
                // Validate the first queued sample against the previous dispatch as well.
                if (result == EventResult::Applied && entry.coalesced)
                    result = controller.progress(event.generation, entry.latest);
                break;
            case EventKind::ArtifactVerified: result = controller.artifactVerified(event.generation, event.handoff); break;
            case EventKind::RuntimeResult: result = controller.runtimeResult(event.generation, event.nonce, event.runtimeReady); break;
            case EventKind::ReadyConsumed: result = controller.readyConsumed(event.generation, event.nonce); break;
            case EventKind::Cancelled: result = controller.cancelled(event.generation); break;
            case EventKind::Failed: result = controller.failed(event.generation, event.error); break;
        }
        if (result == EventResult::Invalid) {
            controller.protocolViolation();
            break;
        }
        setGenerationFloor(controller.generation());
    }
    return count;
}
StartupController::~StartupController() {
    (void)exit();
}

bool StartupController::nextGeneration(bool keepSelection) noexcept {
    if (outcome_ != HostOutcome::Pending || generation_ == UINT32_MAX) return false;
    ++generation_;
    progress_ = {};
    error_ = {};
    generationTerminal_ = false;
    operationActive_ = false;
    consumedAckAccepted_ = false;
    if (!keepSelection) selected_ = 0;
    return true;
}

EventResult StartupController::classify(uint32_t generation) noexcept {
    if (!beforeDeadline()) return EventResult::Late;
    if (generation == 0 || generation > generation_) return EventResult::Invalid;
    if (generation < generation_ || generationTerminal_) return EventResult::Late;
    return EventResult::Applied;
}

uint64_t StartupController::armHostDeadline() noexcept {
    const auto now = clock_();
    const auto deadline = now > UINT64_MAX - kOverallStartupDeadlineMs ? UINT64_MAX :
        now + kOverallStartupDeadlineMs;
    uint64_t unarmed = 0;
    return deadlineMs_.compare_exchange_strong(unarmed, deadline) ? deadline : unarmed;
}

HostOutcome StartupController::hostOutcome() noexcept {
    const auto requested = requestedOutcome_.load();
    const auto deadline = deadlineMs_.load();
    if (deadline != 0 && clock_() >= deadline) {
        auto pending = HostOutcome::Pending;
        (void)hostOutcome_.compare_exchange_strong(pending, HostOutcome::AbortMinecraftStartup);
    } else if (hostOutcome_.load() == HostOutcome::Pending) {
        const bool expiredAtAction = deadline != 0 && clock_() >= deadline;
        if (expiredAtAction) {
            auto pending = HostOutcome::Pending;
            (void)hostOutcome_.compare_exchange_strong(pending, HostOutcome::AbortMinecraftStartup);
        } else if (requested != HostOutcome::Pending) {
            auto pending = HostOutcome::Pending;
            (void)hostOutcome_.compare_exchange_strong(pending, requested);
        }
    }
    return hostOutcome_.load();
}

bool StartupController::beforeDeadline() noexcept {
    if (outcome_ != HostOutcome::Pending) return false;
    const auto committed = hostOutcome_.load();
    if (committed != HostOutcome::Pending) {
        outcome_ = committed;
        if (committed == HostOutcome::AbortMinecraftStartup) requestCleanup();
        else if (committed == HostOutcome::MotchiReady) {
            operationActive_ = false;
            sessionOpen_ = false;
        }
        view_ = awaitingCleanup() ? View::Cancelling : View::Terminal;
        return false;
    }
    const auto deadline = deadlineMs_.load();
    if (deadline != 0 && clock_() >= deadline) {
        auto pending = HostOutcome::Pending;
        (void)requestedOutcome_.compare_exchange_strong(pending, HostOutcome::AbortMinecraftStartup);
        return false;
    }
    return true;
}

bool StartupController::begin() noexcept {
    if (view_ != View::Dormant) return false;
    (void)armHostDeadline();
    if (!beforeDeadline()) return false;
    channelCount_ = 0;
    selected_ = 0;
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
    if (!nextGeneration(keepSelection)) return false;
    operation_ = Operation::Authentication;
    channelCount_ = 0;
    deviceSession_ = false;
    view_ = View::Authenticating;
    if (provider_.authenticateDevice(generation_, authRequestMode_, rememberRequested_)) {
        operationActive_ = true;
        return true;
    }
    failLocally();
    return false;
}

bool StartupController::startProvisioning(uint8_t channel) noexcept {
    if (!nextGeneration(true)) return false;
    operation_ = Operation::Provisioning;
    selected_ = channel;
    view_ = View::Progress;
    if (provider_.selectBuild(generation_, channel)) { operationActive_ = true; return true; }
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
    if (!beforeDeadline() || view_ != View::Error || awaitingCleanup() || (v2Flow_ && !error_.retryable)) return false;
    if (failedOperation_ == Operation::Authentication || retrySelectionAfterAuthentication_)
        return startAuthentication(retrySelectionAfterAuthentication_);
    return startProvisioning(selected_);
}

bool StartupController::continueWithoutMotchi() noexcept {
    if (!beforeDeadline() || view_ != View::Error) return false;
    terminal(HostOutcome::ContinueWithoutMotchi);
    return hostOutcome_.load() == HostOutcome::Pending &&
        requestedOutcome_.load() == HostOutcome::ContinueWithoutMotchi;
}

bool StartupController::exit() noexcept {
    if (outcome_ != HostOutcome::Pending) return false;
    terminal(HostOutcome::AbortMinecraftStartup);
    return true;
}

void StartupController::terminal(HostOutcome value) noexcept {
    if (value == HostOutcome::MotchiReady) {
        auto pending = HostOutcome::Pending;
        (void)requestedOutcome_.compare_exchange_strong(pending, value);
        return;
    }
    requestCleanup();
    auto pending = HostOutcome::Pending;
    (void)requestedOutcome_.compare_exchange_strong(pending, value);
    view_ = awaitingCleanup() ? View::Cancelling : View::Terminal;
}

void StartupController::requestCleanup(bool retireConnection) noexcept {
    generationTerminal_ = true;
    if (awaitingCleanup() || generation_ == 0 || (!retireConnection && !operationActive_ && !sessionOpen_)) return;
    operationActive_ = false;
    sessionOpen_ = false;
    cleanupGeneration_ = generation_;
    cleanupStartedMs_ = clock_();
    cleanupDeadlineMs_ = cleanupStartedMs_ > UINT64_MAX - MOTCHI_STARTUP_V2_CLEANUP_MS ? UINT64_MAX :
        cleanupStartedMs_ + MOTCHI_STARTUP_V2_CLEANUP_MS;
    if (deadlineMs_.load() != 0) cleanupDeadlineMs_ = std::min(cleanupDeadlineMs_, deadlineMs_.load());
    cancellation_->requested_.store(generation_);
}

void StartupController::pollCleanup() noexcept {
    if (!awaitingCleanup()) return;
    const bool acknowledged = cancellation_->acknowledged_.load() == cleanupGeneration_;
    if (!acknowledged && clock_() < cleanupDeadlineMs_) return;
    cleanupGeneration_ = 0;
    cleanupDeadlineMs_ = 0;
    if (!acknowledged && outcome_ == HostOutcome::Pending) {
        terminal(HostOutcome::AbortMinecraftStartup);
        return;
    }
    view_ = outcome_ == HostOutcome::Pending ? View::Error : View::Terminal;
}

void StartupController::protocolViolation() noexcept {
    if (view_ == View::Cancelling) {
        error_ = {MOTCHI_STARTUP_V2_ERR_PROTOCOL_VIOLATION, false, Stage::None};
        failedOperation_ = operation_;
        return;
    }
    if (!beforeDeadline()) return;
    requestCleanup(true);
    error_ = {MOTCHI_STARTUP_ERR_PROTOCOL_VIOLATION, false, Stage::None};
    failedOperation_ = Operation::Authentication;
    view_ = awaitingCleanup() ? View::Cancelling : View::Error;
}

void StartupController::failLocally() noexcept {
    error_ = {MOTCHI_STARTUP_ERR_INTERNAL, false, Stage::None};
    failedOperation_ = operation_;
    view_ = awaitingCleanup() ? View::Cancelling : View::Error;
    generationTerminal_ = true;
}

EventResult StartupController::poll() noexcept {
    pollCleanup();
    const auto committed = hostOutcome_.load();
    if (committed != HostOutcome::Pending) {
        outcome_ = committed;
        view_ = awaitingCleanup() ? View::Cancelling : View::Terminal;
        if (committed == HostOutcome::AbortMinecraftStartup) requestCleanup();
        else if (committed == HostOutcome::MotchiReady) {
            operationActive_ = false;
            sessionOpen_ = false;
        }
    }
    if (outcome_ != HostOutcome::Pending) return EventResult::Late;
    if (beforeDeadline() && view_ == View::Dormant) return EventResult::Invalid;
    return EventResult::Applied;
}

uint64_t StartupController::remainingMs() const noexcept {
    const auto deadline = deadlineMs_.load();
    const auto now = clock_();
    if (outcome_ != HostOutcome::Pending || now >= deadline) return 0;
    return deadline - now;
}

EventResult StartupController::authenticated(uint32_t generation, std::span<const uint8_t> channels,
                                               bool deviceSession) noexcept {
    if (v2Flow_) return EventResult::Invalid;
    return authenticatedInternal(generation, channels, deviceSession);
}

EventResult StartupController::deviceAuthenticated(uint32_t generation, std::span<const uint8_t> channels,
                                                      AuthenticationResultMode mode) noexcept {
    if (const auto result = classify(generation); result != EventResult::Applied) return result;
    if ((authRequestMode_ == AuthenticationRequestMode::Remembered &&
         mode != AuthenticationResultMode::ExistingDeviceSession) ||
        (authRequestMode_ == AuthenticationRequestMode::Interactive &&
         mode != AuthenticationResultMode::BrowserFlowCompleted)) return EventResult::Invalid;
    const auto result = authenticatedInternal(generation, channels,
        mode == AuthenticationResultMode::ExistingDeviceSession);
    if (result == EventResult::Applied) {
        v2Flow_ = true;
        authResultMode_ = mode;
    }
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
    if (retrySelectionAfterAuthentication_) {
        retrySelectionAfterAuthentication_ = false;
        selected_ = retryChannel_;
        retryChannel_ = 0;
        if (std::find(channels_.begin(), channels_.begin() + channelCount_, selected_) ==
            channels_.begin() + channelCount_) {
            error_ = {MOTCHI_STARTUP_ERR_NOT_ENTITLED, false, Stage::None};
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
    const auto expires = now + std::min(validityLeft, deadlineMs_.load() - now);
    usedNonces_[usedNonceCount_++] = handoff.nonce;
    if (!launch_ || !launch_->enqueueVerifiedLaunch(generation, handoff, expires)) {
        requestCleanup();
        error_ = {MOTCHI_STARTUP_ERR_START_FAILED, true, Stage::None};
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
    if (handoff.signedExpiryUnixMs == 0 || handoff.signedDeadlineMs == 0 || handoff.publishedMs == 0) {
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
        expires = std::min({handoff.signedDeadlineMs, ttlExpiry, deadlineMs_.load()});
    } else {
        expires = now + std::min<uint64_t>(handoff.validForMs - (now - handoff.receivedMs),
                                           deadlineMs_.load() - now);
    }
    if (now >= expires) return EventResult::Invalid;
    pendingHandoff_ = handoff;
    pendingHandoffExpiryMs_ = expires;
    usedNonces_[usedNonceCount_++] = handoff.nonce;
    view_ = View::OfferPending;
    if (!launch_ || !launch_->enqueueConsumeReady(generation, pendingHandoff_, expires)) {
        requestCleanup();
        error_ = {MOTCHI_STARTUP_V2_ERR_START_FAILED, true, Stage::None};
        failedOperation_ = Operation::Provisioning;
        view_ = View::Cancelling;
    } else {
        view_ = View::ConsumePending;
    }
    return EventResult::Applied;
}

EventResult StartupController::readyConsumed(uint32_t generation, const HandoffNonce& nonce) noexcept {
    if (const auto result = classify(generation); result != EventResult::Applied) return result;
    if (view_ != View::ConsumePending) {
        if (consumedAckAccepted_ && nonce == pendingHandoff_.nonce) return EventResult::Late;
        return EventResult::Invalid;
    }
    if (nonce != pendingHandoff_.nonce) return EventResult::Invalid;
    if (!beforeDeadline() || clock_() >= pendingHandoffExpiryMs_) return EventResult::Late;
    consumedAckAccepted_ = true;
    if (!launch_->enqueueVerifiedLaunch(generation, pendingHandoff_, pendingHandoffExpiryMs_)) {
        requestCleanup();
        error_ = {MOTCHI_STARTUP_V2_ERR_START_FAILED, true, Stage::None};
        failedOperation_ = Operation::Provisioning;
        view_ = View::Cancelling;
        return EventResult::Applied;
    }
    view_ = View::Starting;
    return EventResult::Applied;
}

EventResult StartupController::cancelled(uint32_t generation) noexcept {
    if (generation == 0 || generation > generation_) return EventResult::Invalid;
    if (generation < generation_) return EventResult::Late;
    if (cleanupGeneration_ == 0) {
        const bool active = operationActive_ || view_ == View::Authenticating || view_ == View::Progress ||
            view_ == View::OfferPending || view_ == View::ConsumePending || view_ == View::Starting;
        return active ? EventResult::Invalid : EventResult::Late;
    }
    if (generation != cleanupGeneration_ || cancellation_->acknowledged_.load() == generation)
        return EventResult::Late;
    if (clock_() >= cleanupDeadlineMs_) {
        pollCleanup();
        return EventResult::Late;
    }
    if (!cancellation_->acceptCancelledFrame(generation)) return EventResult::Late;
    pollCleanup();
    return EventResult::Applied;
}

EventResult StartupController::runtimeResult(uint32_t generation, const HandoffNonce& nonce, bool ready) noexcept {
    if (const auto result = classify(generation); result != EventResult::Applied) return result;
    if (view_ != View::Starting || nonce != usedNonces_[usedNonceCount_ - 1]) return EventResult::Invalid;
    if (!ready) {
        requestCleanup();
        error_ = {MOTCHI_STARTUP_ERR_START_FAILED, true, Stage::None};
        failedOperation_ = Operation::Authentication;
        view_ = View::Cancelling;
        return EventResult::Applied;
    }
    terminal(HostOutcome::MotchiReady);
    return EventResult::Applied;
}

EventResult StartupController::failed(uint32_t generation, Error error) noexcept {
    if (const auto result = classify(generation); result != EventResult::Applied) return result;
    if ((view_ != View::Authenticating && view_ != View::DiscordLogin && view_ != View::Progress &&
         view_ != View::OfferPending && view_ != View::ConsumePending && view_ != View::Starting &&
         view_ != View::Cancelling) ||
        !validError(error) || error.retryable != retryable(error.code)) return EventResult::Invalid;
    error_ = error;
    operationActive_ = false;
    failedOperation_ = operation_;
    if (error.code == MOTCHI_STARTUP_V2_ERR_SESSION_EXPIRED) {
        if (operation_ == Operation::Provisioning) retryChannel_ = selected_;
        selected_ = 0;
        channelCount_ = 0;
        sessionOpen_ = false;
        deviceSession_ = false;
        retrySelectionAfterAuthentication_ = retryChannel_ != 0;
        requestCleanup(true);
    }
    if (error.code == MOTCHI_STARTUP_V2_ERR_AUTHENTICATION_FAILED &&
        authRequestMode_ == AuthenticationRequestMode::Remembered) {
        authRequestMode_ = AuthenticationRequestMode::Interactive;
        rememberRequested_ = false;
    }
    if ((error.code == MOTCHI_STARTUP_V2_ERR_RATE_LIMITED ||
         error.code == MOTCHI_STARTUP_V2_ERR_SERVICE_UNAVAILABLE) &&
        authRequestMode_ == AuthenticationRequestMode::Remembered && operation_ == Operation::Provisioning) {
        retryChannel_ = selected_;
        retrySelectionAfterAuthentication_ = true;
    }
    view_ = awaitingCleanup() ? View::Cancelling : View::Error;
    generationTerminal_ = true;
    return EventResult::Applied;
}

}  // namespace motchi::startup
